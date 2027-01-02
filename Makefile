.PHONY: all clean prepare
BUILD_JOBS ?= 4
# Everything rebuildable the build makes goes under OBJ_ROOT: the core's objects, Dynarmic, the
# desktop build and the test binaries. out/ holds the binaries you run. The rest of build/ is
# evidence and results, so OBJ_ROOT and out/ can each be a link to a faster disk.
OBJ_ROOT ?= build/out
# Dynarmic's CMake build folder. With ccache it stays under the checkout (a few tens of MB), as
# CMake resolves a link to the scratch disk and ccache then sees a different working folder in
# every worktree, so none of its objects would hit.
DYNARMIC_OBJ ?= $(if $(and $(CCACHE_CMAKE),$(filter build/out,$(OBJ_ROOT))),build/dynarmic,$(OBJ_ROOT)/dynarmic)
# The Docker package builds (deb-arm64, appimage) keep their work folders, build/arm64 and
# build/appimage, under PKG_ROOT.
PKG_ROOT ?= build
export FROND_PKG_ROOT = $(abspath $(PKG_ROOT))
# A link left pointing at a wiped folder stops the build here.
$(foreach l,$(OBJ_ROOT) out,$(if $(shell test -L '$(l)' && test ! -e '$(l)' && echo x),$(error $(l) is a link to a missing folder ($(shell readlink '$(l)')): recreate that folder, or remove the link)))
$(shell mkdir -p $(OBJ_ROOT))
# Packages build the core with packaging/core-build.mk, so without asserts, and keep its objects apart from an
# ordinary build's.
CORE_OBJ = $(OBJ_ROOT)/core
ifneq ($(filter deb package-cores,$(MAKECMDGOALS)),)
include packaging/core-build.mk
CORE_OBJ = $(OBJ_ROOT)/core-package
# The runners are linked there too, so neither kind of build picks up the other's.
UARM_BIN = $(abspath $(CORE_OBJ))/cp-uarm$(EXE_SUFFIX)
CLOUDPILOT_BIN = $(abspath $(CORE_OBJ))/frond-68k$(EXE_SUFFIX)
UARM_BIN_FLAGS = BINARY_NATIVE=$(UARM_BIN)
CLOUDPILOT_BIN_FLAGS = BINARY_NATIVE=$(CLOUDPILOT_BIN)
endif
UARM_BIN ?= core/src/uarm/cp-uarm$(EXE_SUFFIX)
CLOUDPILOT_BIN ?= core/src/cloudpilot/frond-68k$(EXE_SUFFIX)
# The core sub-makes put each folder's objects in FROND_CORE_OBJ/<folder>/.
CORE_OBJ_FLAGS = FROND_CORE_OBJ=$(abspath $(CORE_OBJ))
UARM_OBJ = $(CORE_OBJ)/uarm/.build
# The link lists below take every object in UARM_OBJ, so drop the ones whose source was removed.
$(shell rm -f $(UARM_OBJ)/uarm/jit_sh3_dynarmic.o)
COMMON_OBJ = $(CORE_OBJ)/common/.build
COMMON_LIB = $(CORE_OBJ)/common/libcommon.a
COMMON_NET_LIB = $(CORE_OBJ)/common/libcommon-net.a
CLOUDPILOT_OBJ = $(CORE_OBJ)/cloudpilot/.build-frond
# The desktop's CMake build, on the resolved path: moc writes includes relative to it, and those
# go wrong through a link.
DESKTOP_BUILD = $(realpath $(OBJ_ROOT))/desktop
DESKTOP_DEV_PATHS ?= ON
# Test scripts find the test binaries and probes here.
export FROND_OBJ = $(abspath $(OBJ_ROOT))
# libcommon-net.a: the core's .o files include HostInfrared's phone (SlirpIp).
include core/src/Makefile.host

CPU_TEST_LDLIBS ?= $(COMMON_NET_LIB) $(COMMON_LIB) -lz -lpthread $(shell pkg-config --libs slirp) $(PLATFORM_LIBS)

# The Fast engine (Dynarmic JIT) is built in on x86-64 and arm64 hosts; FROND_FAST=0 leaves it out.
# Its source is in vendor/dynarmic and it's built in build/out/dynarmic.
FROND_FAST ?= $(if $(filter x86_64 aarch64 arm64,$(HOST_ARCH)),1,0)
DYNARMIC_SRC ?= vendor/dynarmic
# Boost headers for Dynarmic: found on the default paths on Linux and in MSYS2; the library prefix is
# passed to cmake on macOS.
DYNARMIC_CMAKE_ARGS ?= $(if $(filter macos,$(HOST_OS)),-DCMAKE_PREFIX_PATH=$(MACOS_LIB_PREFIX))
JIT_LIBS = $(DYNARMIC_OBJ)/src/dynarmic/libdynarmic.a $(DYNARMIC_OBJ)/externals/mcl/src/libmcl.a \
	$(DYNARMIC_OBJ)/externals/fmt/libfmt.a \
	$(if $(filter x86_64,$(HOST_ARCH)),$(DYNARMIC_OBJ)/externals/zydis/libZydis.a \
	$(DYNARMIC_OBJ)/externals/zydis/zycore/libZycore.a)
