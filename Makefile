# TiVoTool. macOS builds Universal 2 (Intel + Apple silicon) for 10.9 and later, like DazzleRecorder.
CC        ?= cc
UNAME_S   := $(shell uname -s)
VERSION   ?= 0.0.0-dev
BUILD     ?= build
CFLAGS    += -O2 -Wall -Wextra -std=gnu11 -Isrc -DTT_VERSION=\"$(VERSION)\"
LDLIBS    += -lz

ifeq ($(UNAME_S),Darwin)
  ARCHS      ?= x86_64 arm64
  MACOSX_MIN ?= 10.9
  ARCHFLAGS   = $(foreach a,$(ARCHS),-arch $(a)) -mmacosx-version-min=$(MACOSX_MIN)
  CFLAGS     += $(ARCHFLAGS)
  LDFLAGS    += $(ARCHFLAGS)
endif
ifeq ($(FUSE),1)
  ifeq ($(UNAME_S),Darwin)
    CFLAGS  += -DHAVE_FUSE -I/usr/local/include/fuse -D_DARWIN_USE_64_BIT_INODE
    LDLIBS  += -L/usr/local/lib -lfuse
  else
    CFLAGS  += -DHAVE_FUSE $(shell pkg-config --cflags fuse)
    LDLIBS  += $(shell pkg-config --libs fuse)
  endif
endif

CORE = tt_io tt_disk tt_mfs tt_ext tt_bak tt_image tt_copy tt_serve tt_extra tt_mobipeg tt_fuse tt_decrypt tt_sfx
COREOBJ = $(CORE:%=$(BUILD)/%.o)

all: $(BUILD)/tivotool

$(BUILD)/%.o: src/%.c src/tt.h src/tt_os.h src/tt_apm.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/tivotool: $(COREOBJ) $(BUILD)/tt_cli.o
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/mkimage: tests/mkimage.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

test: $(BUILD)/tivotool $(BUILD)/mkimage
	sh tests/run.sh $(BUILD)

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
