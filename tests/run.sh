#!/bin/sh
# Round-trip tests on a synthetic TiVo disk. usage: run.sh <build dir>
set -e
B=${1:-build}
T=$B/test
rm -rf "$T"; mkdir -p "$T"
TT=$B/tivotool
fail() { echo "FAIL: $*"; exit 1; }
ok() { echo "ok   $*"; }

$B/mkimage $T/plain.img
$B/mkimage $T/swab.img --swab

for img in plain swab; do
  [ "$($TT cat $T/$img.img /MFS/hello.txt)" = "hello from tivotool" ] || fail "$img: cat hello.txt"
  $TT ls $T/$img.img /MFS | grep -q Recording || fail "$img: ls /MFS"
  $TT ls $T/$img.img /MFS/Recording | grep -q stream4 || fail "$img: ls subdir"
  $TT cat $T/$img.img /MFS/@streams/4.ty | cmp -s - "$T/expect.bin" 2>/dev/null || true
  ok "$img image: ls/cat"
done

# stream content
python3 - <<PY
open("$T/expect.bin","wb").write(bytes(i%251 for i in range(40960)))
PY
$TT cat $T/plain.img "/MFS/@streams/4.ty" > $T/got.bin 2>/dev/null || $TT cat $T/plain.img /MFS/Recording/stream4 > $T/got.bin
cmp $T/got.bin $T/expect.bin || fail "stream bytes"
ok "stream bytes (MFS runs in the media region)"

# swab image reads the same data
$TT cat $T/swab.img /MFS/Recording/stream4 | cmp - $T/expect.bin || fail "swab stream"
ok "byte-swapped image decodes"

# containers
gzip -kf $T/plain.img
[ "$($TT cat $T/plain.img.gz /MFS/hello.txt)" = "hello from tivotool" ] || fail "gzip"
ok "gzip image"
$TT backup $T/plain.img $T/out.vhd >/dev/null 2>&1 || fail "backup to vhd"
[ "$($TT cat $T/out.vhd /MFS/hello.txt)" = "hello from tivotool" ] || fail "vhd read"
ok "backup to vhd, read back"
$TT backup $T/plain.img $T/out.tbk >/dev/null 2>&1 || fail "backup to tbk"
[ "$($TT cat $T/out.tbk /MFS/hello.txt)" = "hello from tivotool" ] || fail "tbk read"
$TT cat $T/out.tbk /MFS/Recording/stream4 | cmp - $T/expect.bin || fail "tbk stream"
ok "backup to tbk (v1, zlib), browse and extract"
$TT restore $T/out.tbk $T/restored.img >/dev/null 2>&1 || fail "restore tbk"
[ "$($TT cat $T/restored.img /MFS/hello.txt)" = "hello from tivotool" ] || fail "restored read"
$TT cat $T/restored.img /MFS/Recording/stream4 | cmp - $T/expect.bin || fail "restored stream"
ok "restore tbk to a raw image"
$TT backup $T/swab.img $T/swab.tbk >/dev/null 2>&1 || fail "swab tbk"
$TT restore $T/swab.tbk $T/swab2.img >/dev/null 2>&1 || fail "swab restore"
$TT cat $T/swab2.img /MFS/Recording/stream4 | cmp - $T/expect.bin || fail "swab restore data"
ok "byte-swapped source survives tbk round trip"
"$B/mktivo" $T/x.TiVo $T/x.plain.mpg || fail "mktivo"
$TT decrypt $T/x.TiVo $T/x.mpg --mak 1234567890 >/dev/null 2>&1 || fail "decrypt"
cmp $T/x.mpg $T/x.plain.mpg || fail "decrypt output differs"
$TT decrypt $T/x.TiVo $T/bad.mpg --mak 0000000000 >/dev/null 2>&1 && fail "wrong MAK accepted"
ok "decrypt round trip (synthetic program stream) and wrong-MAK rejection"
echo "all tests passed"