ifeq ($(FROND_FAST),1)
CORE_JIT_DEPS = $(DYNARMIC_OBJ)/.built
CORE_JIT_FLAGS = FROND_DYNARMIC_SRC=$(abspath $(DYNARMIC_SRC)) FROND_DYNARMIC_LIBS="$(abspath $(JIT_LIBS))"
CPU_TEST_LDLIBS += $(JIT_LIBS)
endif

all: out/frond desktop

# The core's source is in core/ and builds from there, so there is nothing to prepare.
# Targets still list prepare so they keep their order under -j.
prepare:

.PHONY: FORCE
FORCE:

ifneq ($(filter deb,$(MAKECMDGOALS)),)
export FROND_MAEMO_CODECS := 1
endif
export MAEMO_CODEC_ROOT ?= $(abspath $(OBJ_ROOT))/maemo-codecs
include core/src/uarm/maemo-codecs.mk

out/frond: $(COMMON_LIB) $(COMMON_NET_LIB) $(CORE_JIT_DEPS) $(MAEMO_CODEC_DEP)
	$(MAKE) -C core/src/uarm $(CORE_OBJ_FLAGS) $(UARM_BIN_FLAGS) bin $(CORE_JIT_FLAGS)
	mkdir -p out
	cp $(UARM_BIN) out/frond$(EXE_SUFFIX).new
	mv -f out/frond$(EXE_SUFFIX).new out/frond$(EXE_SUFFIX)

# The 68k runner for DragonBall devices, from Cloudpilot's core in src/cloudpilot.
out/frond-68k: $(COMMON_LIB) $(COMMON_NET_LIB)
	$(MAKE) -C core/src/cloudpilot $(CORE_OBJ_FLAGS) $(CLOUDPILOT_BIN_FLAGS) FROND_68K=1 bin
	mkdir -p out
	cp $(CLOUDPILOT_BIN) out/frond-68k$(EXE_SUFFIX).new
	mv -f out/frond-68k$(EXE_SUFFIX).new out/frond-68k$(EXE_SUFFIX)

# Build the PE shims for a Linux desktop that runs installers through Wine.
WINDOWS_SHIM_CXX ?= i686-w64-mingw32-g++
WINDOWS_SHIM_WINDRES ?= $(shell $(WINDOWS_SHIM_CXX) -dumpmachine)-windres
WINDOWS_SHIM_OUT ?= out/installer-shims
.PHONY: installer-shims
installer-shims:
	mkdir -p "$(WINDOWS_SHIM_OUT)"
	$(WINDOWS_SHIM_WINDRES) -I desktop/installer-shims -i desktop/installer-shims/as-invoker.rc -o "$(WINDOWS_SHIM_OUT)/as-invoker.o"
	$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -shared -Wl,--kill-at \
		desktop/installer-shims/InstAide.cpp -o "$(WINDOWS_SHIM_OUT)/InstAide.dll"
	$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -shared -Wl,--kill-at \
		desktop/installer-shims/CondMgr.cpp -o "$(WINDOWS_SHIM_OUT)/CondMgr.dll"
	$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -shared -Wl,--kill-at \
		desktop/installer-shims/HsApi.cpp -o "$(WINDOWS_SHIM_OUT)/HSAPI.dll"
	$(WINDOWS_SHIM_WINDRES) -i desktop/installer-shims/hotsync-version.rc -o "$(WINDOWS_SHIM_OUT)/hotsync-version.o"
	$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -municode desktop/installer-shims/HotSync.cpp \
		"$(WINDOWS_SHIM_OUT)/hotsync-version.o" "$(WINDOWS_SHIM_OUT)/as-invoker.o" -o "$(WINDOWS_SHIM_OUT)/HotSync.exe"
	if $(WINDOWS_SHIM_CXX) -dumpmachine | grep -q '^i686-'; then \
		$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -shared desktop/installer-shims/Sync20.cpp desktop/installer-shims/Sync20.def -o "$(WINDOWS_SHIM_OUT)/Sync20.dll" && \
		$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -shared desktop/installer-shims/HsLog20.cpp desktop/installer-shims/HsLog20.def -o "$(WINDOWS_SHIM_OUT)/HsLog20.dll" && \
		$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -municode desktop/installer-shims/PalmConduitHost.cpp "$(WINDOWS_SHIM_OUT)/as-invoker.o" -o "$(WINDOWS_SHIM_OUT)/PalmConduitHost.exe"; \
	fi
	$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -municode \
		desktop/installer-shims/InstallApp.cpp "$(WINDOWS_SHIM_OUT)/as-invoker.o" -o "$(WINDOWS_SHIM_OUT)/Instapp.exe"
	cp "$(WINDOWS_SHIM_OUT)/Instapp.exe" "$(WINDOWS_SHIM_OUT)/CEAppMgr.exe"
	$(WINDOWS_SHIM_CXX) -std=c++17 -O2 -static -municode \
		desktop/installer-shims/RunInstaller.cpp "$(WINDOWS_SHIM_OUT)/as-invoker.o" -ladvapi32 -o "$(WINDOWS_SHIM_OUT)/RunInstaller.exe"
	rm "$(WINDOWS_SHIM_OUT)/as-invoker.o" "$(WINDOWS_SHIM_OUT)/hotsync-version.o"

