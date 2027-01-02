-include ../Makefile.local

CFLAGS_COMMON = -Wextra -Wall -Wno-unused-parameter
STD_C = -std=gnu99
INCLUDE = -I.

SOURCE_C = 							\
	zip/miniz.c 					\
	zip/zip.c					\
	sync/SqliteBuild.c \
	sync/SynceRapi.c

SOURCE_CXX = 						\
	audio/SonyMa2Fm.cpp \
	audio/SonyMa2Sound.cpp \
	CardImage.cpp 					\
	CardVolume.cpp 					\
	CPCrc.cpp 						\
	guest_tools/GuestJobs.cpp \
	guest_tools/Profiler.cpp \
	guest_tools/TimedInput.cpp \
	debug/Debugger.cpp					\
	RndisHost.cpp					\
	UsbDrive.cpp					\
	GunzipContext.cpp 				\
	GzipContext.cpp 				\
	CreateZipContext.cpp 			\
	ZipfileWalker.cpp 				\
	FileUtil.cpp 					\
	Logging.cpp						\
	encoding.cpp					\
	md5.cpp							\
	rom_info5.cpp					\
	palm_updater.cpp \
	treo650_import.cpp \
	tungsten_t5_import.cpp \
	lifedrive_import.cpp \
	treo680_import.cpp \
	treo700p_import.cpp \
	clie_hhe_import.cpp \
	newton/MnpLink.cpp \
	newton/DockProtocol.cpp \
	newton/Nsof.cpp \
	newton/DockServices.cpp \
	newton/PimRecords.cpp \
	sync/NewtonSync.cpp \
	newton_image.cpp \
	x51v_image.cpp \
	axim_updater.cpp \
	p900_image.cpp \
	be300_image.cpp \
	nokia_s80_image.cpp \
	nokia_e90_image.cpp \
	jornada720_image.cpp \
	jornada820_image.cpp \
	magiccap_image.cpp \
	magiccap/CardPackage.cpp \
	magiccap/Link.cpp \
	tungsten_import.cpp \
	treo600_import.cpp \
	device_emulator_firmware.cpp \
	session/rle.cpp					\
	session/session_file5.cpp		\
	savestate/Chunk.cpp				\
	savestate/ChunkProbe.cpp		\
	modem/HayesModem.cpp			\
	modem/MRouterCable.cpp \
	modem/PppServer.cpp				\
	radio/CellularLink.cpp \
	radio/PhoneLine.cpp \
	radio/Cmux.cpp \
	radio/MessagingStore.cpp \
	radio/MessagingRouter.cpp \
	radio/MmsService.cpp \
	radio/MmsWap.cpp \
	radio/PalmNetCml.cpp \
	radio/PalmNetMail.cpp \
	radio/PalmNetMailHost.cpp \
	radio/PalmNetMultiMail.cpp \
	radio/PalmNetMailMessage.cpp \
	radio/CdmaModem.cpp \
	radio/GsmModem.cpp \
	radio/SmsPdu.cpp \
	ir/Sir.cpp						\
	ir/IrLap.cpp					\
	ir/IrLmp.cpp					\
	ir/Ias.cpp						\
	ir/TinyTp.cpp					\
	ir/IrComm.cpp					\
	ir/IrPhone.cpp				\
	ir/IrPrinter.cpp			\
	ir/IrSync.cpp			\
	plp/PlpLink.cpp			\
	plp/PlpNcp.cpp			\
	plp/PlpServices.cpp		\
	plp/PlpSis.cpp			\
	sync/PsionBackup.cpp		\
	sync/EpocStore.cpp \
	sync/EpocPim.cpp \
	sync/EpocAgenda.cpp \
	sync/PsionSync.cpp \
	device/DeviceSession.cpp \
	device/PsionDevice.cpp \
	device/ZaurusPcLinkFiles.cpp \
	device/ZaurusDevice.cpp \
	device/ZaurusContacts.cpp \
	device/ZaurusSync.cpp \
	device/CasioDevice.cpp \
	device/SymbianDevice.cpp \
	device/PhoneFileSession.cpp \
	device/WindowsMobileDevice.cpp \
	device/WindowsMobilePim.cpp \
	device/PalmPim.cpp \
	device/PocketOutlookPim.cpp \
	device/PalmDevice.cpp \
	sync/PhoneBackup.cpp \
	sync/ConSvrSync.cpp \
	sync/MRouterPhone.cpp \
	sync/SyncMl.cpp \
	sync/SyncMlDoc.cpp \
	sync/SyncMlWbxml.cpp \
	sync/SyncMlDiscovery.cpp \
	sync/ObexIdentify.cpp \
	sync/NokiaSync.cpp \
	sync/PhoneStores.cpp \
	sync/VObject.cpp \
	sync/MagicCapSync.cpp \
	sync/PimRecord.cpp			\
	sync/PimRules.cpp				\
	sync/PimMerge.cpp				\
	sync/PimSync.cpp				\
	sync/PalmDb.cpp				\
	sync/InstallerFiles.cpp \
	sync/SyncStore.cpp			\
	sync/Dlp.cpp				\
	sync/DlpVfs.cpp			\
	sync/HotSync.cpp			\
	sync/PalmConduit.cpp \
	sync/Link.cpp				\
	sync/SyncManager.cpp \
	sync/ActiveSync.cpp \
	sync/PwiNote.cpp \
	sync/ActiveSyncFiles.cpp \
	sync/ActiveSyncPartnership.cpp \
	sync/Rra.cpp \
	sync/PocketOutlookRecord.cpp \
	sync/PocketOutlookNote.cpp \
	sync/PocketOutlookSync.cpp \
	sync/AirSync.cpp \
	sync/Wbxml.cpp \
	storage/TarStream.cpp \
	storage/Ext3Writer.cpp \
	storage/Fat32Writer.cpp \
	storage/ZaurusCf.cpp \
	storage/ZaurusLcFonts.cpp

