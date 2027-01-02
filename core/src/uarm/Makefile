-include ../Makefile.local

CFLAGS_COMMON := \
	-Wextra -Wall -Wno-unused-parameter -Wno-unknown-pragmas \
	-Wno-visibility -Wno-constant-conversion -Wno-constant-logical-operand \
	-D_FILE_OFFSET_BITS=64

INCLUDE = -I./uarm -I../sh3 -I../v30 -I../x86 -I. -I../common -I../common/zip -I../argparse

STD_C ?= -std=gnu11

VOAAC_C := $(wildcard vo-aacenc/aacenc/basic_op/*.c vo-aacenc/aacenc/src/*.c vo-aacenc/common/*.c)

# The AMR encoder, vendor/opencore-amr. vo-aacenc has a norm_l too.
OPENCORE_AMR = ../../../vendor/opencore-amr
OPENCORE_AMR_NB = $(OPENCORE_AMR)/opencore/codecs_v2/audio/gsm_amr/amr_nb
OPENCORE_AMR_CXX := $(wildcard $(OPENCORE_AMR_NB)/common/src/*.cpp $(OPENCORE_AMR_NB)/enc/src/*.cpp)
OPENCORE_AMR_INCLUDE = -I$(OPENCORE_AMR)/oscl -I$(OPENCORE_AMR_NB)/common/include -I$(OPENCORE_AMR_NB)/enc/src
OPENCORE_AMR_FLAGS = -std=gnu++14 -w -fwrapv -fvisibility=hidden -Dnorm_l=opencore_norm_l

SOURCE_C = 								\
	$(VOAAC_C) \
	cputil.c							\
	uarm/uae/cpudefs.c 					\
	uarm/uae/cpuemu.c 					\
	uarm/uae/cpustbl.c 					\
	uarm/uae/readcpu.c 					\
	uarm/uae/newcpu.c

SOURCE_CXX =		 					\
	uarm/SoC.cpp 						\
	uarm/spitz_nand.cpp \
	uarm/tc6393.cpp \
	uarm/tc6393_display.cpp \
	uarm/tc6393_usb.cpp \
	uarm/tosa_wifi.cpp			\
	uarm/tosa_slots.cpp			\
	uarm/tosa_board.cpp \
	uarm/tosa_controls.cpp \
	uarm/spitz_nand_image.cpp \
	uarm/w100_display.cpp \
	uarm/w100_drawing.cpp \
	uarm/h4350_board.cpp \
	uarm/h4350_wifi.cpp \
	uarm/pxa_prism_socket.cpp \
	uarm/h4350_bluetooth.cpp \
	uarm/h4350_sd.cpp \
	uarm/h4350_doc.cpp \
	uarm/h4350_doc_ecc.cpp \
	uarm/h4350_doc_image.cpp \
	uarm/vz90_doc_image.cpp \
	uarm/x51v_doc_image.cpp \
	uarm/mdoc_h1.cpp \
	uarm/rx5915_doc_image.cpp \
	uarm/rx5915_english.cpp \
	uarm/ce_lzx.cpp \
	uarm/mbx2700g_2d.cpp \
	uarm/mbx2700g_3d.cpp \
	uarm/mbx2700g_pvrtc.cpp \
	uarm/mbx2700g.cpp \
	uarm/gles_hle.cpp \
	uarm/gles_hle_calls.cpp \
	uarm/gles_hle_gl.cpp \
	uarm/x51v_board.cpp \
	uarm/x51v_boot.cpp \
	uarm/spitz_pcmcia.cpp \
	uarm/microdrive_disk.cpp \
	uarm/spitz_cf_ethernet.cpp \
	uarm/Dcf660w.cpp \
	uarm/helen_omap1510.cpp              \
	uarm/soc_OMAP1510.cpp                \
	uarm/amr_encoder.cpp \
	uarm/soc_PXA.cpp					\
	uarm/soc_pv.cpp						\
	uarm/soc_TungstenT.cpp				\
	uarm/soc_IMX1.cpp					\
	uarm/soc_ClieTj.cpp					\
	uarm/soc_ClieHhe.cpp					\
	uarm/soc_HHE.cpp					\
	uarm/hhe_bcm_cf.cpp \
	uarm/hhe_prism_cf.cpp \
	uarm/hhe_dsp_aac.cpp \
	uarm/zodiac_bluetooth.cpp			\
	uarm/imx1_boot_probe.cpp			\
	uarm/imx1_bootstrap.cpp				\
	uarm/imx1_watchdog.cpp				\
	uarm/imx1_rtc.cpp					\
	uarm/imx1_aitc.cpp					\
	uarm/imx1_cgm.cpp					\
	uarm/imx1_gpio.cpp					\
	uarm/imx1_sysctrl.cpp				\
	uarm/imx1_eim.cpp					\
	uarm/imx1_timer.cpp					\
	uarm/imx1_i2c.cpp					\
	uarm/imx1_asp.cpp					\
	uarm/imx1_pwm.cpp					\
	uarm/soc_S3C2442.cpp				\
	uarm/soc_PalmZ22.cpp				\
	uarm/device_emulator_board.cpp		\
	uarm/device_emulator_folder.cpp		\
	uarm/device_emulator_folder_doc.cpp		\
	uarm/device_emulator_folder_host.cpp	\
	uarm/device_emulator_nor.cpp		\
	uarm/s3c2442_machine.cpp			\
	uarm/s3c2442_intc.cpp				\
	uarm/s3c2442_clock.cpp				\
	uarm/s3c2442_timer.cpp				\
	uarm/s3c2442_rtc.cpp				\
	uarm/s3c2442_gpio.cpp				\
	uarm/s3c2410_spi.cpp			\
	uarm/s3c2442_uart.cpp				\
	uarm/s3c2442_lcd.cpp				\
	uarm/s3c2442_nand.cpp				\
	uarm/s3c2442_sdi.cpp				\
	uarm/s3c2442_usbd.cpp				\
	uarm/s3c2442_adc.cpp				\
	uarm/s3c2442_audio_bus.cpp			\
	uarm/acx100.cpp					\
	uarm/wifi_access_point.cpp			\
	uarm/rx1950_nand_image.cpp			\
	uarm/rx5915_image.cpp				\
	uarm/rx5915_board.cpp				\
	uarm/sirf_gps.cpp					\
	uarm/libertas_gspi.cpp				\
	uarm/rx5915_boot.cpp				\
	uarm/soc_PXA3xx.cpp \
	uarm/pxa3xx_Registers.cpp \
	uarm/pxa3xx_DFC.cpp \
	uarm/pxa3xx_GCU.cpp \
	uarm/pxa3xx_gcu_2d.cpp \
	uarm/ipaq210_boot.cpp \
	uarm/ipaq210_usb.cpp \
	uarm/ipaq210_cf.cpp \
	uarm/soc_Ipaq210.cpp \
	uarm/ipaq210_nand_image.cpp			\
	uarm/soc_HpLx.cpp \
	uarm/hplx_machine.cpp \
	uarm/hplx_tools.cpp \
	uarm/arm_tools.cpp \
	uarm/CPU_observe.cpp \
	uarm/hplx_debugger.cpp \
	uarm/sh7707_bsc.cpp \
	uarm/sh7707_cpg.cpp \
	uarm/sh7707_dmac.cpp \
	uarm/sh7707_intc.cpp \
	uarm/sh7707_io.cpp \
	uarm/sh7707_soc.cpp \
	uarm/sh7707_timers.cpp \
	uarm/soc_Revo.cpp				\
	uarm/p900_flash.cpp \
	uarm/p900_baseband.cpp \
	uarm/p900_phone.cpp \
	uarm/p900_data.cpp \
	uarm/rita_intc.cpp \
	uarm/rita_timer.cpp \
	uarm/rita_uart.cpp \
	uarm/rita_board.cpp \
	uarm/p900_machine.cpp \
	uarm/helen_doc_image.cpp uarm/nokia_cmt.cpp uarm/nokia_isi.cpp uarm/nokia_xbus.cpp uarm/nokia_dsp.cpp uarm/nokia_tone.cpp \
	uarm/linda_machine.cpp uarm/linda_inner_io.cpp uarm/linda_cmt.cpp uarm/linda_mmc.cpp uarm/linda_cable_uart.cpp \
	uarm/linda_infrared.cpp uarm/linda_dsp_diag.cpp uarm/linda_doc_boot.cpp uarm/linda_dataflash.cpp \
	uarm/helen_machine.cpp \
	uarm/windermere_machine.cpp			\
	uarm/newton_machine.cpp \
	uarm/newton_voyager.cpp \
	uarm/newton_runt.cpp \
	uarm/newton_scc85c30.cpp \
	uarm/newton_lcd_a.cpp \
	uarm/soc_SA11x0.cpp		\
	uarm/sa1110_dma.cpp		\
	uarm/sa1110_icp.cpp		\
	uarm/sa1110_memory.cpp		\
	uarm/sa1110_usb_port.cpp		\
	uarm/sa1110_udc.cpp		\
	uarm/sa1110_wince_machine.cpp		\
	uarm/s1d13506.cpp		\
	uarm/sa1111.cpp		\
	uarm/jornada_link.cpp			\
	uarm/jornada820_board.cpp		\
	uarm/jornada720_board.cpp		\
	uarm/sa11x0_lcd.cpp		\
	uarm/netpad_ac97.cpp		\
	uarm/netpad_fpga.cpp		\
	uarm/netpad_mmc.cpp		\
	uarm/netpad_pic.cpp		\
	uarm/psion_thera.cpp		\
	uarm/sa11x0_uart.cpp		\
	uarm/soc_Eiger.cpp				\
	uarm/soc_Windermere.cpp			\
	uarm/windermere_timers.cpp			\
	uarm/windermere_ssp.cpp			\
	uarm/windermere_lcd.cpp			\
	uarm/pv_ic.cpp						\
	uarm/pv_timer.cpp					\
	uarm/pv_uart.cpp					\
	uarm/pv_hypercall_interface.cpp		\
	uarm/pv_display.cpp					\
	uarm/pv_keys.cpp					\
	uarm/pv_rtc.cpp 					\
	uarm/pv_audio.cpp 					\
	uarm/pv_touch.cpp 					\
	uarm/pv_sysctl.cpp					\
	uarm/pv_storage.cpp					\
	uarm/device_configuration.cpp 		\
	uarm/patch68k.cpp 					\
	uarm/peephole.cpp					\
	uarm/pace_patch.cpp					\
	uarm/app_launcher.cpp 				\
	uarm/timeutil.cpp					\
	uarm/keys.cpp 						\
	uarm/gdbstub.cpp 					\
	uarm/ROM.cpp						\
	uarm/RAM.cpp						\
	uarm/memory_buffer.cpp				\
	uarm/guest_memory.cpp				\
	uarm/jit_fastmem_arena.cpp				\
	uarm/mem.cpp						\
	uarm/syscall.cpp					\
	uarm/sdcard.cpp						\
	uarm/patches.cpp					\
	MainLoop.cpp						\
	uarm/patch_dispatch.cpp				\
	uarm/arm920_dcache.cpp					\
	uarm/icache.cpp						\
	uarm/CPU.cpp						\
	uarm/CPU_cost.cpp				\
	uarm/CPU_jit.cpp				\
	uarm/CPU_spin.cpp				\
	uarm/CPU_blit.cpp				\
	uarm/CPU_exec_mmu.cpp			\
	uarm/CPU_exec_arm920t.cpp		\
	uarm/CPU_exec_arm710t.cpp		\
	uarm/CPU_exec_arm925t.cpp		\
	uarm/CPU_exec_arm1136.cpp		\
	uarm/CPU_exec_arm926.cpp		\
	uarm/pace.cpp 						\
	uarm/MMU.cpp						\
	uarm/MPU.cpp						\
	uarm/pxa270_WMMX.cpp				\
	uarm/pxa270_KPC.cpp					\
	uarm/pxa270_IMC.cpp					\
	uarm/pxa270_OHCI.cpp					\
	uarm/pxa270_UDC.cpp					\
	uarm/pxa_TIMR.cpp 					\
	uarm/pxa_IC.cpp						\
	uarm/pxa_LCD.cpp					\
	uarm/pxa_DMA.cpp					\
	uarm/pxa_UART.cpp 					\
	uarm/pxa_SSP.cpp					\
	uarm/pxa_GPIO.cpp 					\
	uarm/pxa_AC97.cpp 					\
	uarm/pxa_I2S.cpp					\
	uarm/pxa_I2C.cpp					\
	uarm/pxa_MemCtrl.cpp				\
	uarm/pxa_PwrClk.cpp 				\
	uarm/pxa_PWM.cpp					\
	uarm/pxa_MMC.cpp					\
	uarm/pxa_RTC.cpp					\
	uarm/pxa255_DSP.cpp					\
	uarm/pxa255_UDC.cpp					\
	uarm/ac97dev_UCB1400.cpp			\
	uarm/sspdev_TSC2101.cpp				\
	uarm/w86l488.cpp					\
	uarm/tungsten_t3_board.cpp			\
	uarm/ac97dev_WM9712L.cpp			\
	uarm/omap_onenand.cpp		\
	uarm/nand.cpp 						\
	uarm/mmiodev_DiskOnChip.cpp \
	uarm/mmiodev_DiskOnChipG4.cpp \
	uarm/mmiodev_MdocH3.cpp \
	uarm/treo650_asic6.cpp \
	uarm/ds2761.cpp \
	uarm/mmiodev_DirectNAND.cpp			\
	uarm/uartdev_bcm2035.cpp			\
	uarm/SdioCard.cpp					\
	uarm/PalmSdioWifi.cpp				\
	uarm/vSD.cpp						\
	uarm/devicePalmTungstenE2.cpp 		\
	uarm/deviceSonyTG50.cpp \
	uarm/mmiodev_TG50uc.cpp \
	uarm/clie_nx_camera.cpp \
	uarm/clie_nz90_camera.cpp \
	uarm/baseline_jpeg.cpp \
	uarm/isp1362.cpp \
	uarm/isp1362_device.cpp \
	uarm/clie_nx_cf.cpp \
	uarm/sspdev_AD7873.cpp \
	uarm/i2sdev_AK4534.cpp \
	uarm/i2cdev_AN32502A.cpp \
	uarm/i2cdev_MT9V111.cpp \
	uarm/i2cdev_OV9640.cpp \
	uarm/pxa27x_QCI.cpp \
	uarm/camera_pattern.cpp \
	uarm/mmiodev_MemoryStickController.cpp \
	uarm/cp15mmu.cpp 					\
	uarm/vfpv2.cpp					\
	uarm/cp15mpu.cpp 					\
	uarm/memcpy.cpp						\
	uarm/native_boundary.cpp \
	uarm/zodiac_native.cpp \
	uarm/syscall_dispatch.cpp			\
	uarm/db_installer.cpp				\
	uarm/audio_queue.cpp				\
	uarm/db_list.cpp					\
	uarm/db_backup.cpp					\
	uarm/LibertasCF.cpp \
	uarm/LibertasSdio.cpp \
	uarm/Bcm2045.cpp \
	uarm/Bcm2045Usb.cpp \
	uarm/HostNetwork.cpp			\
	uarm/HostNetworkWin.cpp			\
	uarm/HostSerial.cpp			\
	uarm/HostInfrared.cpp \
	uarm/BcspTransport.cpp					\
	uarm/CsrBcspRadio.cpp					\
	uarm/BluetoothBackend.cpp \
	uarm/UsbBusHost.cpp			\
	uarm/UsbHostBridge.cpp			\
	uarm/NetworkSimulation.cpp			\
	uarm/system_state.cpp

SOURCE_C_NATIVE = $(SOURCE_C)

SOURCE_CXX_NATIVE =						\
	$(SOURCE_CXX)						\
	uarm/nokia_geos_board.cpp uarm/soc_Sibo.cpp uarm/sibo_machine.cpp uarm/sibo_asic9.cpp uarm/sibo_ssd.cpp uarm/sibo_3fax.cpp uarm/sibo_asic5.cpp uarm/sibo_condor.cpp \
	native/Silkscreen.cpp				\
	native/DeviceControls.cpp			\
	native/SdlRenderer.cpp				\
	native/SdlEventHandler.cpp			\
	native/JornadaSoc.cpp				\
	native/Be300Soc.cpp \
	native/HelenDecoders.cpp			\
	native/SdlAudioDriver.cpp			\
	native/ZodiacRtMidi.cpp				\
	native/MagicCapLinkSession.cpp \
	native/Commands.cpp					\
	native/RapiListener.cpp \
	native/RapiProtocol.cpp \
	native/InputReplay.cpp				\
	native/WindowId.cpp				\
	native/ZaurusPcLink.cpp			\
	native/main.cpp

# The infrared phone's and Wi-Fi's slirp side (common/net), ahead of libcommon.a.
SOURCE_CXX_MIPS = ../mips/vr41xx_units.cpp ../mips/MipsCpu.cpp ../mips/mips_cost.cpp ../mips/mips_cp0.cpp ../mips/mips_disasm.cpp
MIPS_OBJECTS = $(SOURCE_CXX_MIPS:../mips/%.cpp=$(BUILDDIR_NATIVE)/mips/%.o)
SOURCE_CXX_SH3 = ../sh3/sh3_cpu.cpp ../sh3/sh3_mmu.cpp ../sh3/sh3_debug.cpp ../sh3/sh3_disasm.cpp
SH3_OBJECTS = $(SOURCE_CXX_SH3:../sh3/%.cpp=$(BUILDDIR_NATIVE)/sh3/%.o)
SOURCE_CXX_V30 = ../v30/v30_blocks.cpp ../v30/v30_cpu.cpp ../v30/v30_execute.cpp ../v30/v30_extended.cpp
V30_OBJECTS = $(SOURCE_CXX_V30:../v30/%.cpp=$(BUILDDIR_NATIVE)/v30/%.o)
SOURCE_CXX_X86 = ../x86/x86_cpu.cpp ../x86/x86_disasm.cpp
X86_OBJECTS = $(SOURCE_CXX_X86:../x86/%.cpp=$(BUILDDIR_NATIVE)/x86/%.o)
M68K32_SOURCES = $(wildcard ../m68k32/mc68349_*.cpp ../m68k32/magiccap_*.cpp) ../m68k32/m68k32_cpu.cpp
M68K32_OBJECTS = $(M68K32_SOURCES:../m68k32/%.cpp=$(BUILDDIR_NATIVE)/m68k32/%.o)
OPENCORE_AMR_OBJECTS = $(OPENCORE_AMR_CXX:$(OPENCORE_AMR_NB)/%.cpp=$(BUILDDIR_NATIVE)/opencore-amr/%.o)
OBJECTS_EXTRA_NATIVE = $(X86_OBJECTS) $(M68K32_OBJECTS) $(BUILDDIR_NATIVE)/native/soc_OMAP1710.o $(BUILDDIR_NATIVE)/native/soc_OMAP2420.o $(BUILDDIR_NATIVE)/native/omap2420_display.o $(SH3_OBJECTS) $(MIPS_OBJECTS) $(V30_OBJECTS) $(OPENCORE_AMR_OBJECTS) $(COMMON_LIB_DIR)libcommon-net.a $(COMMON_LIB_DIR)libcommon.a

# Fast engine: FROND_DYNARMIC_SRC is a patched Dynarmic source tree and FROND_DYNARMIC_LIBS its
# built static libraries, in link order. Without them the core builds with the interpreter only.
ifneq ($(FROND_DYNARMIC_SRC),)
SOURCE_CXX_NATIVE += uarm/jit_dynarmic.cpp
OBJECTS_EXTRA_NATIVE += $(FROND_DYNARMIC_LIBS)
endif

BINARY_NATIVE = cp-uarm$(EXE_SUFFIX)

OBJECTS_EXTRA_NATIVE += $(BUILDDIR_NATIVE)/native/soc_OMAP3430.o

ifeq ($(filter macos windows,$(HOST_OS)),)
MAEMO_GPU := $(shell pkg-config --exists egl glesv2 && echo yes)
ifeq ($(MAEMO_GPU),yes)
OBJECTS_EXTRA_NATIVE += $(BUILDDIR_NATIVE)/native/maemo-gpu-host.o
endif
endif

include ../Makefile.common

$(VOAAC_C:%.c=$(BUILDDIR_NATIVE)/%.o): CFLAGS_NATIVE_EXTRA += -fwrapv -fvisibility=hidden \
	-Ivo-aacenc/aacenc/basic_op -Ivo-aacenc/aacenc/inc -Ivo-aacenc/common/include

$(BUILDDIR_NATIVE)/uarm/amr_encoder.o: INCLUDE += $(OPENCORE_AMR_INCLUDE)
$(BUILDDIR_NATIVE)/opencore-amr/%.o: $(OPENCORE_AMR_NB)/%.cpp
	mkdir -p $(dir $@) $(dir $(DEPDIR_NATIVE)/opencore-amr/$*.d)
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/opencore-amr/$*.o' -MMD -MP -MF $(DEPDIR_NATIVE)/opencore-amr/$*.d \
		$(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(OPENCORE_AMR_FLAGS) $(OPENCORE_AMR_INCLUDE) -c -o $@ $<

$(BUILDDIR_NATIVE)/sh3/%.o: ../sh3/%.cpp
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/sh3
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/sh3/$*.o' -MMD -MP -MF $(DEPDIR_NATIVE)/sh3/$*.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

$(BUILDDIR_NATIVE)/mips/%.o: ../mips/%.cpp
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/mips
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/mips/$*.o' -MMD -MP -MF $(DEPDIR_NATIVE)/mips/$*.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

$(BUILDDIR_NATIVE)/v30/%.o: ../v30/%.cpp
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/v30
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/v30/$*.o' -MMD -MP -MF $(DEPDIR_NATIVE)/v30/$*.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

$(BUILDDIR_NATIVE)/x86/%.o: ../x86/%.cpp
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/x86
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/x86/$*.o' -MMD -MP -MF $(DEPDIR_NATIVE)/x86/$*.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

include maemo-codecs.mk

$(BUILDDIR_NATIVE)/native/maemo-codecs.config: check-maemo-codec-config $(MAEMO_CODEC_DEP)
	$(maemo-codec-config)

$(BUILDDIR_NATIVE)/native/soc_OMAP1710.o: uarm/soc_OMAP1710.cpp $(BUILDDIR_NATIVE)/native/maemo-codecs.config
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/native
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/native/soc_OMAP1710.o' -MMD -MP -MF $(DEPDIR_NATIVE)/native/soc_OMAP1710.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(MAEMO_CODEC_FLAGS) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

$(BUILDDIR_NATIVE)/native/soc_OMAP2420.o: uarm/soc_OMAP2420.cpp $(BUILDDIR_NATIVE)/native/maemo-codecs.config
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/native
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/native/soc_OMAP2420.o' -MMD -MP -MF $(DEPDIR_NATIVE)/native/soc_OMAP2420.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(MAEMO_CODEC_FLAGS) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

$(BUILDDIR_NATIVE)/native/omap2420_display.o: uarm/omap2420_display.cpp $(BUILDDIR_NATIVE)/native/maemo-codecs.config
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/native
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/native/omap2420_display.o' -MMD -MP -MF $(DEPDIR_NATIVE)/native/omap2420_display.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(MAEMO_CODEC_FLAGS) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

$(BUILDDIR_NATIVE)/native/HelenDecoders.o: $(BUILDDIR_NATIVE)/native/maemo-codecs.config
$(BUILDDIR_NATIVE)/native/HelenDecoders.o: CXXFLAGS_NATIVE_EXTRA += $(MAEMO_CODEC_FLAGS)

LDFLAGS_NATIVE_EXTRA += $(MAEMO_CODEC_LIBS)

$(BUILDDIR_NATIVE)/native/soc_OMAP3430.o: uarm/soc_OMAP3430.cpp
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/native
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/native/soc_OMAP3430.o' -MMD -MP -MF $(DEPDIR_NATIVE)/native/soc_OMAP3430.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

$(BUILDDIR_NATIVE)/native/maemo-gpu-host.o: maemo-gpu/host.cpp
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/native
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/native/maemo-gpu-host.o' -MMD -MP -MF $(DEPDIR_NATIVE)/native/maemo-gpu-host.d \
		$(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<

ifeq ($(MAEMO_GPU),yes)
CXXFLAGS_NATIVE_EXTRA += -DFROND_MAEMO_GPU $(shell pkg-config --cflags egl glesv2)
LDFLAGS_NATIVE_EXTRA += $(shell pkg-config --libs egl glesv2)
endif

bin: $(BINARY_NATIVE)

# The Zodiac developer build, for tests and bring-up: the same core, with main.cpp also taking a
# bring-up state file from FROND_ZODIAC_STATE. Its object follows main.o for the header dependencies.
BINARY_ZODIAC_DEVELOPER = cp-uarm-zodiac-developer$(EXE_SUFFIX)
MAIN_ZODIAC_DEVELOPER = $(BUILDDIR_NATIVE)/native/main-zodiac-developer.o
$(BUILDDIR_NATIVE)/native/main.o $(MAIN_ZODIAC_DEVELOPER) $(BUILDDIR_NATIVE)/native/Commands.o $(BUILDDIR_NATIVE)/native/MagicCapLinkSession.o: INCLUDE += -I../m68k32
$(MAIN_ZODIAC_DEVELOPER): native/main.cpp $(BUILDDIR_NATIVE)/native/main.o
	$(CXX_NATIVE) $(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) -DFROND_ZODIAC_DEVELOPER $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<
$(BINARY_ZODIAC_DEVELOPER): $(filter-out $(BUILDDIR_NATIVE)/native/main.o,$(OBJECTS_NATIVE)) $(MAIN_ZODIAC_DEVELOPER)
	$(LD_NATIVE) -o $@ $^ $(LDFLAGS_NATIVE) $(LDFLAGS_NATIVE_EXTRA)
zodiac-developer: $(BINARY_ZODIAC_DEVELOPER)

.PHONY: bin clean zodiac-developer

# The Zodiac's MIDI out (native/ZodiacRtMidi.cpp, RtMidi): ALSA on Linux, CoreMIDI on macOS, WinMM on Windows.
ifeq ($(HOST_OS),macos)
LDFLAGS_NATIVE_EXTRA += -framework CoreMIDI -framework CoreAudio -framework CoreFoundation -liconv
else ifeq ($(HOST_OS),windows)
LDFLAGS_NATIVE_EXTRA += -lwinmm
else
LDFLAGS_NATIVE_EXTRA += $(shell pkg-config --libs alsa)
endif

# Native virtual wireless router
CXXFLAGS_NATIVE_EXTRA += $(shell pkg-config --cflags slirp)
LDFLAGS_NATIVE_EXTRA += $(shell pkg-config --libs slirp) -lz


ifneq ($(FROND_DYNARMIC_SRC),)
CXXFLAGS_NATIVE_EXTRA += -DFROND_DYNARMIC
$(BUILDDIR_NATIVE)/uarm/CPU_jit.o $(BUILDDIR_NATIVE)/uarm/CPU_cost.o $(BUILDDIR_NATIVE)/native/Be300Soc.o: INCLUDE += -I$(FROND_DYNARMIC_SRC)/src
$(BUILDDIR_NATIVE)/uarm/jit_dynarmic.o: STD_CXX = -std=c++20
# Only Dynarmic's headers: the core's include folders hide system ones (uarm/syscall.h).
$(BUILDDIR_NATIVE)/uarm/jit_dynarmic.o: INCLUDE = -I$(FROND_DYNARMIC_SRC)/src \
	-I$(FROND_DYNARMIC_SRC)/externals/mcl/include -I$(FROND_DYNARMIC_SRC)/externals/fmt/include $(BOOST_INCLUDE)
endif

# The CPU's objects. The interpreter copies and the JIT glue build with -g1 (line tables, no locals): full
# debug info took a quarter of their build time. make DEBUG_CPU=1 gives them the full -g.
CPU_OBJECTS := $(addprefix $(BUILDDIR_NATIVE)/uarm/,CPU.o CPU_cost.o CPU_jit.o CPU_spin.o CPU_blit.o CPU_exec_mmu.o CPU_exec_arm920t.o \
	CPU_exec_arm710t.o CPU_exec_arm925t.o CPU_exec_arm926.o CPU_exec_arm1136.o)
ifneq ($(DEBUG_CPU),1)
$(filter %/CPU_jit.o %/CPU_exec_mmu.o %/CPU_exec_arm920t.o %/CPU_exec_arm710t.o %/CPU_exec_arm925t.o \
	%/CPU_exec_arm926.o %/CPU_exec_arm1136.o,$(CPU_OBJECTS)): CXXFLAGS_NATIVE := $(patsubst -g,-g1,$(CXXFLAGS_NATIVE))
endif

# These objects change with FROND_DYNARMIC, so switching it rebuilds them.
JIT_STAMP := $(BUILDDIR_NATIVE)/.jit-$(if $(FROND_DYNARMIC_SRC),on,off)
$(CPU_OBJECTS) $(BUILDDIR_NATIVE)/uarm/icache.o $(BUILDDIR_NATIVE)/uarm/guest_memory.o \
	$(BUILDDIR_NATIVE)/native/Be300Soc.o: $(JIT_STAMP)
$(JIT_STAMP):
	mkdir -p $(BUILDDIR_NATIVE) && rm -f $(BUILDDIR_NATIVE)/.jit-* && touch $@

$(BUILDDIR_NATIVE)/m68k32/%.o: ../m68k32/%.cpp
	mkdir -p $(dir $@) $(DEPDIR_NATIVE)/m68k32
	$(CXX_NATIVE) -MT '$$(BUILDDIR_NATIVE)/m68k32/$*.o' -MMD -MP -MF $(DEPDIR_NATIVE)/m68k32/$*.d $(STD_CXX) $(CXXFLAGS_COMMON) $(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(INCLUDE) $(INCLUDE_EXTRA) -c -o $@ $<
