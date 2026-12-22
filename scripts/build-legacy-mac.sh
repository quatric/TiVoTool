#!/bin/sh
# Builds "TiVoTool Legacy.app" and the tivotool command line tool for old Macs: one Mach-O with a
# PowerPC slice (Mac OS X 10.3 and later) and an i386 slice (10.4 and later). The regular app needs 10.9.
#
# It runs in the powerpc-apple-darwin8 cross toolchain
#   ghcr.io/variantxyz/gcc-powerpc-apple-darwin8:build-gcc-14.2-MacOSXSDK10.4u
# (GCC 14 for PowerPC, cctools' ld64 for both CPUs, the 10.4u SDK), with clang for the i386 slice added:
#   VERSION=1.2.3 scripts/build-legacy-mac.sh      everything into build/legacy/out
set -e
cd "$(dirname "$0")/.."
TOP=$PWD
B=$TOP/build/legacy
OUT=$B/out
T=powerpc-apple-darwin8
SDKS=${LEGACY_SDKS:-$B/sdk}
SDK=$SDKS/MacOSX10.4u.sdk
SDK103=$SDKS/MacOSX10.3.9.sdk
VERSION=${VERSION:-0.0.0-dev}
mkdir -p "$B" "$OUT" "$SDKS"

# ---- SDKs: the image's 10.4u SDK has its libraries cut down to PowerPC and a crt1.o rebuilt for
# today's linker; make a copy with the i386 slices back, and fetch the 10.3.9 SDK to check that the
# PowerPC build only uses what 10.3 has. ----
if [ ! -f "$SDK/.ready" ]; then
  rm -rf "$SDK"
  cp -a /usr/local/MacOSX10.4u.sdk "$SDK"
  (cd "$SDK/usr/lib" && for f in $(find . -name '*.universal'); do mv "$f" "${f%.universal}"; done)
  $T-lipo -thin i386 "$SDK/usr/lib/crt1.o" -output "$B/crt1-i386.o"
  $T-lipo -create "$B/crt1-i386.o" /usr/local/MacOSX10.4u.sdk/usr/lib/crt1.o -output "$SDK/usr/lib/crt1.o"
  touch "$SDK/.ready"
fi
if [ ! -d "$SDK103" ]; then
  curl -fsSL https://github.com/phracker/MacOSX-SDKs/releases/download/11.3/MacOSX10.3.9.sdk.tar.xz | tar -C "$SDKS" -xJ
fi

# GCC 14 cannot pair "#pragma options align=reset" with "#pragma pack(1)" in some 10.4u headers
mkdir -p "$B/ccinc"
printf '%s\n' '#include_next <assert.h>' '#if !defined(static_assert) && !defined(__cplusplus)' \
  '#define static_assert _Static_assert' '#endif' > "$B/ccinc/assert.h"

LD=$(command -v $T-ld)
cc_for() {
  case $1 in
  ppc)  echo "$T-gcc -isysroot $SDK -mmacosx-version-min=10.3 -static-libgcc -I$B/ccinc" ;;
  i386) echo "clang -target i386-apple-darwin8 -isysroot $SDK -mmacosx-version-min=10.4 -fuse-ld=$LD -Wno-unused-command-line-argument -I$B/ccinc" ;;
  esac
}
# runtime helpers the compiler calls: for PowerPC the few 10.3 lacks (scripts/legacy-ppc-runtime.c), for
# i386 (64-bit division and the like) Apple's GCC 4.0 libgcc from the SDK, as clang has none this old
libs_for() {
  case $1 in
  ppc)  echo "$B/ppc-runtime.o" ;;
  i386) echo "$SDK/usr/lib/gcc/i686-apple-darwin9/4.0.1/libgcc.a" ;;
  esac
}
$T-gcc -isysroot "$SDK" -mmacosx-version-min=10.3 -O2 -c scripts/legacy-ppc-runtime.c -o "$B/ppc-runtime.o"

# the system zlib of 10.3 and 10.4 lacks inflatePrime, so build zlib in (statically)
ZV=1.3.1
if [ ! -d "$B/zlib-$ZV" ]; then
  curl -fsSL -o "$B/zlib.tar.gz" https://github.com/madler/zlib/releases/download/v$ZV/zlib-$ZV.tar.gz
  echo "9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23  $B/zlib.tar.gz" | sha256sum -c -
  tar -C "$B" -xzf "$B/zlib.tar.gz"
fi
ZSRC="adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil"

CORE="tt_io tt_disk tt_mfs tt_ext tt_bak tt_image tt_copy tt_serve tt_extra tt_mobipeg tt_fuse tt_decrypt tt_sfx tt_tivonet tt_live"
FRAMEWORKS="-framework CoreFoundation -framework Security -framework CoreServices"

