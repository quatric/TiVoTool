# TiVoTool. macOS builds Universal 2 (Intel + Apple silicon) for 10.9 and later, like DazzleRecorder.
CC        ?= cc
UNAME_S   := $(shell uname -s)
VERSION   ?= 0.0.0-dev
BUILD     ?= build
CFLAGS    += -O2 -Wall -Wextra -std=gnu11 -Isrc -DTT_VERSION=\"$(VERSION)\" -DAPP_VERSION=\"$(VERSION)\"
LDLIBS    += -lz

ifeq ($(UNAME_S),Darwin)
  ARCHS      ?= x86_64 arm64
  MACOSX_MIN ?= 10.9
  ARCHFLAGS   = $(foreach a,$(ARCHS),-arch $(a)) -mmacosx-version-min=$(MACOSX_MIN)
  CFLAGS     += $(ARCHFLAGS)
  LDFLAGS    += $(ARCHFLAGS)
endif
ifeq ($(UNAME_S),Linux)
  # strcasestr: without its declaration the pointer is truncated and the HTTP servers crash
  CFLAGS     += -D_GNU_SOURCE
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

CORE = tt_io tt_disk tt_mfs tt_ext tt_bak tt_image tt_copy tt_serve tt_extra tt_mobipeg tt_fuse tt_decrypt tt_sfx tt_tivonet tt_live tt_qunlock tt_apmfix tt_resize
ifeq ($(UNAME_S),Darwin)
  CORE   += tt_http_mac
  CFLAGS += -DTT_NATIVE_HTTP
  LDLIBS += -framework Foundation -framework Security
$(BUILD)/tt_http_mac.o: src/tt_http_mac.m src/tt.h | $(BUILD)
	$(CC) $(CFLAGS) -fobjc-arc -c $< -o $@
endif
COREOBJ = $(CORE:%=$(BUILD)/%.o)

all: $(BUILD)/tivotool

ifeq ($(UNAME_S),Darwin)
APP = $(BUILD)/TiVoTool.app
all: app
$(BUILD)/gui_mac.o: src/gui_mac.m src/tt.h src/updater.h | $(BUILD)
	$(CC) $(CFLAGS) -fobjc-arc -c $< -o $@
$(BUILD)/gui_mac_tivo.o: src/gui_mac_tivo.m src/tt.h src/remote_layout.h src/remote_icons.h src/remote_icons_data.h | $(BUILD)
	$(CC) $(CFLAGS) -fobjc-arc -c $< -o $@
$(BUILD)/updater_mac.o: src/updater_mac.m src/updater.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/updater.o: src/updater.c src/updater.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/TiVoTool-gui: $(COREOBJ) $(BUILD)/gui_mac.o $(BUILD)/gui_mac_tivo.o $(BUILD)/updater.o $(BUILD)/updater_mac.o $(BUILD)/priv_mac.o
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -framework Cocoa -framework CoreFoundation -framework Security -o $@
app: $(APP)
$(APP): $(BUILD)/TiVoTool-gui $(BUILD)/tivotool resources/Info.plist resources/AppIcon.icns resources/tivo.bin resources/tivo-logo.png
	rm -rf $@ && mkdir -p $@/Contents/MacOS $@/Contents/Resources
	cp $(BUILD)/TiVoTool-gui $@/Contents/MacOS/TiVoTool
	cp $(BUILD)/tivotool $@/Contents/MacOS/tivotool-cli
	cp resources/AppIcon.icns resources/tivo.bin resources/tivo-logo.png $@/Contents/Resources/
	sed 's/@VERSION@/$(VERSION)/g' resources/Info.plist > $@/Contents/Info.plist
	codesign --force --deep --sign - $@
endif

$(BUILD)/%.o: src/%.c src/tt.h src/tt_os.h src/tt_apm.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/tivotool: $(COREOBJ) $(BUILD)/tt_cli.o
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/mkimage: tests/mkimage.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

$(BUILD)/mkfix: tests/mkfix.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $<

$(BUILD)/mktivo: tests/mktivo.c src/tt_decrypt.c src/tt_turing_boxes.h | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

test: $(BUILD)/tivotool $(BUILD)/mkimage $(BUILD)/mktivo $(BUILD)/mkfix
	sh tests/run.sh $(BUILD)

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)

.PHONY: all test clean

# Linux GUI (needs GTK 3 development files): make gtk
gtk: $(BUILD)/TiVoTool-gtk
$(BUILD)/TiVoTool-gtk: $(COREOBJ) src/gui_gtk.c src/remote_layout.h src/remote_icons.h src/remote_icons_data.h
	$(CC) $(CFLAGS) $(shell pkg-config --cflags gtk+-3.0) $(COREOBJ) src/gui_gtk.c $(LDLIBS) $(shell pkg-config --libs gtk+-3.0) -lpthread -o $@

# Windows cross build (needs mingw-w64 with zlib): make win VERSION=x.y.z
# 32-bit: make win WINCC=i686-w64-mingw32-gcc BUILD=build/x86
WINCC    ?= x86_64-w64-mingw32-gcc
WINFLAGS  = -O2 -Wall -Wextra -std=gnu11 -Isrc -DTT_VERSION=\"$(VERSION)\" -DAPP_VERSION=\"$(VERSION)\" -D_FILE_OFFSET_BITS=64
WINSRC    = $(patsubst %,src/%.c,$(filter-out tt_http_mac,$(CORE)))
WINLIBS   = -static -lz -lws2_32 -lwininet -lcomctl32 -lcomdlg32 -lshell32 -lole32 -luuid -lwinmm -lgdi32 -lmsimg32 -ladvapi32
win: | $(BUILD)
	$(WINCC) $(WINFLAGS) $(WINSRC) src/tt_cli.c $(WINLIBS) -o $(BUILD)/tivotool-cli.exe
	$(WINCC) $(WINFLAGS) $(WINSRC) src/gui_win32.c src/gui_win32_tivo.c src/updater.c src/updater_win.c -mwindows $(WINLIBS) -o $(BUILD)/TiVoTool.exe
.PHONY: win gtk