# The sync manager's profiles, install queue and backups from the command line.
out/frond-sync: $(COMMON_LIB) core/src/common/sync/SyncTool.cpp
	mkdir -p out
	$(CXX) -std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -Icore/src/common/sync core/src/common/sync/SyncTool.cpp \
		$(COMMON_LIB) -lpthread -o out/frond-sync$(EXE_SUFFIX)

# The h4350's legacy ActiveSync PPP helper, run through tools/palm-pppd.sh --rapi-port.
out/frond-legacy-ppp: $(COMMON_NET_LIB) $(COMMON_LIB) tools/frond-legacy-ppp.cpp
	mkdir -p out
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Icore/src/common tools/frond-legacy-ppp.cpp \
		$(COMMON_NET_LIB) $(COMMON_LIB) -lpthread $(shell pkg-config --libs slirp) -o $@

# Convert a Sony CLIÉ Handheld Engine split ROM ZIP into a boot image.
.PHONY: clie-hhe-import
clie-hhe-import: $(OBJ_ROOT)/clie-hhe-import
$(OBJ_ROOT)/clie-hhe-import: tools/clie-hhe-import.cpp $(COMMON_LIB)
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Werror -Icore/src/common $< $(COMMON_LIB) -o $@

# The h4350 DiskOnChip writer that tools/ipaq-h4350-import.py runs.
H4350_DOC_DIR = core/src/uarm/uarm
H4350_DOC_IMAGE = $(H4350_DOC_DIR)/h4350_doc_image.cpp $(H4350_DOC_DIR)/h4350_doc_ecc.cpp
H4350_DOC_FLAGS = -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -I$(H4350_DOC_DIR) -Icore/src/common

.PHONY: ipaq-h4350-doc
ipaq-h4350-doc: $(OBJ_ROOT)/ipaq-h4350-doc
$(OBJ_ROOT)/ipaq-h4350-doc: tools/ipaq-h4350-doc.cpp $(H4350_DOC_IMAGE) $(H4350_DOC_DIR)/h4350_doc.h core/src/common/h4350_firmware.h
	mkdir -p $(OBJ_ROOT)
	$(CXX) $(H4350_DOC_FLAGS) tools/ipaq-h4350-doc.cpp $(H4350_DOC_IMAGE) -o $@

.PHONY: out/frond

# Empties OBJ_ROOT and out/ and leaves them in place, as either can be a link. The rest of build/
# is evidence and stays.
clean:
	find $(OBJ_ROOT)/ out/ -mindepth 1 -maxdepth 1 -exec rm -rf {} + 2>/dev/null || true
	rm -rf build/dynarmic
	-$(MAKE) -C core/src/common $(CORE_OBJ_FLAGS) clean
	-$(MAKE) -C core/src/uarm $(CORE_OBJ_FLAGS) clean
	-$(MAKE) -C core/src/cloudpilot $(CORE_OBJ_FLAGS) FROND_68K=1 clean
	rm -f core/src/uarm/cp-uarm-zodiac-developer
	rm -rf core/src/*/.build core/src/*/.build-* core/src/*/.deps core/src/*/.deps-*

.PHONY: desktop deb
desktop: out/frond
	cmake -S desktop -B $(DESKTOP_BUILD) -DCMAKE_BUILD_TYPE=RelWithDebInfo -DFROND_PREPARED_SOURCE=$(CURDIR)/core -DFROND_DEV_PATHS=$(DESKTOP_DEV_PATHS) $(CCACHE_CMAKE)
	+cmake --build $(DESKTOP_BUILD) --target frond-desktop --parallel $(BUILD_JOBS)
	cp $(DESKTOP_BUILD)/frond-desktop out/frond-desktop.new
	mv -f out/frond-desktop.new out/frond-desktop
# The Windows installer helpers, when the MinGW-w64 compiler is there; Run Windows installer needs them.
	@if command -v $(WINDOWS_SHIM_CXX) >/dev/null 2>&1 && command -v $(WINDOWS_SHIM_WINDRES) >/dev/null 2>&1; then \
		$(MAKE) --no-print-directory installer-shims; fi

# Packages leave out the checkout lookup for btvirt and the phone peer.
deb: DESKTOP_DEV_PATHS := OFF
deb: installer-shims desktop out/frond-68k build/bluetooth-provider/emulator/btvirt bluetooth-opp-peer
	python3 tools/package-deb.py

# The cores as every package builds them, for the Windows and macOS workflows.
.PHONY: package-cores
package-cores: out/frond out/frond-68k

