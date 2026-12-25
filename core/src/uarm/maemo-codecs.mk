# The regular native build uses available system codecs. Setting FROND_MAEMO_CODECS=1
# requires the development libraries and builds the pinned iLBC encoder statically. Setting
# FROND_MAEMO_DECODERS=1 as well builds pinned static decoders too, the same as Android's.
MAEMO_REPO_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../../..)
MAEMO_CODEC_ROOT ?= $(MAEMO_REPO_ROOT)/build/out/maemo-codecs
MAEMO_CODEC_PACKAGES := 'libavcodec >= 59' 'libavutil >= 57'
ifneq ($(FROND_MAEMO_DECODERS),1)
MAEMO_CODEC_FLAGS = $(shell pkg-config --exists $(MAEMO_CODEC_PACKAGES) && \
	pkg-config --cflags $(MAEMO_CODEC_PACKAGES) && echo -DFROND_MAEMO_FFMPEG)
MAEMO_CODEC_FLAGS += $(shell pkg-config --exists faad2 && pkg-config --cflags faad2 && echo -DFROND_MAEMO_FAAD)
MAEMO_CODEC_LIBS = $(shell pkg-config --libs $(MAEMO_CODEC_PACKAGES) 2>/dev/null) \
	$(shell pkg-config --libs faad2 2>/dev/null)
endif

ifeq ($(FROND_MAEMO_CODECS),1)
MAEMO_CODEC_SCRIPT := $(MAEMO_REPO_ROOT)/android/build-maemo-codecs.py
# Each choice of decoders has its own folder, so switching doesn't mix their headers.
MAEMO_ILBC_INSTALL := $(MAEMO_CODEC_ROOT)/native$(if $(filter 1,$(FROND_MAEMO_DECODERS)),-decoders)/install
MAEMO_CODEC_DEP := $(MAEMO_ILBC_INSTALL)/lib/libilbc.a
MAEMO_CODEC_FLAGS += -I$(MAEMO_ILBC_INSTALL)/include -DFROND_MAEMO_ILBC
ifeq ($(FROND_MAEMO_DECODERS),1)
MAEMO_CODEC_FLAGS += -DFROND_MAEMO_FFMPEG -DFROND_MAEMO_FAAD
MAEMO_CODEC_LIBS += $(addprefix $(MAEMO_ILBC_INSTALL)/lib/,libavcodec.a libavutil.a libfaad.a)
endif
MAEMO_CODEC_LIBS += $(MAEMO_CODEC_DEP) -lm

.PHONY: check-maemo-codec-deps
check-maemo-codec-deps:
	@[ "$(FROND_MAEMO_DECODERS)" = 1 ] || pkg-config --exists $(MAEMO_CODEC_PACKAGES) faad2 || { \
		echo 'Maemo audio needs libavcodec-dev, libavutil-dev and libfaad-dev' >&2; exit 1; }

$(MAEMO_CODEC_DEP): $(MAEMO_CODEC_SCRIPT) | check-maemo-codec-deps
	python3 $(MAEMO_CODEC_SCRIPT) --native --root $(MAEMO_CODEC_ROOT) $(if $(filter 1,$(FROND_MAEMO_DECODERS)),--decoders) \
		$(if $(MAEMO_CODEC_CC),--native-cc $(MAEMO_CODEC_CC) --native-cxx $(MAEMO_CODEC_CXX)) \
		--source-cache $(MAEMO_REPO_ROOT)/android/build/maemo-codecs/sources
else
MAEMO_CODEC_FLAGS += $(shell pkg-config --exists libilbc && pkg-config --cflags libilbc && echo -DFROND_MAEMO_ILBC)
MAEMO_CODEC_LIBS += $(shell pkg-config --libs libilbc 2>/dev/null)
endif

.PHONY: check-maemo-codec-config
check-maemo-codec-config:

# Update the compile and link inputs when the installed codec packages or the pinned build change.
define maemo-codec-config
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(MAEMO_CODEC_FLAGS)' '$(MAEMO_CODEC_LIBS)' > $@.new
	@$(if $(MAEMO_CODEC_DEP),cat $(MAEMO_ILBC_INSTALL)/../.built >> $@.new)
	@cmp -s $@.new $@ || mv -f $@.new $@
	@rm -f $@.new
endef