SOURCE_C_NATIVE = $(SOURCE_C)
SOURCE_CXX_NATIVE = 				\
	$(SOURCE_CXX)					\
	Cli.cpp

LIBRARY_NATIVE = $(FROND_CORE_OBJ_DIR)libcommon.a
# libslirp behind PPP and Wi-Fi, a library of its own so only the cores link libslirp.
LIBRARY_NET = $(FROND_CORE_OBJ_DIR)libcommon-net.a
OBJECTS_NET = $(BUILDDIR_NATIVE)/net/SlirpIp.o $(BUILDDIR_NATIVE)/net/WifiRouter.o $(BUILDDIR_NATIVE)/net/DesktopLink.o \
	$(BUILDDIR_NATIVE)/net/WifiAuthenticator.o $(BUILDDIR_NATIVE)/net/WifiFrames.o $(BUILDDIR_NATIVE)/aes.o \
	$(BUILDDIR_NATIVE)/web/K163.o $(BUILDDIR_NATIVE)/web/SpinCrypto.o $(BUILDDIR_NATIVE)/web/SpinPki.o \
	$(BUILDDIR_NATIVE)/web/SpinSession.o $(BUILDDIR_NATIVE)/web/SpinTls.o $(BUILDDIR_NATIVE)/web/WebService.o \
	$(BUILDDIR_NATIVE)/web/CurlFetcher.o $(BUILDDIR_NATIVE)/web/HtmlToWmlc.o $(BUILDDIR_NATIVE)/web/WebText.o \
	$(BUILDDIR_NATIVE)/web/ImageToPbmp.o $(BUILDDIR_NATIVE)/web/StbImage.o
GARBAGE_EXTRA = $(LIBRARY_NET)

include ../Makefile.common

ifneq ($(HOST_OS),windows)
OBJECTS_NET += $(BUILDDIR_NATIVE)/net/LegacySyncLink.o $(BUILDDIR_NATIVE)/net/SerialSyncLink.o
endif

bin: $(LIBRARY_NATIVE)

net: $(LIBRARY_NET)

wifi_vendor = ../../../vendor/dynarmic
vpath aes.cpp $(wifi_vendor)/src/dynarmic/common/crypto
$(BUILDDIR_NATIVE)/aes.o $(BUILDDIR_NATIVE)/net/WifiAuthenticator.o $(BUILDDIR_NATIVE)/net/WifiFrames.o: CXXFLAGS_NATIVE_EXTRA += -I$(wifi_vendor)/src -I$(wifi_vendor)/externals/mcl/include

$(OBJECTS_NET): CXXFLAGS_NATIVE_EXTRA += $(shell pkg-config --cflags slirp)
# The desktop's page fetcher. Only binaries that install it (frond-68k) link libcurl.
$(BUILDDIR_NATIVE)/web/CurlFetcher.o: CXXFLAGS_NATIVE_EXTRA += $(shell pkg-config --cflags libcurl 2>/dev/null)

$(LIBRARY_NET): $(OBJECTS_NET)
	$(AR_NATIVE) cru $@ $^
	$(RANLIB_NATIVE) $@

.PHONY: bin net clean