# This Frond's Bluetooth radio. The pinned BlueZ source is fetched once with
# python3 tools/build-bluetooth-provider.py --fetch.
build/bluetooth-provider/emulator/btvirt: tools/bluez-bdaddr.patch
	python3 tools/build-bluetooth-provider.py --jobs $(BUILD_JOBS)

# arm64 package for Raspberry Pi OS trixie, cross built in Docker. Needs Docker and the BlueZ
# checkout from tools/build-bluetooth-provider.py --fetch (btvirt is cross built from it).
# core/ is copied fresh to $(PKG_ROOT)/arm64/source and mounted over core/, away from the host's objects.
ARM64_JOBS ?= 10
.PHONY: deb-arm64
deb-arm64: installer-shims
# btvirt is cross built from the BlueZ checkout as it stands, so it must carry the current patch.
	git -C $(BLUETOOTH_PROVIDER) diff --no-ext-diff --no-color HEAD | cmp -s - tools/bluez-bdaddr.patch || \
		{ echo "$(BLUETOOTH_PROVIDER) doesn't carry tools/bluez-bdaddr.patch: run python3 tools/build-bluetooth-provider.py" >&2; exit 1; }
	mkdir -p $(PKG_ROOT)/arm64 build/arm64 out
	rm -rf $(PKG_ROOT)/arm64/source
	python3 tools/copy-core.py $(abspath $(PKG_ROOT))/arm64/source
	docker build -t frond-arm64-cross tools/arm64
	docker run --rm --user $$(id -u):$$(id -g) -e FROND_COMMIT="$$(python3 packaging/library_list.py commit)" -e JOBS=$(ARM64_JOBS) \
		-e SOURCE_DATE_EPOCH=$${SOURCE_DATE_EPOCH:-$$(git log -1 --format=%ct)} \
		-v $(CURDIR):/src -v $(abspath $(PKG_ROOT))/arm64:/src/build/arm64 -v $(abspath $(PKG_ROOT))/arm64/source:/src/core \
		-v "$$(realpath out):/frond-package-out" -v "$$(realpath $(WINDOWS_SHIM_OUT)):/installer-shims:ro" -e FROND_SHIMS=/installer-shims -w /src frond-arm64-cross tools/arm64/build.sh

# AppImages for x86-64 and arm64, built in Docker on Debian 12 so they run on glibc 2.36 and newer
# (tools/appimage/). Needs Docker and the BlueZ checkout from tools/build-bluetooth-provider.py --fetch.
# The prepared copy of core/ is mounted over /src/core. The arm64 one is cross built.
APPIMAGE_JOBS ?= 10
define build-appimage
	git -C $(BLUETOOTH_PROVIDER) diff --no-ext-diff --no-color HEAD | cmp -s - tools/bluez-bdaddr.patch || \
		{ echo "$(BLUETOOTH_PROVIDER) doesn't carry tools/bluez-bdaddr.patch: run python3 tools/build-bluetooth-provider.py" >&2; exit 1; }
	mkdir -p $(PKG_ROOT)/appimage build/appimage
	rm -rf $(PKG_ROOT)/appimage/$(1)/source
	python3 tools/copy-core.py $(abspath $(PKG_ROOT))/appimage/$(1)/source
	docker build -t frond-appimage-$(2) --build-arg ARCH=$(2) tools/appimage
	docker run --rm --user $$(id -u):$$(id -g) -e FROND_COMMIT="$$(python3 packaging/library_list.py commit)" -e JOBS=$(APPIMAGE_JOBS) -e ARCH=$(1) \
		-e SOURCE_DATE_EPOCH=$${SOURCE_DATE_EPOCH:-$$(git log -1 --format=%ct)} \
		-v $(CURDIR):/src -v $(abspath $(PKG_ROOT))/appimage:/src/build/appimage \
		-v $(abspath $(PKG_ROOT))/appimage/$(1)/source:/src/core \
		-v "$$(realpath $(WINDOWS_SHIM_OUT)):/installer-shims:ro" -e FROND_SHIMS=/installer-shims -w /src frond-appimage-$(2) tools/appimage/build.sh
	SOURCE_DATE_EPOCH=$${SOURCE_DATE_EPOCH:-$$(git log -1 --format=%ct)} python3 tools/appimage/make-appimage.py --arch $(1)
endef
.PHONY: appimage appimage-arm64
appimage: installer-shims
	$(call build-appimage,x86_64,amd64)
appimage-arm64: installer-shims
	$(call build-appimage,aarch64,arm64)

.PHONY: $(COMMON_NET_LIB)
$(COMMON_NET_LIB):
	$(MAKE) -C core/src/common $(CORE_OBJ_FLAGS) net

.PHONY: $(COMMON_LIB)
$(COMMON_LIB):
	$(MAKE) -C core/src/common $(CORE_OBJ_FLAGS) bin

.PHONY: device-profiles
device-profiles: prepare
	mkdir -p out
	$(CXX) -std=c++17 -O2 -Icore/src/common tools/device-profiles.cpp -o out/frond-device-profiles

.PHONY: generate-device-data check-device-data
generate-device-data: prepare
	python3 tools/generate-device-data.py