for arch in ppc i386; do
  CC=$(cc_for $arch)
  O=$B/$arch
  mkdir -p "$O/zlib"
  echo "== $arch: zlib"
  for f in $ZSRC; do $CC -O2 -w -DZ_HAVE_UNISTD_H -c "$B/zlib-$ZV/$f.c" -o "$O/zlib/$f.o"; done
  rm -f "$O/libz.a"
  $T-ar rcs "$O/libz.a" "$O"/zlib/*.o
  $T-ranlib "$O/libz.a"
  echo "== $arch: core"
  CFLAGS="-O2 -std=gnu11 -Wall -Wno-unknown-pragmas -include $TOP/scripts/legacy-compat.h -DLEGACY_MAC=1 \
-DTT_VERSION=\"$VERSION\" -DAPP_VERSION=\"$VERSION\" -Isrc -I$B/zlib-$ZV"
  objs=
  for f in $CORE; do
    $CC $CFLAGS -c src/$f.c -o "$O/$f.o"
    objs="$objs $O/$f.o"
  done
  echo "== $arch: command line tool"
  $CC $CFLAGS -c src/tt_cli.c -o "$O/tt_cli.o"
  $CC $objs "$O/tt_cli.o" "$O/libz.a" $(libs_for $arch) -o "$O/tivotool"
  echo "== $arch: app"
  $CC $CFLAGS -c src/updater.c -o "$O/updater.o"
  $CC $CFLAGS -c src/updater_mac.m -o "$O/updater_mac.o"
  $CC $CFLAGS -c src/priv_mac.c -o "$O/priv_mac.o"
  $CC $CFLAGS -c src/gui_mac_legacy.m -o "$O/gui_mac_legacy.o"
  $CC $objs "$O/gui_mac_legacy.o" "$O/priv_mac.o" "$O/updater.o" "$O/updater_mac.o" "$O/libz.a" $FRAMEWORKS -framework Cocoa \
      $(libs_for $arch) -o "$O/TiVoTool"
done

for p in TiVoTool tivotool; do
  $T-lipo -create "$B/ppc/$p" "$B/i386/$p" -output "$B/$p"
done

# ---- the PowerPC slice must only use what Mac OS X 10.3.9 has ----
check_103() {
  undef=$($T-nm -arch ppc -u "$1" | sed 's/^ *//' | sort -u)
  have=$B/have-103.txt
  if [ ! -f "$have" ]; then
    # every library and framework binary in the 10.3.9 SDK (stubs; nm skips what is not Mach-O)
    find "$SDK103/usr/lib" "$SDK103/System/Library/Frameworks" -type f \( -name '*.dylib' -o ! -name '*.*' \) |
      while read -r f; do $T-nm -arch ppc -gU "$f" 2>/dev/null; done | awk 'NF >= 3 {print $NF}' | sort -u > "$have"
  fi
  missing=$(echo "$undef" | comm -23 - "$have" | grep -v '^\.objc_class_name_' || true)
  # ObjC classes are looked up by name; check those too
  for c in $(echo "$undef" | sed -n 's/^\.objc_class_name_//p'); do
    grep -qx ".objc_class_name_$c" "$have" || missing="$missing .objc_class_name_$c"
  done
  # and every library it loads must be there
  for d in $($T-otool -arch ppc -L "$1" | sed -n 's/^[[:space:]]*\(\/[^ ]*\) (.*/\1/p'); do
    [ -e "$SDK103$d" ] || missing="$missing $d"
  done
  if [ -n "$(echo $missing)" ]; then
    echo "error: $1 (ppc) uses what Mac OS X 10.3.9 does not have:" $missing >&2
    exit 1
  fi
}
check_103 "$B/TiVoTool"
check_103 "$B/tivotool"
for p in TiVoTool tivotool; do
  if $T-otool -arch ppc -L "$B/$p" | grep -q libgcc_s; then echo "error: $p needs libgcc_s" >&2; exit 1; fi
done

# ---- the app ----
APP="$OUT/TiVoTool Legacy.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$B/TiVoTool" "$APP/Contents/MacOS/TiVoTool"
cp "$B/tivotool" "$APP/Contents/MacOS/tivotool-cli"
sed -e 's|<string>10.9</string>|<string>10.3</string>|' -e 's/@VERSION@/'"$VERSION"'/g' \
  -e 's|<key>NSHighResolutionCapable</key>|<key>LSMinimumSystemVersionByArchitecture</key><dict><key>i386</key><string>10.4.0</string><key>ppc</key><string>10.3.0</string></dict><key>NSHighResolutionCapable</key>|' \
  resources/Info.plist > "$APP/Contents/Info.plist"
printf 'APPL????' > "$APP/Contents/PkgInfo"
cp resources/AppIcon.icns resources/tivo.bin resources/tivo-logo.png "$APP/Contents/Resources/"
cp "$B/tivotool" "$OUT/tivotool"
echo "built $APP"
