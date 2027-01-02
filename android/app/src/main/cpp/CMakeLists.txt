cmake_minimum_required(VERSION 3.22)
project(frond C CXX)

# On a worktree the build folder is a link to the scratch disk, which is outside ccache's base_dir,
# so ccache's cache keys would name the checkout. The launcher script writes those paths relative
# to the real build folder, with a src link to the checkout next to it.
get_filename_component(FROND_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
get_filename_component(FROND_APP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
get_filename_component(FROND_CXX_REAL "${FROND_APP_DIR}/.cxx" REALPATH)
if(NOT FROND_CXX_REAL STREQUAL "${FROND_APP_DIR}/.cxx")
    get_filename_component(FROND_SCRATCH_DIR "${FROND_CXX_REAL}" DIRECTORY)
    set(FROND_SRC_LINK "${FROND_SCRATCH_DIR}/src")
    set(FROND_SRC_TARGET "")
    if(IS_SYMLINK "${FROND_SRC_LINK}")
        file(READ_SYMLINK "${FROND_SRC_LINK}" FROND_SRC_TARGET)
    endif()
    # Leave a link that's already right alone, so configures running at once don't race.
    # Skip the launcher if src is a real folder.
    set(FROND_SRC_LINK_OK OFF)
    if(FROND_SRC_TARGET STREQUAL "${FROND_REPO_ROOT}")
        set(FROND_SRC_LINK_OK ON)
    elseif(IS_SYMLINK "${FROND_SRC_LINK}" OR NOT EXISTS "${FROND_SRC_LINK}")
        file(CREATE_LINK "${FROND_REPO_ROOT}" "${FROND_SRC_LINK}" SYMBOLIC)
        set(FROND_SRC_LINK_OK ON)
    endif()
endif()
if(FROND_SRC_LINK_OK)
    foreach(lang C CXX)
        if(CMAKE_${lang}_COMPILER_LAUNCHER)
            set(CMAKE_${lang}_COMPILER_LAUNCHER "${CMAKE_CURRENT_SOURCE_DIR}/ccache-launch.sh"
                "${FROND_REPO_ROOT}" "${FROND_SCRATCH_DIR}" "${CMAKE_BINARY_DIR}" ${CMAKE_${lang}_COMPILER_LAUNCHER})
        endif()
    endforeach()
endif()

# FROND_CORE is the core's source (core/ in the repo), SDL2_SOURCE and
# SDL2_IMAGE_SOURCE the pinned SDL2 and SDL2_image trees.
if(NOT IS_DIRECTORY "${FROND_CORE}/src/uarm" OR NOT IS_DIRECTORY "${SDL2_SOURCE}"
        OR NOT IS_DIRECTORY "${SDL2_IMAGE_SOURCE}")
    message(FATAL_ERROR "Run the fetchSdl and fetchSdlImage Gradle tasks first")
endif()
# The repo root, for the sources outside core/.
set(FROND_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
option(FROND_SELF_TEST "Build the M1 CPU self-test as libmain.so instead of the emulator" OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 17)

# Debug builds optimise all native code like the desktop's -O2 -g, SDL included, so
# speed measured on a debug build holds for release. They also take -DNDEBUG like release.
string(APPEND CMAKE_C_FLAGS_DEBUG " -O2 -DNDEBUG")
string(APPEND CMAKE_CXX_FLAGS_DEBUG " -O2 -DNDEBUG")

# Debug builds would turn on SDL_assert, and a failed one blocks on a dialog
# (Android's audio enumeration trips one on capture devices).
set(SDL_ASSERTIONS "release" CACHE STRING "" FORCE)
add_subdirectory("${SDL2_SOURCE}" sdl2)

# SDL2_image uses its built-in codecs for PNG and camera JPEGs.
foreach(format AVIF BMP GIF JXL LBM PCX PNM QOI SVG TGA TIF WEBP XCF XPM XV)
    set(SDL2IMAGE_${format} OFF CACHE BOOL "" FORCE)
endforeach()
set(SDL2IMAGE_JPG ON CACHE BOOL "" FORCE)
set(SDL2IMAGE_PNG ON CACHE BOOL "" FORCE)
set(SDL2IMAGE_BACKEND_STB ON CACHE BOOL "" FORCE)
set(SDL2IMAGE_VENDORED OFF CACHE BOOL "" FORCE)
set(SDL2IMAGE_SAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory("${SDL2_IMAGE_SOURCE}" sdl2_image)

# Read the source lists from the core's own Makefiles so patches that add files
# are picked up here too.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/print.mk" "frond-print-%:\n\t@echo $($*)\n")
function(core_sources dir variable result)
    execute_process(
        COMMAND make -s --no-print-directory -C "${dir}"
            -f Makefile -f "${CMAKE_CURRENT_BINARY_DIR}/print.mk" "frond-print-${variable}"
        OUTPUT_VARIABLE list OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
    separate_arguments(list UNIX_COMMAND "${list}")
    list(TRANSFORM list PREPEND "${dir}/")
    set(${result} ${list} PARENT_SCOPE)
endfunction()

set(UARM "${FROND_CORE}/src/uarm")
set(COMMON "${FROND_CORE}/src/common")
core_sources("${UARM}" SOURCE_C_NATIVE uarm_c)
core_sources("${UARM}" VOAAC_C vo_aac_c)
set(vo_aac "${UARM}/vo-aacenc")
set_source_files_properties(${vo_aac_c} PROPERTIES
    INCLUDE_DIRECTORIES "${vo_aac}/aacenc/basic_op;${vo_aac}/aacenc/inc;${vo_aac}/common/include"
    COMPILE_OPTIONS "-fwrapv;-fvisibility=hidden")
core_sources("${UARM}" SOURCE_CXX_NATIVE uarm_cxx)
# The AMR encoder, vendor/opencore-amr, with the flags in the core's Makefile.
core_sources("${UARM}" OPENCORE_AMR_CXX opencore_amr_cxx)
set(opencore_amr "${UARM}/../../../vendor/opencore-amr")
set(opencore_amr_include "${opencore_amr}/oscl"
    "${opencore_amr}/opencore/codecs_v2/audio/gsm_amr/amr_nb/common/include"
    "${opencore_amr}/opencore/codecs_v2/audio/gsm_amr/amr_nb/enc/src")
add_library(opencoreamr OBJECT ${opencore_amr_cxx})
set_target_properties(opencoreamr PROPERTIES CXX_STANDARD 14 POSITION_INDEPENDENT_CODE ON)
target_include_directories(opencoreamr PRIVATE ${opencore_amr_include})
target_compile_options(opencoreamr PRIVATE -O2 -g -w -fwrapv -fvisibility=hidden -Dnorm_l=opencore_norm_l)
set_source_files_properties("${UARM}/uarm/amr_encoder.cpp" PROPERTIES INCLUDE_DIRECTORIES "${opencore_amr_include}")
core_sources("${UARM}" SOURCE_CXX_SH3 sh3_cxx)
core_sources("${UARM}" SOURCE_CXX_MIPS mips_cxx)
core_sources("${UARM}" SOURCE_CXX_V30 v30_cxx)
core_sources("${UARM}" SOURCE_CXX_X86 x86_cxx)
core_sources("${UARM}" M68K32_SOURCES m68k32_cxx)
list(APPEND uarm_cxx ${mips_cxx} ${sh3_cxx} ${v30_cxx} ${x86_cxx} ${m68k32_cxx})
core_sources("${COMMON}" SOURCE_C common_c)
core_sources("${COMMON}" SOURCE_CXX common_cxx)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${UARM}/Makefile" "${COMMON}/Makefile")

# The SDL front end in native/ builds into libmain.so with the Android entry point.
set(front_end ${uarm_cxx})
list(FILTER front_end INCLUDE REGEX "/native/")
list(FILTER uarm_cxx EXCLUDE REGEX "/native/")
# The Zodiac's MIDI out goes through MidiManager here (ZodiacMidiJni.cpp), not RtMidi.
list(FILTER front_end EXCLUDE REGEX "/native/ZodiacRtMidi\\.cpp$")
# The Nokia 9300's boot probe needs its decoders too, so they go in frondcore.
list(FILTER front_end EXCLUDE REGEX "/native/HelenDecoders\\.cpp$")

# src/common (sessions, zip, card images) has no SoC code, so both cores link it.
add_library(frondcommon STATIC ${common_c} ${common_cxx})
target_include_directories(frondcommon PUBLIC "${COMMON}" "${COMMON}/zip")
target_compile_definitions(frondcommon PUBLIC _FILE_OFFSET_BITS=64)
target_compile_options(frondcommon PRIVATE -O2 -g -Wno-unused-parameter)

set(maemo_board "${UARM}/uarm/soc_OMAP1710.cpp" "${UARM}/uarm/soc_OMAP2420.cpp")
add_library(frondcore STATIC ${uarm_c} ${uarm_cxx} ${maemo_board} "${UARM}/uarm/omap2420_display.cpp"
    "${UARM}/uarm/soc_OMAP3430.cpp" "${UARM}/maemo-gpu/host.cpp" "${UARM}/native/HelenDecoders.cpp")
target_sources(frondcore PRIVATE $<TARGET_OBJECTS:opencoreamr>)
target_link_libraries(frondcore PRIVATE EGL GLESv2)
target_include_directories(frondcore PUBLIC
    "${UARM}/uarm" "${UARM}" "${FROND_CORE}/src/argparse" "${FROND_CORE}/src/sh3" "${FROND_CORE}/src/v30" "${FROND_CORE}/src/x86" "${FROND_CORE}/src/m68k32")
target_link_libraries(frondcore PUBLIC frondcommon)
# Audio decoders and the iLBC encoder for the Nokia 770's DSP, and the decoders for the Nokia 9300's.
set(maemo_codecs "${FROND_MAEMO_CODECS_ROOT}/${ANDROID_ABI}/install")
set_source_files_properties(${maemo_board} "${UARM}/native/HelenDecoders.cpp" PROPERTIES
    INCLUDE_DIRECTORIES "${maemo_codecs}/include"
    COMPILE_DEFINITIONS "FROND_MAEMO_FFMPEG;FROND_MAEMO_ILBC;FROND_MAEMO_FAAD")
target_link_libraries(frondcore PRIVATE
    "${maemo_codecs}/lib/libavcodec.a" "${maemo_codecs}/lib/libavutil.a"
    "${maemo_codecs}/lib/libilbc.a" "${maemo_codecs}/lib/libfaad.a" m)
# The codec archives are internal. FFmpeg's assembly binds its tables locally.
target_link_options(frondcore INTERFACE
    "LINKER:--exclude-libs=libavcodec.a" "LINKER:--exclude-libs=libavutil.a"
    "LINKER:--exclude-libs=libilbc.a" "LINKER:--exclude-libs=libfaad.a")
set(network "${FROND_NETWORK_ROOT}/${ANDROID_ABI}/install")
set_source_files_properties("${COMMON}/device/ZaurusPcLinkFiles.cpp" PROPERTIES INCLUDE_DIRECTORIES "${network}/include")
target_link_libraries(frondcommon PRIVATE "${network}/lib/libiconv.a")
add_library(slirp STATIC IMPORTED)
set_target_properties(slirp PROPERTIES
    IMPORTED_LOCATION "${network}/lib/libslirp.a"
    INTERFACE_INCLUDE_DIRECTORIES "${network}/include/slirp")
target_link_libraries(frondcore PUBLIC slirp
    "${network}/lib/libglib-2.0.a" "${network}/lib/libpcre2-8.a" "${network}/lib/libiconv.a" "${network}/lib/libintl.a" m)
# common/net (slirp behind PPP and Wi-Fi) for frond-68k's snap-on modem, both cores' infrared
# phone and the Wi-Fi router, as libcommon-net.a on the desktop. The phone's IrDA stack
# (common/ir) is in frondcommon.
add_library(frondnet STATIC "${COMMON}/net/SlirpIp.cpp" "${COMMON}/net/WifiRouter.cpp" "${COMMON}/net/DesktopLink.cpp"
    "${COMMON}/net/WifiAuthenticator.cpp" "${COMMON}/net/WifiFrames.cpp" "${FROND_REPO}/vendor/dynarmic/src/dynarmic/common/crypto/aes.cpp"
    "${COMMON}/net/LegacySyncLink.cpp" "${COMMON}/net/SerialSyncLink.cpp"
    "${COMMON}/web/K163.cpp" "${COMMON}/web/SpinCrypto.cpp" "${COMMON}/web/SpinPki.cpp"
    "${COMMON}/web/SpinSession.cpp" "${COMMON}/web/SpinTls.cpp" "${COMMON}/web/WebService.cpp"
    "${COMMON}/web/HtmlToWmlc.cpp" "${COMMON}/web/WebText.cpp" "${COMMON}/web/ImageToPbmp.cpp"
    "${COMMON}/web/StbImage.cpp")
target_include_directories(frondnet PRIVATE "${FROND_REPO}/vendor/dynarmic/src" "${FROND_REPO}/vendor/dynarmic/externals/mcl/include")
target_compile_options(frondnet PRIVATE -O2 -g -Wno-unused-parameter)
target_link_libraries(frondnet PUBLIC frondcommon slirp
    "${network}/lib/libglib-2.0.a" "${network}/lib/libpcre2-8.a" "${network}/lib/libiconv.a" "${network}/lib/libintl.a" m)
target_link_libraries(frondcore PUBLIC frondnet)

# The same Bluetooth phone peer as desktop, connected to Android's packaged btvirt.
set(bluez_build "${FROND_BLUETOOTH_ROOT}/${ANDROID_ABI}")
set(bluez "${bluez_build}/source")
set(phone_tools "${FROND_REPO}/tools")
add_executable(frond-bluetooth-phone
    "${phone_tools}/bluetooth-opp-peer.c" "${phone_tools}/bluetooth-dun.cpp"
    "${phone_tools}/bluetooth-hotsync.cpp" "${bluez_build}/phone/emulator/bthost.c"
    "${bluez}/emulator/smp.c" "${bluez}/lib/bluetooth/bluetooth.c"
    "${bluez}/src/shared/queue.c" "${bluez}/src/shared/util.c"
    "${bluez}/src/shared/crypto.c" "${bluez}/src/shared/ecc.c"
    "${bluez}/src/shared/io-mainloop.c" "${bluez}/src/shared/timeout-mainloop.c"
    "${bluez}/src/shared/mainloop.c" "${bluez}/src/shared/mainloop-notify.c")
set_target_properties(frond-bluetooth-phone PROPERTIES
    OUTPUT_NAME "libfrond-bluetooth-phone.so"
    RUNTIME_OUTPUT_DIRECTORY "${FROND_PHONE_OUTPUT}/${ANDROID_ABI}")
target_include_directories(frond-bluetooth-phone PRIVATE "${bluez_build}" "${bluez}"
    "${bluez}/emulator" "${phone_tools}")
target_compile_definitions(frond-bluetooth-phone PRIVATE HAVE_CONFIG_H)
# The shared peer uses assertions for some protocol setup calls.
target_compile_options(frond-bluetooth-phone PRIVATE -UNDEBUG -Wno-macro-redefined -ffunction-sections -fdata-sections)
target_link_libraries(frond-bluetooth-phone PRIVATE frondnet z)
target_link_options(frond-bluetooth-phone PRIVATE "-Wl,--gc-sections" "-Wl,-z,max-page-size=16384")

target_compile_definitions(frondcore PUBLIC _FILE_OFFSET_BITS=64)
# The core is too slow to use at -O0, so debug builds optimise it as well.
target_compile_options(frondcore PRIVATE -O2 -g
    -Wno-unused-parameter -Wno-unknown-pragmas -Wno-visibility
    -Wno-constant-conversion -Wno-constant-logical-operand)

# The Fast engine: Dynarmic on arm64-v8a (its arm64 back end) and x86_64, from FROND_DYNARMIC,
# vendor/dynarmic in the repo. Other ABIs build with the interpreter only.
if(FROND_DYNARMIC AND ANDROID_ABI MATCHES "^(arm64-v8a|x86_64)$")
    # Dynarmic only needs Boost's header-only parts; FROND_BOOST_INCLUDE holds the host's boost/.
    set(boost "${CMAKE_CURRENT_BINARY_DIR}/boost")
    file(MAKE_DIRECTORY "${boost}/include")
    file(CREATE_LINK "${FROND_BOOST_INCLUDE}/boost" "${boost}/include/boost" SYMBOLIC)
    file(WRITE "${boost}/BoostConfig.cmake"
        "if(NOT TARGET Boost::boost)\n"
        "  add_library(Boost::boost INTERFACE IMPORTED)\n"
        "  set_target_properties(Boost::boost PROPERTIES INTERFACE_INCLUDE_DIRECTORIES \"${boost}/include\")\n"
        "endif()\n")
    file(STRINGS "${FROND_BOOST_INCLUDE}/boost/version.hpp" boost_version REGEX "define BOOST_LIB_VERSION")
    string(REGEX REPLACE ".*\"([0-9]+)_([0-9]+).*" "\\1.\\2" boost_version "${boost_version}")
    file(WRITE "${boost}/BoostConfigVersion.cmake"
        "set(PACKAGE_VERSION ${boost_version})\n"
        "if(PACKAGE_FIND_VERSION VERSION_GREATER PACKAGE_VERSION)\n"
        "  set(PACKAGE_VERSION_COMPATIBLE FALSE)\n"
        "else()\n"
        "  set(PACKAGE_VERSION_COMPATIBLE TRUE)\n"
        "endif()\n")
    set(Boost_DIR "${boost}" CACHE PATH "" FORCE)
    set(CMAKE_FIND_PACKAGE_PREFER_CONFIG ON)
    set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
    set(DYNARMIC_FRONTENDS "A32" CACHE STRING "" FORCE)
    set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
    set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
    set(DYNARMIC_USE_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
    # Static, linked into libmain.so (SDL turns BUILD_SHARED_LIBS on).
    set(shared_libs ${BUILD_SHARED_LIBS})
    set(BUILD_SHARED_LIBS OFF)
    add_subdirectory("${FROND_DYNARMIC}" dynarmic EXCLUDE_FROM_ALL)
    set(BUILD_SHARED_LIBS ${shared_libs})
    # Dynarmic's debug checks (the IR verification pass and register allocator asserts) took
    # about a sixth of each compile, so debug builds leave them out like release builds and
    # the desktop's Release build do. The JIT file sees the same headers, so it matches.
    target_compile_definitions(dynarmic PRIVATE NDEBUG)
    # The JIT file is C++20 and sees only Dynarmic's headers: the core's include folders hide
    # system ones (uarm/syscall.h).
    add_library(frondjit OBJECT "${UARM}/uarm/jit_dynarmic.cpp")
    set_target_properties(frondjit PROPERTIES CXX_STANDARD 20)
    target_include_directories(frondjit PRIVATE "${boost}/include"
        "${FROND_DYNARMIC}/externals/mcl/include" "${FROND_DYNARMIC}/externals/fmt/include")
    target_compile_options(frondjit PRIVATE -O2 -g)
    target_compile_definitions(frondjit PRIVATE NDEBUG)
    target_link_libraries(frondjit PRIVATE dynarmic)
    target_sources(frondcore PRIVATE $<TARGET_OBJECTS:frondjit>)
    # PUBLIC: icache.h and icache_internal.h change with it.
    target_compile_definitions(frondcore PUBLIC FROND_DYNARMIC)
    target_include_directories(frondcore PRIVATE "${FROND_DYNARMIC}/src")
    target_link_libraries(frondcore PRIVATE dynarmic)
    if(ANDROID_ABI STREQUAL "arm64-v8a")
        target_link_libraries(frondcore PRIVATE android)
    endif()
endif()

# The JIT differential test and benchmark-replay from the dev/ checkout as command-line programs,
# built with -Pfrond.jitDifferential=true, for adb push to /data/local/tmp.
set(FROND_DEV "${FROND_REPO}/dev")
option(FROND_JIT_DIFFERENTIAL "Also build the jit-differential program" OFF)
if(FROND_JIT_DIFFERENTIAL AND TARGET dynarmic)
    if(NOT EXISTS "${FROND_DEV}/tests/jit-differential.cpp")
        message(FATAL_ERROR "frond.jitDifferential needs the dev/ checkout")
    endif()
    add_executable(jit-differential "${FROND_DEV}/tests/jit-differential.cpp")
    # C++20 like the JIT file: it includes Dynarmic's headers.
    set_target_properties(jit-differential PROPERTIES CXX_STANDARD 20)
    target_include_directories(jit-differential PRIVATE "${boost}/include"
        "${FROND_DYNARMIC}/externals/mcl/include" "${FROND_DYNARMIC}/externals/fmt/include")
    # The test does its setup inside assert(), so it keeps asserts on.
    target_compile_options(jit-differential PRIVATE -O2 -g -UNDEBUG -Wno-macro-redefined)
    target_link_libraries(jit-differential PRIVATE frondcore dynarmic log)
    # benchmark-replay too, for Bike and FrondBench speed and hashes on a device.
    add_executable(benchmark-replay "${FROND_DEV}/tools/benchmark-replay.cpp" "${UARM}/native/JornadaSoc.cpp")
    target_include_directories(benchmark-replay PRIVATE "${FROND_DEV}/tools" "${UARM}/native")
    target_compile_definitions(benchmark-replay PRIVATE SDL_MAIN_HANDLED)
    target_compile_options(benchmark-replay PRIVATE -O2 -g)
    target_link_libraries(benchmark-replay PRIVATE frondcore SDL2 SDL2_image log z)
    # The Device Emulator and rx1950 runners, for timing those machines' recipes on a device.
    add_executable(device-emulator-boot "${FROND_DEV}/tools/device-emulator-boot.cpp"
        "${FROND_DEV}/tools/device-emulator-window.cpp" "${UARM}/native/DeviceControls.cpp")
    target_include_directories(device-emulator-boot PRIVATE "${FROND_DEV}/tools" "${UARM}/native")
    target_compile_definitions(device-emulator-boot PRIVATE SDL_MAIN_HANDLED)
    target_compile_options(device-emulator-boot PRIVATE -O2 -g)
    target_link_libraries(device-emulator-boot PRIVATE frondcore SDL2 log z)
    add_executable(rx1950-boot "${FROND_DEV}/tools/rx1950-boot.cpp" "${FROND_REPO}/shared/zodiac-rom/ZodiacRom.cpp")
    target_include_directories(rx1950-boot PRIVATE "${FROND_DEV}/tools" "${FROND_REPO}/shared/zodiac-rom")
    target_compile_options(rx1950-boot PRIVATE -O2 -g)
    target_link_libraries(rx1950-boot PRIVATE frondcore log z)
    add_executable(clie-boot-probe "${FROND_DEV}/tools/clie-boot-probe.cpp")
    target_compile_definitions(clie-boot-probe PRIVATE SDL_MAIN_HANDLED)
    target_compile_options(clie-boot-probe PRIVATE -O2 -g)
    target_link_libraries(clie-boot-probe PRIVATE frondcore SDL2 SDL2_image log z)
    add_executable(nokia-770-boot-probe "${FROND_DEV}/tools/nokia-770-boot-probe.cpp")
    target_compile_options(nokia-770-boot-probe PRIVATE -O2 -g)
    target_link_libraries(nokia-770-boot-probe PRIVATE frondcore log z)
    add_executable(nokia-n8x0-boot-probe "${FROND_DEV}/tools/nokia-n8x0-boot-probe.cpp")
    target_compile_options(nokia-n8x0-boot-probe PRIVATE -O2 -g)
    target_link_libraries(nokia-n8x0-boot-probe PRIVATE frondcore log z)
    add_executable(nokia-n900-boot-probe "${FROND_DEV}/tools/nokia-n900-boot-probe.cpp")
    target_compile_options(nokia-n900-boot-probe PRIVATE -O2 -g)
    target_link_libraries(nokia-n900-boot-probe PRIVATE frondcore log z EGL GLESv2)
    add_executable(p900-boot-probe "${FROND_DEV}/tools/p900-boot-probe.cpp")
    target_compile_options(p900-boot-probe PRIVATE -O2 -g)
    target_link_libraries(p900-boot-probe PRIVATE frondcore log z)
    # Generate the CE card program with the same host tools as the desktop web probe.
    set(be300_web "${CMAKE_CURRENT_BINARY_DIR}/be300-web")
    add_custom_command(OUTPUT "${be300_web}/guest.h"
        COMMAND make "BE300_WEB=${be300_web}" "${be300_web}/guest.h"
        WORKING_DIRECTORY "${FROND_REPO}"
        DEPENDS "${FROND_DEV}/tools/be300-web/open.c" "${FROND_DEV}/tools/be300-dump/imports.S"
                "${FROND_DEV}/tools/be300-dump/dump.ld" "${FROND_DEV}/tools/be300-dump/pe.py" "${FROND_DEV}/dev.mk"
        VERBATIM)
    add_executable(be300-boot-probe "${FROND_DEV}/tools/be300-boot-probe.cpp")
    add_executable(be300-web-probe "${FROND_DEV}/tools/be300-web/probe.cpp" "${be300_web}/guest.h")
    target_include_directories(be300-web-probe PRIVATE "${be300_web}")
    # Match the desktop probe, which runs the MIPS dispatcher without Dynarmic.
    target_compile_options(be300-web-probe PRIVATE -UFROND_DYNARMIC)
    target_compile_definitions(be300-web-probe PRIVATE FROND_MIPS_COMPACT=1 FROND_MIPS_MAPS=1
        FROND_MIPS_DISPATCH FROND_MIPS_MASK_ROM FROND_MIPS_DISPATCH_LOOP)
    foreach(probe be300-boot-probe be300-web-probe)
        target_include_directories(${probe} PRIVATE "${FROND_CORE}/src/mips")
        target_compile_options(${probe} PRIVATE -O2 -g)
        target_link_libraries(${probe} PRIVATE frondcore log z)
    endforeach()
    add_executable(nokia-9300-boot-probe "${FROND_DEV}/tools/nokia-9300-boot-probe.cpp")
    target_compile_options(nokia-9300-boot-probe PRIVATE -O2 -g)
    target_link_libraries(nokia-9300-boot-probe PRIVATE frondcore log z)
    foreach(probe sa1110-boot-probe jornada820-boot-probe)
        add_executable(${probe} "${FROND_DEV}/tools/${probe}.cpp")
        target_include_directories(${probe} PRIVATE "${UARM}/native")
        target_compile_definitions(${probe} PRIVATE SDL_MAIN_HANDLED)
        target_link_libraries(${probe} PRIVATE frondcore SDL2 log z)
    endforeach()
    add_executable(magiccap-boot-probe "${FROND_DEV}/tests/magiccap-boot.cpp")
    target_compile_options(magiccap-boot-probe PRIVATE -O2 -g)
    target_link_libraries(magiccap-boot-probe PRIVATE frondcore log z)
    add_executable(cortex-a8-exact "${FROND_DEV}/tests/cortex-a8-exact.cpp")
    target_compile_features(cortex-a8-exact PRIVATE cxx_std_20)
    target_compile_definitions(cortex-a8-exact PRIVATE FROND_VFP_TEST_DYNARMIC)
    target_compile_options(cortex-a8-exact PRIVATE -O2 -g -UNDEBUG -Wno-macro-redefined)
    target_link_libraries(cortex-a8-exact PRIVATE frondcore dynarmic log)
endif()

# Cloudpilot's 68k core for DragonBall devices, in its own libmain68k.so and never in libmain.so, as
# both cores define the same UAE symbols. Frond68kActivity loads it in the :emulator68k process.
set(CLOUDPILOT "${FROND_CORE}/src/cloudpilot")
core_sources("${CLOUDPILOT}" SOURCE_C cloudpilot_c)
core_sources("${CLOUDPILOT}" SOURCE_CXX cloudpilot_cxx)
execute_process(
    COMMAND make -s --no-print-directory -C "${CLOUDPILOT}"
        -f Makefile -f "${CMAKE_CURRENT_BINARY_DIR}/print.mk" frond-print-INCLUDE
    OUTPUT_VARIABLE cloudpilot_flags OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
separate_arguments(cloudpilot_flags UNIX_COMMAND "${cloudpilot_flags}")
set(cloudpilot_include)
foreach(flag ${cloudpilot_flags})
    string(REGEX REPLACE "^-I" "${CLOUDPILOT}/" dir "${flag}")
    list(APPEND cloudpilot_include "${dir}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CLOUDPILOT}/Makefile")
add_library(frond68kcore STATIC ${cloudpilot_c} ${cloudpilot_cxx})
target_include_directories(frond68kcore PUBLIC ${cloudpilot_include})
target_link_libraries(frond68kcore PUBLIC frondcommon frondnet)
# ENABLE_DEBUGGER: the GDB stub's breakpoints, as in the desktop's frond-68k.
target_compile_definitions(frond68kcore PUBLIC EMULATION_LEVEL=EMULATION_UNIX ENABLE_DEBUGGER)
target_compile_options(frond68kcore PRIVATE -O2 -g
    -Wno-unused-parameter -Wno-pragma-pack -Wno-multichar -Wno-unknown-pragmas
    -Wno-missing-field-initializers)

# frond-68k's runner (frond/ and the GDB stub) as libmain68k.so, with the same Android entry point
# as libmain.so. frond/ goes first for its keys.h.
core_sources("${CLOUDPILOT}" SOURCE_CXX_FROND cloudpilot_frond)
list(REMOVE_ITEM cloudpilot_frond ${cloudpilot_cxx})
add_library(main68k SHARED android_main.cpp WebFetcherJni.cpp ${cloudpilot_frond})
target_include_directories(main68k BEFORE PRIVATE "${CLOUDPILOT}/frond")
target_include_directories(main68k PRIVATE "${CLOUDPILOT}/native")
set_source_files_properties("${CLOUDPILOT}/frond/main.cpp" PROPERTIES
    COMPILE_DEFINITIONS "SDL_MAIN_HANDLED;main=frond_core_main")
target_compile_options(main68k PRIVATE -O2 -g
    -Wno-unused-parameter -Wno-pragma-pack -Wno-multichar -Wno-unknown-pragmas
    -Wno-missing-field-initializers)
target_link_libraries(main68k PRIVATE frond68kcore frondcommon SDL2 SDL2main SDL2_image log)

# frond-68k as a command-line program (--run-for, --input-replay) for timing 68k machines on a device, built
# with -Pfrond.jitDifferential=true. Same sources as libmain68k.so, with a main() in dev/tools calling its entry point.
if(FROND_JIT_DIFFERENTIAL)
    add_executable(frond-68k "${FROND_DEV}/tools/frond-68k-main.cpp" ${cloudpilot_frond})
    target_include_directories(frond-68k BEFORE PRIVATE "${CLOUDPILOT}/frond")
    target_include_directories(frond-68k PRIVATE "${CLOUDPILOT}/native")
    target_compile_options(frond-68k PRIVATE -O2 -g
        -Wno-unused-parameter -Wno-pragma-pack -Wno-multichar -Wno-unknown-pragmas
        -Wno-missing-field-initializers)
    target_link_libraries(frond-68k PRIVATE frond68kcore frondcommon SDL2 SDL2_image log)
endif()

# The card tool (native/CardTool.h) and the storage library (common/storage) for the app's home
# process as libfrondcard.so: the core's card file code and the JNI entries, without SDL, so it
# loads outside the :emulator process. Unit tests load a host build of CardStorageJni.cpp and ZaurusCfJni.cpp.
# ZodiacRomJni.cpp and shared/zodiac-rom/ZodiacRom.cpp make the Zodiac ROM from Tapwave's update (zlib from the NDK).
# ZaurusCfJni.cpp builds the Zaurus internal CF from a Sharp HDD1 archive.
set(ZODIAC_ROM "${FROND_REPO}/shared/zodiac-rom")
add_library(frondcard SHARED PrintWprtJni.cpp CardToolJni.cpp HandspringRomJni.cpp ClieHheFirmwareJni.cpp H4350FirmwareJni.cpp X51vFirmwareJni.cpp NewtonFirmwareJni.cpp MagicCapFirmwareJni.cpp CommunicatorFirmwareJni.cpp JornadaFirmwareJni.cpp P900FirmwareJni.cpp Rx5915FirmwareJni.cpp CardStorageJni.cpp ZaurusCfJni.cpp ZodiacRomJni.cpp TungstenRomJni.cpp TreoMessagingJni.cpp DeviceEmulatorJni.cpp "${ZODIAC_ROM}/ZodiacRom.cpp")
target_include_directories(frondcard PRIVATE "${FROND_REPO}/shared/print" "${COMMON}/sync/vendor/arduinojson" "${UARM}/native" "${UARM}/uarm" "${ZODIAC_ROM}")
target_compile_options(frondcard PRIVATE -O2 -g -Wno-unused-parameter)
target_link_libraries(frondcard PRIVATE frondcore log z)

# The home and emulator processes open the same sync profile files without loading SDL.
add_library(frondsync SHARED SyncJni.cpp PalmNetMailJni.cpp)
target_include_directories(frondsync PRIVATE "${COMMON}/sync/vendor/arduinojson")
target_link_libraries(frondsync PRIVATE frondcommon)

# The link library (shared/link/: pairing, Noise KK, records, mux) for Connections as libfrondlink.so,
# loaded by LinkNative.kt in the home and emulator processes. Same sources as the desktop's.
set(LINK "${FROND_REPO}/shared/link")
add_library(frondlink SHARED LinkJni.cpp
    "${LINK}/crypto.cpp" "${LINK}/noise.cpp" "${LINK}/wire.cpp" "${LINK}/pairing.cpp"
    "${LINK}/messages.cpp" "${LINK}/mux.cpp" "${LINK}/link.cpp" "${LINK}/monocypher/monocypher.c")
target_include_directories(frondlink PRIVATE "${LINK}")
target_compile_options(frondlink PRIVATE -O2 -g)

if(FROND_SELF_TEST)
    # The CPU tests from the dev/ checkout run as the synthetic self-test.
    if(NOT EXISTS "${FROND_DEV}/android/self_test.cpp")
        message(FATAL_ERROR "frond.selfTest needs the dev/ checkout")
    endif()
    add_library(main SHARED "${FROND_DEV}/android/self_test.cpp" "${FROND_DEV}/android/test_arm_alignment.cpp"
        "${FROND_DEV}/android/test_instruction_cache.cpp")
    target_include_directories(main PRIVATE "${FROND_DEV}/tests" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(main PRIVATE -O2)
    target_link_libraries(main PRIVATE frondcore SDL2 SDL2main log)
    return()
endif()

# The desktop front end (what out/frond runs) with the readline CLI swapped for a
# stub. Its main() is renamed so android_main.cpp can set up the process first.
add_library(main SHARED android_main.cpp NokiaGeosMmcJni.cpp CliNone.cpp ZodiacMidiJni.cpp ShareDocumentsJni.cpp ${front_end})
target_include_directories(main PRIVATE "${UARM}/native" "${network}/include" "${FROND_REPO}/shared/print")
if(TARGET dynarmic)
    target_include_directories(main PRIVATE "${FROND_DYNARMIC}/src")
endif()
set_source_files_properties("${UARM}/native/main.cpp" PROPERTIES
    COMPILE_DEFINITIONS "SDL_MAIN_HANDLED;main=frond_core_main")
target_compile_options(main PRIVATE -O2 -g
    -Wno-unused-parameter -Wno-unknown-pragmas -Wno-visibility
    -Wno-constant-conversion -Wno-constant-logical-operand)
target_link_libraries(main PRIVATE frondcore SDL2 SDL2main SDL2_image log z)
# Calls inside libmain.so bind to its own functions at link time, with no PLT stub on each call into the core.
target_link_options(main PRIVATE "-Wl,-Bsymbolic-functions")

if(FROND_JIT_DIFFERENTIAL AND TARGET dynarmic)
    add_executable(nokia-geos-boot-probe EXCLUDE_FROM_ALL "${FROND_DEV}/tools/nokia-geos-boot-probe.cpp")
    target_compile_options(nokia-geos-boot-probe PRIVATE -O3 -DNDEBUG)
    target_link_libraries(nokia-geos-boot-probe PRIVATE frondcore log z)
    add_executable(nokia-9210-boot-probe EXCLUDE_FROM_ALL "${FROND_DEV}/tools/nokia-9210-boot-probe.cpp")
    target_compile_options(nokia-9210-boot-probe PRIVATE -O2 -g)
    target_link_libraries(nokia-9210-boot-probe PRIVATE frondcore log z)
endif()