check-device-data: prepare
	python3 tools/generate-device-data.py --check

# FrondBench, a Palm benchmark for calibrating emulated CPU speed.
PALM_SDK ?= $(HOME)/Projects/palm/palm-os-sdk/sdk-5r3
FRONDBENCH_DIR := $(OBJ_ROOT)/frondbench
FRONDBENCH_SRC := tools/frondbench
.PHONY: frondbench
frondbench: $(FRONDBENCH_DIR)/FrondBench.prc
FRONDBENCH_INCLUDES = -I$(PALM_SDK)/include $(addprefix -I,$(shell find $(PALM_SDK)/include -mindepth 1 -type d))
FRONDBENCH_OBJS := $(addprefix $(FRONDBENCH_DIR)/,frondbench.o detail.o tests.o store.o cpu-68k.o segments.o segments.ld)
$(FRONDBENCH_DIR)/FrondBench.prc: $(wildcard $(FRONDBENCH_SRC)/*.[chS]) $(FRONDBENCH_SRC)/frondbench.rcp $(FRONDBENCH_SRC)/frondbench.def \
		$(FRONDBENCH_SRC)/fixdates.py tools/frondbench-ce/cpu-arm.S tools/frondbench-ce/cpu.h
	mkdir -p $(FRONDBENCH_DIR)
	for part in frondbench detail tests store; do \
		m68k-palmos-gcc -O2 -Wall -Wno-unknown-pragmas $(FRONDBENCH_INCLUDES) \
			-c $(FRONDBENCH_SRC)/$$part.c -o $(FRONDBENCH_DIR)/$$part.o || exit 1; \
	done
	m68k-palmos-gcc -c $(FRONDBENCH_SRC)/cpu-68k.S -o $(FRONDBENCH_DIR)/cpu-68k.o
	m68k-palmos-multigen -b $(FRONDBENCH_DIR)/segments $(FRONDBENCH_SRC)/frondbench.def
	m68k-palmos-gcc -c $(FRONDBENCH_DIR)/segments.s -o $(FRONDBENCH_DIR)/segments.o
	m68k-palmos-gcc -L$(PALM_SDK)/lib/m68k-palmos-coff $(FRONDBENCH_OBJS) -lPalmOSGlue -o $(FRONDBENCH_DIR)/frondbench
	arm-palmos-gcc -O2 -fpic -march=armv4 -Wall -W -c $(FRONDBENCH_SRC)/native.c -o $(FRONDBENCH_DIR)/native.o
	arm-palmos-gcc -DASM_NO_CODE -c tools/frondbench-ce/cpu-arm.S -o $(FRONDBENCH_DIR)/cpu-arm.o
	arm-palmos-gcc -DASM_ONLY_CODE -DASM_CODE_ADDS=15360 -c tools/frondbench-ce/cpu-arm.S -o $(FRONDBENCH_DIR)/code-arm.o
	arm-palmos-gcc -nostartfiles -nostdlib -Wl,-Ttext=0,-e,native_main $(FRONDBENCH_DIR)/native.o $(FRONDBENCH_DIR)/cpu-arm.o \
		-o $(FRONDBENCH_DIR)/native
	arm-palmos-objcopy -O binary -j .text $(FRONDBENCH_DIR)/native $(FRONDBENCH_DIR)/armc0001.bin
	arm-palmos-objcopy -O binary -j .text $(FRONDBENCH_DIR)/code-arm.o $(FRONDBENCH_DIR)/armc0002.bin
	cd $(FRONDBENCH_SRC) && pilrc -q -ro frondbench.rcp $(abspath $(FRONDBENCH_DIR))/frondbench.ro
	build-prc -o $@ $(FRONDBENCH_SRC)/frondbench.def $(FRONDBENCH_DIR)/frondbench $(FRONDBENCH_DIR)/frondbench.ro \
		$(FRONDBENCH_DIR)/armc0001.bin $(FRONDBENCH_DIR)/armc0002.bin
	python3 $(FRONDBENCH_SRC)/fixdates.py $@

# FrondBench for Windows CE, one exe for every ARM handheld. Needs the cegcc arm-mingw32ce compiler.
CEGCC ?= /opt/mingw32ce
FRONDBENCH_CE_DIR := $(OBJ_ROOT)/frondbench-ce
FRONDBENCH_CE_SRC := tools/frondbench-ce
FRONDBENCH_CE_SOURCES := $(addprefix $(FRONDBENCH_CE_SRC)/,main.c run.c util.c info.c processor.c memory.c system.c screen.c storage.c)
FRONDBENCH_CE_TOOL = LD_LIBRARY_PATH=$(CEGCC)/compat PATH=$(CEGCC)/bin:$$PATH arm-mingw32ce-
# Copy the helper to the emulated iPAQ h4350, Axim X51v or iPAQ 210 and open it for each transfer.
.PHONY: ce-clipboard
ce-clipboard: $(OBJ_ROOT)/FrondClipboard.exe
$(OBJ_ROOT)/FrondClipboard.exe: tools/ce-clipboard.c $(FRONDBENCH_CE_SRC)/fixdate.py
	mkdir -p $(dir $@)
	$(FRONDBENCH_CE_TOOL)gcc -std=gnu99 -O2 -marm -march=armv4 -Wall -Wextra -D_WIN32_WCE=0x0420 -DUNICODE -D_UNICODE \
		-nostartfiles -nostdlib -Wl,-e,entry -Wl,--subsystem,wince:4.20 $(CE_CLIP_TEST) $< -lgcc -lcoredll -o $@
	$(FRONDBENCH_CE_TOOL)strip $@
	python3 $(FRONDBENCH_CE_SRC)/fixdate.py $@

.PHONY: frondbench-ce
frondbench-ce: $(FRONDBENCH_CE_DIR)/FrondBench.exe
$(FRONDBENCH_CE_DIR)/FrondBench.exe: $(FRONDBENCH_CE_SOURCES) $(wildcard $(FRONDBENCH_CE_SRC)/*.h) \
		$(FRONDBENCH_CE_SRC)/cpu-arm.S $(FRONDBENCH_CE_SRC)/frondbench.rc $(FRONDBENCH_CE_SRC)/fixdate.py
	mkdir -p $(FRONDBENCH_CE_DIR)
	$(FRONDBENCH_CE_TOOL)windres $(FRONDBENCH_CE_SRC)/frondbench.rc $(FRONDBENCH_CE_DIR)/frondbench.res.o
	$(FRONDBENCH_CE_TOOL)gcc -O2 -march=armv4 -fno-strict-aliasing -Wall -Wextra -D_WIN32_WCE=0x0420 -DUNICODE -D_UNICODE \
		-nostartfiles -nostdlib -Wl,-e,entry -Wl,--subsystem,wince:4.20 $(FRONDBENCH_CE_SOURCES) $(FRONDBENCH_CE_SRC)/cpu-arm.S \
		$(FRONDBENCH_CE_DIR)/frondbench.res.o -lgcc -lcoredll -o $@
	$(FRONDBENCH_CE_TOOL)strip $@
	python3 $(FRONDBENCH_CE_SRC)/fixdate.py $@

# FrondBench for Linux on the ARM Zaurus models, one static program with no C library, and an .ipk of it.
FRONDBENCH_LINUX_DIR := $(OBJ_ROOT)/frondbench-linux
FRONDBENCH_LINUX_SRC := tools/frondbench-linux
FRONDBENCH_LINUX_GCC ?= arm-linux-gnueabi-gcc
FRONDBENCH_LINUX_VERSION = $(shell sed -n 's/^.define VERSION_TEXT "\(.*\)"/\1/p' $(FRONDBENCH_LINUX_SRC)/bench.h)
FRONDBENCH_LINUX_SOURCES := $(addprefix $(FRONDBENCH_LINUX_SRC)/,start.S linux.c main.c run.c util.c info.c processor.c \
	cpu-more.S memory.c system.c screen.c storage.c) $(FRONDBENCH_CE_SRC)/cpu-arm.S
.PHONY: frondbench-linux
frondbench-linux: $(FRONDBENCH_LINUX_DIR)/frondbench
$(FRONDBENCH_LINUX_DIR)/frondbench: $(FRONDBENCH_LINUX_SOURCES) $(wildcard $(FRONDBENCH_LINUX_SRC)/*.h) \
		$(FRONDBENCH_CE_SRC)/cpu.h $(FRONDBENCH_LINUX_SRC)/make-ipk.py
	mkdir -p $(FRONDBENCH_LINUX_DIR)
	$(FRONDBENCH_LINUX_GCC) -O2 -march=armv5te -marm -mfloat-abi=soft -std=gnu11 -ffreestanding -fno-strict-aliasing \
		-fno-stack-protector -fno-pic -fno-tree-loop-distribute-patterns -fno-asynchronous-unwind-tables -Wall -Wextra \
		-nostdlib -nostartfiles -static -no-pie -Wl,--build-id=none -s $(FRONDBENCH_LINUX_SOURCES) -lgcc -o $@
	rm -f $(FRONDBENCH_LINUX_DIR)/*.ipk
	python3 $(FRONDBENCH_LINUX_SRC)/make-ipk.py $@ $(FRONDBENCH_LINUX_VERSION) \
		$(FRONDBENCH_LINUX_DIR)/frondbench_$(FRONDBENCH_LINUX_VERSION)_arm.ipk

# The same for MIPS (Windows CE 3.0) and SH-3 (Windows CE 2.0). GCC has no SH-3 here, so the assembler checks that nothing newer is used.
FRONDBENCH_CE_SH3 := $(FRONDBENCH_CE_DIR)/sh3/FrondBench.exe
FRONDBENCH_CE_MIPS := $(FRONDBENCH_CE_DIR)/mips/FrondBench.exe
FRONDBENCH_CE_PARTS := $(basename $(notdir $(FRONDBENCH_CE_SOURCES))) runtime imports
$(FRONDBENCH_CE_SH3): CE_TOOL := sh4-linux-gnu-
$(FRONDBENCH_CE_SH3): CE_FLAGS := -DSHx -m4-nofpu -ml -mdiv=call-div1
$(FRONDBENCH_CE_SH3): CE_AS := --isa=sh3 -little
$(FRONDBENCH_CE_SH3): CE_LD := -m shlelf_linux
$(FRONDBENCH_CE_SH3): CE_VERSION := 2.0
$(FRONDBENCH_CE_SH3): CE_PARTS := $(FRONDBENCH_CE_PARTS) cpu-sh3 runtime-sh3
$(FRONDBENCH_CE_MIPS): CE_TOOL := mipsel-linux-gnu-
$(FRONDBENCH_CE_MIPS): CE_FLAGS := -DMIPS -EL -mips3 -mabi=32 -msoft-float -mno-abicalls -G0
$(FRONDBENCH_CE_MIPS): CE_AS := -EL -mips3 -mabi=32 -msoft-float
$(FRONDBENCH_CE_MIPS): CE_LD := -m elf32ltsmip -z max-page-size=4096
$(FRONDBENCH_CE_MIPS): CE_VERSION := 3.0
$(FRONDBENCH_CE_MIPS): CE_PARTS := $(FRONDBENCH_CE_PARTS) cpu-mips
.PHONY: frondbench-ce-sh3 frondbench-ce-mips
frondbench-ce-sh3: $(FRONDBENCH_CE_SH3)
frondbench-ce-mips: $(FRONDBENCH_CE_MIPS)
$(FRONDBENCH_CE_SH3) $(FRONDBENCH_CE_MIPS): $(FRONDBENCH_CE_SOURCES) $(wildcard $(addprefix $(FRONDBENCH_CE_SRC)/,*.h *.S)) \
		$(addprefix $(FRONDBENCH_CE_SRC)/,runtime.c link.ld pack.py)
	mkdir -p $(@D)
	set -e; for part in $(CE_PARTS); do source=$(FRONDBENCH_CE_SRC)/$$part.S; [ -f $$source ] || source=$(FRONDBENCH_CE_SRC)/$$part.c; \
		$(CE_TOOL)gcc $(CE_FLAGS) -O2 -Wall -Wextra -Wno-attributes -Wno-cast-function-type -fno-strict-aliasing -ffreestanding -fshort-wchar -fno-pic \
			-fno-stack-protector -fno-tree-loop-distribute-patterns -nostdinc \
			-isystem $$($(CE_TOOL)gcc -print-file-name=include) -isystem $(CEGCC)/arm-mingw32ce/include \
			'-D__declspec(x)=' -D__stdcall= -D__cdecl= -D_WIN32_WCE=0x0420 -DUNICODE -D_UNICODE -S $$([ $${source##*.} = c ] || echo -E) \
			$$source -o $(@D)/$$part.s; \
		$(CE_TOOL)as $(CE_AS) $(@D)/$$part.s -o $(@D)/$$part.o; done
	$(CE_TOOL)ld $(CE_LD) --no-warn-rwx-segments -T $(FRONDBENCH_CE_SRC)/link.ld $(addprefix $(@D)/,$(addsuffix .o,$(CE_PARTS))) -o $(@D)/FrondBench.elf
	python3 $(FRONDBENCH_CE_SRC)/pack.py $(@D)/FrondBench.elf $@ $(CE_VERSION)

# The job helper for Windows CE 2.0 on SH-3. tools/guest-channel/FrondJobs.exe is a copy of this.
GUEST_TOOL_DIR := $(OBJ_ROOT)/guest-tools
.PHONY: ce-jobs
ce-jobs: $(GUEST_TOOL_DIR)/FrondJobs.exe
$(GUEST_TOOL_DIR)/FrondJobs.exe: tools/guest-channel/FrondJobs.c tools/guest-channel/frond_channel.h
CE_SH3_PARTS := util.c runtime.c runtime-sh3.S imports.S
# A small program for Windows CE 2.0 on SH-3, from the source of the same name.
$(GUEST_TOOL_DIR)/%.exe: $(addprefix $(FRONDBENCH_CE_SRC)/,bench.h link.ld pack.py $(CE_SH3_PARTS))
	mkdir -p $(GUEST_TOOL_DIR)/$*
	set -e; for source in $(filter %/$*.c,$^) $(addprefix $(FRONDBENCH_CE_SRC)/,$(CE_SH3_PARTS)); do \
		part=$(GUEST_TOOL_DIR)/$*/$$(basename $${source%.*}); \
		sh4-linux-gnu-gcc -DSHx -m4-nofpu -ml -mdiv=call-div1 -O2 -Wall -Wextra -Wno-attributes -Wno-cast-function-type \
			-fno-strict-aliasing -ffreestanding -fshort-wchar -fno-pic -fno-stack-protector -fno-tree-loop-distribute-patterns \
			-nostdinc -isystem $$(sh4-linux-gnu-gcc -print-file-name=include) -isystem $(CEGCC)/arm-mingw32ce/include \
			'-D__declspec(x)=' -D__stdcall= -D__cdecl= -D_WIN32_WCE=0x0420 -DUNICODE -D_UNICODE -S \
			$$([ $${source##*.} = c ] || printf %s -E) $$source -o $$part.s; \
		sh4-linux-gnu-as --isa=sh3 -little $$part.s -o $$part.o; done
	sh4-linux-gnu-ld -m shlelf_linux --no-warn-rwx-segments -T $(FRONDBENCH_CE_SRC)/link.ld \
		$(addprefix $(GUEST_TOOL_DIR)/$*/,$*.o $(addsuffix .o,$(basename $(CE_SH3_PARTS)))) -o $(GUEST_TOOL_DIR)/$*/$*.elf
	python3 $(FRONDBENCH_CE_SRC)/pack.py $(GUEST_TOOL_DIR)/$*/$*.elf $@ 2.0

# Dynarmic for the Fast engine. FROND_JIT=1 or 0 picks the engine at run time over --engine.
# Its source, with Frond's changes, is in vendor/dynarmic. Ninja runs every time so edits there
# are rebuilt; the stamp only moves when libdynarmic.a changed. A build folder configured from
# another source path is wiped first. Native CMake on Windows records a drive-letter path.
$(DYNARMIC_OBJ)/.built: FORCE
	source_dir='$(abspath $(DYNARMIC_SRC))'; \
	$(if $(filter windows,$(HOST_OS)),source_dir=$$(cygpath -am "$$source_dir") &&) \
	{ grep -Fqx "CMAKE_HOME_DIRECTORY:INTERNAL=$$source_dir" "$(DYNARMIC_OBJ)/CMakeCache.txt" 2>/dev/null || rm -rf "$(DYNARMIC_OBJ)"; }
	[ -f $(DYNARMIC_OBJ)/build.ninja ] || cmake -S $(DYNARMIC_SRC) -B $(DYNARMIC_OBJ) -G Ninja -DCMAKE_BUILD_TYPE=Release \
		-DDYNARMIC_TESTS=OFF -DDYNARMIC_USE_BUNDLED_EXTERNALS=ON -DDYNARMIC_WARNINGS_AS_ERRORS=OFF \
		-DDYNARMIC_FRONTENDS=A32 -DDYNARMIC_USE_PRECOMPILED_HEADERS=OFF $(DYNARMIC_CMAKE_ARGS) $(CCACHE_CMAKE)
	ninja -C $(DYNARMIC_OBJ) -j$(BUILD_JOBS) dynarmic
	[ -f $@ ] && [ ! $(DYNARMIC_OBJ)/src/dynarmic/libdynarmic.a -nt $@ ] || touch $@

.PHONY: bluetooth-opp-peer
# The checkout tools/build-bluetooth-provider.py --fetch made and built.
BLUETOOTH_PROVIDER ?= build/bluetooth-provider
bluetooth-opp-peer: prepare $(COMMON_LIB) $(COMMON_NET_LIB) $(BLUETOOTH_PROVIDER)/emulator/btvirt
	python3 tools/build-bluetooth-opp-peer.py --source $(BLUETOOTH_PROVIDER) --common $(CORE_OBJ)/common

# Link protocol library (shared/link/): pairing, Noise KK, records and the channel mux. Monocypher is
# vendored unchanged in shared/link/monocypher/ and built as C.
LINK_SOURCES := shared/link/crypto.cpp shared/link/noise.cpp shared/link/wire.cpp shared/link/pairing.cpp shared/link/messages.cpp shared/link/mux.cpp shared/link/link.cpp
LINK_CXXFLAGS := -std=c++17 -O1 -g -Wall -Wextra -Werror

$(OBJ_ROOT)/link/monocypher.o: shared/link/monocypher/monocypher.c shared/link/monocypher/monocypher.h
	mkdir -p $(OBJ_ROOT)/link
	$(CC) -std=c99 -O2 -g -c $< -o $@

$(OBJ_ROOT)/link/libfrondlink.a: $(LINK_SOURCES) $(wildcard shared/link/*.h) $(OBJ_ROOT)/link/monocypher.o
	mkdir -p $(OBJ_ROOT)/link
	for f in $(LINK_SOURCES); do $(CXX) $(LINK_CXXFLAGS) -c $$f -o $(OBJ_ROOT)/link/$$(basename $$f .cpp).o || exit 1; done
	rm -f $@
	ar rcs $@ $(patsubst shared/link/%.cpp,$(OBJ_ROOT)/link/%.o,$(LINK_SOURCES)) $(OBJ_ROOT)/link/monocypher.o

# The PTY shim for frond-plp.py.
ifeq ($(HOST_OS),linux)
.PHONY: frond-plp
frond-plp: out/frond-plp-pty.so
out/frond-plp-pty.so: tools/frond-plp-pty.c
	mkdir -p out
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -shared -fPIC $< -ldl -o $@.new
	mv -f $@.new $@
endif

# Tests and development targets, when the dev/ checkout is there.
-include dev/dev.mk
