cmake_minimum_required(VERSION 3.16)
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../VERSION FROND_VERSION_STRING LIMIT_COUNT 1)
project(Frond VERSION ${FROND_VERSION_STRING} LANGUAGES C CXX)
add_compile_definitions(FROND_VERSION="${FROND_VERSION_STRING}")
# Dev and test builds from the Makefile also look for btvirt and the phone peer in the checkout; packages leave it off.
option(FROND_DEV_PATHS "Look for helpers in the source checkout" OFF)
if(FROND_DEV_PATHS)
    add_compile_definitions(FROND_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../VERSION)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(FROND_PREPARED_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../core" CACHE PATH "The core's source")
include_directories(${FROND_PREPARED_SOURCE}/src/common ${FROND_PREPARED_SOURCE}/src/uarm/native)
if(WIN32)
  # Stand-ins for the POSIX headers the core's sources use (also on the core's own include path there).
  include_directories(BEFORE ${FROND_PREPARED_SOURCE}/src/common/winshim)
  add_compile_definitions(_FILE_OFFSET_BITS=64)
  add_link_options(-Wl,--wrap=rename)
endif()
find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network PrintSupport Concurrent)
find_package(ZLIB REQUIRED)
# xcb sets the X input focus on the embedded Palm window.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND AND NOT APPLE AND NOT WIN32)
  pkg_check_modules(XCB IMPORTED_TARGET xcb)
endif()
# The link protocol (../shared/link) with Monocypher, the hub and the window side of it.
add_library(frond-linkproto STATIC ../shared/link/crypto.cpp ../shared/link/noise.cpp ../shared/link/wire.cpp ../shared/link/pairing.cpp
  ../shared/link/messages.cpp ../shared/link/mux.cpp ../shared/link/link.cpp ../shared/link/monocypher/monocypher.c)
set_target_properties(frond-linkproto PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
add_library(frond-hub STATIC LinkStore.cpp LinkLines.cpp LinkHub.cpp LinkClient.cpp ConnectionsWindow.cpp)
target_link_libraries(frond-hub PUBLIC frond-linkproto Qt6::Network Qt6::Widgets)
target_include_directories(frond-hub PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
add_library(frond-client STATIC DesktopClient.cpp DanaViewController.cpp GdbRelay.cpp)
target_link_libraries(frond-client PUBLIC Qt6::Network PRIVATE Qt6::Gui Qt6::Concurrent)
target_include_directories(frond-client PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_sources(frond-client PRIVATE QtMailConnection.cpp
  ${FROND_PREPARED_SOURCE}/src/common/radio/PalmNetMail.cpp
  ${FROND_PREPARED_SOURCE}/src/common/radio/PalmNetMailHost.cpp
  ${FROND_PREPARED_SOURCE}/src/common/radio/PalmNetMailMessage.cpp
  ${FROND_PREPARED_SOURCE}/src/common/radio/PalmNetMultiMail.cpp)
# Card files edited in place (the storage library through CardStorage.h, the file manager's operations).
add_library(frond-zaurus-nand STATIC ${FROND_PREPARED_SOURCE}/src/uarm/uarm/spitz_nand_image.cpp)
target_include_directories(frond-zaurus-nand PUBLIC ${FROND_PREPARED_SOURCE}/src/uarm/uarm)
add_library(frond-palm-db STATIC ${FROND_PREPARED_SOURCE}/src/common/sync/PalmDb.cpp)
add_library(frond-card-files STATIC ${FROND_PREPARED_SOURCE}/src/common/be300_image.cpp
  ${FROND_PREPARED_SOURCE}/src/common/clie_hhe_import.cpp ${FROND_PREPARED_SOURCE}/src/common/device_emulator_firmware.cpp
  ${FROND_PREPARED_SOURCE}/src/common/x51v_image.cpp
  ${FROND_PREPARED_SOURCE}/src/common/axim_updater.cpp
  ${FROND_PREPARED_SOURCE}/src/common/jornada720_image.cpp
  ${FROND_PREPARED_SOURCE}/src/common/jornada820_image.cpp
  ${FROND_PREPARED_SOURCE}/src/common/magiccap_image.cpp
  ${FROND_PREPARED_SOURCE}/src/common/p900_image.cpp
  ${FROND_PREPARED_SOURCE}/src/uarm/uarm/rx5915_image.cpp
  ${FROND_PREPARED_SOURCE}/src/common/nokia_s80_image.cpp
  ${FROND_PREPARED_SOURCE}/src/common/nokia_e90_image.cpp
  ${FROND_PREPARED_SOURCE}/src/common/newton_image.cpp CardFiles.cpp
  ${FROND_PREPARED_SOURCE}/src/common/zip/miniz.c ${FROND_PREPARED_SOURCE}/src/common/zip/zip.c
  ${FROND_PREPARED_SOURCE}/src/common/ZipfileWalker.cpp ${FROND_PREPARED_SOURCE}/src/common/palm_updater.cpp
  ${FROND_PREPARED_SOURCE}/src/common/treo650_import.cpp ${FROND_PREPARED_SOURCE}/src/common/treo700p_import.cpp
  ${FROND_PREPARED_SOURCE}/src/common/treo680_import.cpp ${FROND_PREPARED_SOURCE}/src/common/tungsten_t5_import.cpp
  ${FROND_PREPARED_SOURCE}/src/common/lifedrive_import.cpp
  ${FROND_PREPARED_SOURCE}/src/common/tungsten_import.cpp ${FROND_PREPARED_SOURCE}/src/common/treo600_import.cpp
  ${FROND_PREPARED_SOURCE}/src/common/plp/PlpLink.cpp)
# The Zodiac ROM from Tapwave's update (../shared/zodiac-rom), used by the firmware import.
add_library(frond-zodiac-rom STATIC ../shared/zodiac-rom/ZodiacRom.cpp)
target_link_libraries(frond-zodiac-rom PUBLIC ZLIB::ZLIB)
target_link_libraries(frond-card-files PUBLIC Qt6::Core ZLIB::ZLIB frond-zodiac-rom frond-zaurus-nand frond-palm-db)
target_include_directories(frond-card-files PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
add_library(frond-sd-exchange STATIC SdExchange.cpp)
target_link_libraries(frond-sd-exchange PUBLIC frond-card-files Qt6::Core)
target_include_directories(frond-sd-exchange PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# The host's battery for the Battery setting.
add_library(frond-host-battery STATIC HostBattery.cpp)
target_link_libraries(frond-host-battery PUBLIC Qt6::Core Qt6::Concurrent)
target_include_directories(frond-host-battery PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(APPLE)
  target_link_libraries(frond-host-battery PUBLIC "-framework IOKit" "-framework CoreFoundation")
endif()
add_library(frond-dialogs STATIC Dialogs.cpp DanaViewControls.cpp ControlsEditor.cpp)
target_link_libraries(frond-dialogs PUBLIC frond-card-files Qt6::Widgets Qt6::Network ZLIB::ZLIB frond-zodiac-rom frond-zaurus-nand)
target_include_directories(frond-dialogs PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# The USB printer row and drawing a received job on a printer or PDF.
add_library(frond-print STATIC PrintJob.cpp PrinterPanel.cpp)
target_link_libraries(frond-print PUBLIC Qt6::Widgets Qt6::PrintSupport)
target_include_directories(frond-print PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../shared/print)
# Profile files are also used by the ARM and 68k cores.
find_package(Threads REQUIRED)
set(FROND_SYNC_SOURCE ${FROND_PREPARED_SOURCE}/src/common/sync)
add_library(frond-sync-store STATIC
  ${FROND_SYNC_SOURCE}/InstallerFiles.cpp ${FROND_SYNC_SOURCE}/SyncStore.cpp
  ${FROND_SYNC_SOURCE}/PimRecord.cpp ${FROND_SYNC_SOURCE}/SqliteBuild.c
  ${FROND_PREPARED_SOURCE}/src/common/radio/MessagingStore.cpp
  ${FROND_PREPARED_SOURCE}/src/common/radio/MessagingRouter.cpp
  ${FROND_PREPARED_SOURCE}/src/common/radio/MmsService.cpp
  ${FROND_PREPARED_SOURCE}/src/common/radio/SmsPdu.cpp)
target_link_libraries(frond-sync-store PRIVATE Threads::Threads frond-palm-db)
add_executable(frond-desktop main.cpp MainWindow.cpp MessagingWindow.cpp RunningBar.cpp RunningPanels.cpp PalmView.cpp CardsWindow.cpp CardFilesWindow.cpp SyncWindow.cpp SyncFiles.cpp ZaurusPcLinkDialog.cpp InstallerRunner.cpp LicencesDialog.cpp licences.qrc frondbench.qrc)
if(WIN32)
  enable_language(RC)
  set_target_properties(frond-desktop PROPERTIES WIN32_EXECUTABLE ON)
  set(FROND_INSTALL_SHIM_DIR ${CMAKE_BINARY_DIR}/installer-shims)
  add_library(InstAide SHARED installer-shims/InstAide.cpp)
  add_library(CondMgr SHARED installer-shims/CondMgr.cpp)
  add_library(HSAPI SHARED installer-shims/HsApi.cpp)
  set_target_properties(InstAide CondMgr HSAPI PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY ${FROND_INSTALL_SHIM_DIR})
  add_executable(HotSync installer-shims/HotSync.cpp installer-shims/hotsync-version.rc)
  add_executable(Instapp installer-shims/InstallApp.cpp)
  add_executable(CEAppMgr installer-shims/InstallApp.cpp)
  add_executable(RunInstaller installer-shims/RunInstaller.cpp)
  foreach(shim HotSync Instapp CEAppMgr RunInstaller)
    target_sources(${shim} PRIVATE installer-shims/as-invoker.rc)
    target_include_directories(${shim} PRIVATE installer-shims)
    set_target_properties(${shim} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${FROND_INSTALL_SHIM_DIR})
    if(MINGW)
      target_link_options(${shim} PRIVATE -municode)
    endif()
  endforeach()
  if(MINGW)
    foreach(shim InstAide CondMgr HSAPI HotSync Instapp CEAppMgr RunInstaller)
      get_target_property(shim_options ${shim} LINK_OPTIONS)
      list(REMOVE_ITEM shim_options "-Wl,--wrap=rename")
      set_property(TARGET ${shim} PROPERTY LINK_OPTIONS "${shim_options}")
      target_link_options(${shim} PRIVATE -static -static-libgcc -static-libstdc++)
    endforeach()
    target_link_options(InstAide PRIVATE -Wl,--kill-at)
    target_link_options(CondMgr PRIVATE -Wl,--kill-at)
    target_link_options(HSAPI PRIVATE -Wl,--kill-at)
  endif()
  target_link_libraries(RunInstaller PRIVATE advapi32)
  target_link_libraries(frond-desktop PRIVATE msi)
  add_dependencies(frond-desktop InstAide CondMgr HSAPI HotSync Instapp CEAppMgr RunInstaller)
endif()
target_link_libraries(frond-desktop PRIVATE frond-client frond-card-files frond-dialogs frond-hub frond-print frond-host-battery frond-sync-store Qt6::Widgets)
if(TARGET PkgConfig::XCB)
  target_link_libraries(frond-desktop PRIVATE PkgConfig::XCB)
  target_compile_definitions(frond-desktop PRIVATE FROND_XCB)
endif()
include(CTest)
# The tests are in the dev/ checkout, when it is there.
if(BUILD_TESTING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../dev/desktop/tests.cmake")
  include("${CMAKE_CURRENT_SOURCE_DIR}/../dev/desktop/tests.cmake")
endif()
install(TARGETS frond-desktop RUNTIME DESTINATION bin)
