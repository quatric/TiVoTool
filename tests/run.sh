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

# truncated backup: smaller file, same contents
$TT backup $T/plain.img $T/trunc.img --truncate >/dev/null 2>&1 || fail "truncated backup"
[ "$(wc -c < $T/trunc.img)" -lt "$(wc -c < $T/plain.img)" ] || fail "truncated image is not smaller"
[ "$($TT cat $T/trunc.img /MFS/hello.txt)" = "hello from tivotool" ] || fail "truncated read"
$TT cat $T/trunc.img /MFS/Recording/stream4 | cmp - $T/expect.bin || fail "truncated stream"
ok "truncated backup"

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
# ---- creating a small new file
cp $T/plain.img $T/new.img
printf 'brand new' > $T/newfile.txt
$TT put $T/new.img /MFS/created.txt $T/newfile.txt --new --yes >/dev/null 2>&1 || fail "create small file"
[ "$($TT cat $T/new.img /MFS/created.txt)" = "brand new" ] || fail "created file content"
$TT ls $T/new.img /MFS | grep -q created.txt || fail "created file listed"
[ "$($TT cat $T/new.img /MFS/hello.txt)" = "hello from tivotool" ] || fail "old file damaged by create"
$TT put $T/new.img /MFS/Recording/inside.txt $T/newfile.txt --new --yes >/dev/null 2>&1 || fail "create in a subfolder"
$TT put $T/new.img /MFS/created.txt $T/newfile.txt --new --yes >/dev/null 2>&1 && fail "create over an existing file accepted"
head -c 500 /dev/zero > $T/toobig.bin; $TT put $T/new.img /MFS/big.bin $T/toobig.bin --new --yes >/dev/null 2>&1 && fail "oversized create accepted"
[ "$($TT verify $T/new.img)" = "$($TT verify $T/plain.img)" ] || fail "volume checksums changed by create"
ok "create a small MFS file"
# ---- editing: replace an MFS file inside an image, a vhd and a backup (with the PROM warning)
cp $T/plain.img $T/edit.img
echo "changed by tivotool" > $T/new.txt
$TT put $T/edit.img /MFS/hello.txt $T/new.txt </dev/null >/dev/null 2>&1 && fail "edit went ahead without confirming"
$TT put $T/edit.img /MFS/hello.txt $T/new.txt --yes >/dev/null 2>&1 || fail "edit img"
[ "$($TT cat $T/edit.img /MFS/hello.txt)" = "changed by tivotool" ] || fail "edit img content"
$TT put $T/edit.img /MFS/hello.txt $T/new.txt --yes >/dev/null 2>&1 || fail "second edit (inode checksum written wrongly?)"
[ "$($TT verify $T/edit.img)" = "$($TT verify $T/plain.img)" ] || fail "volume checksums changed by the edit"
head -c 600 /dev/zero > $T/big.bin; $TT put $T/edit.img /MFS/hello.txt $T/big.bin --yes >/dev/null 2>&1 && fail "oversized edit accepted"
$TT put $T/edit.img /MFS/nope.txt $T/new.txt --yes >/dev/null 2>&1 && fail "edit of a missing file accepted"
echo y | $TT put $T/edit.img /MFS/hello.txt $T/new.txt 2>&1 | grep -q "Later Series 2 and up need a modification to the PROM chip in order to load some of the modified assets. Are you sure you want to do this?" || fail "PROM warning text"
$TT put $T/out.tbk /MFS/hello.txt $T/new.txt --yes >/dev/null 2>&1 || fail "edit tbk"
[ "$($TT cat $T/out-edited.img /MFS/hello.txt)" = "changed by tivotool" ] || fail "working image content"
[ "$($TT cat $T/out.tbk /MFS/hello.txt)" = "hello from tivotool" ] || fail "original tbk was changed"
$TT put $T/out.tbk /MFS/hello.txt $T/new.txt --yes >/dev/null 2>&1 && fail "restored over earlier edits"
echo "again" > $T/again.txt
$TT put $T/out-edited.img /MFS/hello.txt $T/again.txt --yes >/dev/null 2>&1 || fail "second edit of the working image"
[ "$($TT cat $T/out-edited.img /MFS/hello.txt)" = "again" ] || fail "second edit content"
$TT put $T/out.tbk /MFS/hello.txt $T/new.txt --yes --out $T/packed.tbk >/dev/null 2>&1 || fail "edit into a new backup"
[ "$($TT cat $T/packed.tbk /MFS/hello.txt)" = "changed by tivotool" ] || fail "new backup content"
[ ! -e $T/packed.tbk.editing.img ] || fail "temporary image left behind"
head -c 600 $T/packed.tbk > $T/cut.tbk
$TT restore $T/cut.tbk $T/cut.img 2>&1 | grep -q "backup is incomplete" || fail "cut-off backup not explained"
[ ! -e $T/cut.img ] && [ ! -e $T/cut.img.partial ] || fail "a failed restore left a file behind"
[ ! -e $T/packed.tbk.partial ] || fail "partial backup left behind"
mkdir -p $T/busy.tbk/x # stands in for a file that cannot be replaced, such as one open in another program on Windows
$TT backup $T/plain.img $T/busy.tbk 2>&1 | grep -q "the finished one is" || fail "a failed replace is not explained"
[ "$($TT cat $T/busy.tbk.partial /MFS/hello.txt)" = "hello from tivotool" ] || fail "a finished backup was thrown away"
cp $T/out.tbk $T/keep.tbk
$TT put $T/out.tbk /MFS/hello.txt $T/new.txt --yes --out $T/out.tbk >/dev/null 2>&1 && fail "--out over the original accepted"
$TT put $T/out.tbk /MFS/nope.txt $T/new.txt --yes --out $T/out.tbk >/dev/null 2>&1 && fail "failed --out over the original accepted"
cmp -s $T/out.tbk $T/keep.tbk || fail "--out damaged the original"
ok "edit an MFS file in an image and a backup (warning shown, checksums stay valid, original backup untouched)"
$TT backup $T/swab.img $T/swab.tbk >/dev/null 2>&1 || fail "swab tbk"
$TT restore $T/swab.tbk $T/swab2.img >/dev/null 2>&1 || fail "swab restore"
$TT cat $T/swab2.img /MFS/Recording/stream4 | cmp - $T/expect.bin || fail "swab restore data"
ok "byte-swapped source survives tbk round trip"
"$B/mktivo" $T/x.TiVo $T/x.plain.mpg || fail "mktivo"
$TT decrypt $T/x.TiVo $T/x.mpg --mak 1234567890 >/dev/null 2>&1 || fail "decrypt"
cmp $T/x.mpg $T/x.plain.mpg || fail "decrypt output differs"
$TT decrypt $T/x.TiVo $T/bad.mpg --mak 0000000000 >/dev/null 2>&1 && fail "wrong MAK accepted"
ok "decrypt round trip (synthetic program stream) and wrong-MAK rejection"

# ---- network: remote control, Now Playing + pull + decrypt, MindRPC, HMO server (fake TiVo, needs python3 and curl)
if command -v python3 >/dev/null 2>&1 && command -v curl >/dev/null 2>&1; then
    N=$T/net; mkdir -p $N/share/sub
    export TT_TIVO_REMOTE_PORT=31998 TT_TIVO_SCHEME=http TT_FAKE_LOG=$N/rpc.log FAKE_TIVO=$T/x.TiVo
    python3 tests/fake/tivo_fake.py $N/fake.log 31998 18081 >/dev/null 2>&1 &
    FAKEPID=$!
    sleep 1
    $TT tivo remote 127.0.0.1 tivo guide ch:502 text:ab --delay 10 || fail "network remote"
    grep -q "SETCH 502" $N/fake.log && grep -q "KEYBOARD B" $N/fake.log || fail "network remote keys not received"
    ok "network remote (IRCODE, SETCH, KEYBOARD)"
    TT_OPENSSL=$PWD/tests/fake/openssl $TT tivo remote 127.0.0.1 --rpc --mak 1234567890 pause ch:12 a --delay 10 || fail "MindRPC"
    grep -q '"event":"num1"' $N/rpc.log && grep -q '"event":"ascii","value":97' $N/rpc.log || fail "MindRPC keys not framed"
    TT_OPENSSL=$PWD/tests/fake/openssl $TT tivo remote 127.0.0.1 --rpc --mak WRONGKEY pause >/dev/null 2>&1 && fail "wrong MAK accepted over MindRPC"
    ok "MindRPC keys over the MRPC/2 framing, wrong key refused"
    TT_OPENSSL=$PWD/tests/fake/openssl $TT tivo rpc 127.0.0.1 recordingSearch '"state":["scheduled"]' --mak 1234567890 | grep -q success || fail "MindRPC generic request"
    TT_OPENSSL=$PWD/tests/fake/openssl $TT tivo delete 127.0.0.1 abc-123 --mak 1234567890 >/dev/null 2>&1 || fail "MindRPC delete"
    grep -q '"type":"recordingUpdate"' $N/rpc.log && grep -q '"state":"deleted"' $N/rpc.log || fail "delete request not framed"
    ok "MindRPC generic request, todo/season pass/delete helpers framed"
    $TT tivo nowplaying 127.0.0.1:18081 --mak 1234567890 | grep -q "Dora & Friends - Ice Cream" || fail "now playing list"
    $TT tivo pull 127.0.0.1:18081 dora $N/dora.TiVo --mak 1234567890 --decrypt $N/dora.mpg >/dev/null 2>&1 || fail "pull + decrypt"
    cmp $N/dora.mpg $T/x.plain.mpg || fail "pulled recording decrypted differently"
    mkdir -p $N/all; $TT tivo pull 127.0.0.1:18081 all $N/all --mak 1234567890 >/dev/null 2>&1 || fail "pull all"
    [ "$(ls $N/all | wc -l)" -ge 1 ] && cmp "$(ls $N/all/*.TiVo | head -1)" $N/dora.TiVo || fail "pull all content"
    mkdir -p $N/ext; $TT tivo pull 127.0.0.1:18081 all $N/ext --mak 1234567890 --decrypt x >/dev/null 2>&1 || fail "extract all"
    cmp "$(ls $N/ext/*.mpg | head -1)" $T/x.plain.mpg || fail "extract all content"
    [ -z "$(ls $N/ext | grep -i 'TiVo')" ] || fail "extract left the encrypted file behind"
    ok "Now Playing list, recording download (single and all), extract all and decrypt chain"
    TT_TSN_URL=http://127.0.0.1:18081/ $TT tivo status 6500001234567890 | grep -q "6500001234567890: Product Lifetime Service & more" || fail "TiVo account status"
    grep -q "TSN 6500001234567890" $N/fake.log || fail "TSN not posted"
    $TT tivo status "65 00" >/dev/null 2>&1 && fail "bad TSN accepted"
    ok "TiVo account status lookup (TSN posted, answer parsed, bad TSN refused)"

    kill $FAKEPID 2>/dev/null
    head -c 300000 /dev/zero > $N/share/a.mpg; head -c 100 /dev/zero > $N/share/sub/b.ts
    head -c 5000 /dev/urandom > $N/share/song.mp3; head -c 3000 /dev/urandom > $N/share/pic.jpg; echo x > $N/share/notes.txt
    $TT tivo hmo $N/share --port 17289 --name T >/dev/null 2>&1 &
    HMOPID=$!
    sleep 1
    curl -s "http://127.0.0.1:17289/TiVoConnect?Command=QueryContainer&Container=/" | grep -q "<Title>a</Title>" || fail "HMO container"
    curl -s -o $N/got.mpg "http://127.0.0.1:17289/files/a.mpg" && cmp $N/got.mpg $N/share/a.mpg || fail "HMO file"
    [ "$(curl -s -o /dev/null -w '%{http_code}' 'http://127.0.0.1:17289/files/..%2Fx')" = 400 ] || fail "HMO path traversal not refused"
    M="http://127.0.0.1:17289/TiVoConnect?Command=QueryContainer&Container=/"
    curl -s "$M&Filter=audio%2F*" | grep -q "<ContentType>audio/mpeg</ContentType>" || fail "HMO music listing"
    curl -s "$M&Filter=audio%2F*" | grep -q "<Title>a</Title>" && fail "HMO music filter lists video"
    curl -s "$M&Filter=image%2F*" | grep -q "<ContentType>image/jpeg</ContentType>" || fail "HMO photo listing"
    curl -s "$M" | grep -q "notes" && fail "HMO lists non-media files"
    curl -s -D $N/h.txt -o $N/got.mp3 "http://127.0.0.1:17289/files/song.mp3" && cmp $N/got.mp3 $N/share/song.mp3 && grep -qi "content-type: audio/mpeg" $N/h.txt || fail "HMO music transfer"
    curl -s -o $N/got.jpg "http://127.0.0.1:17289/files/pic.jpg" && cmp $N/got.jpg $N/share/pic.jpg || fail "HMO photo transfer"
    [ "$(curl -s -o /dev/null -w '%{http_code}' 'http://127.0.0.1:17289/files/notes.txt')" = 404 ] || fail "HMO served a non-media file"
    ok "HMO music and photo listing (Filter), typed transfer"
    printf '1\n00:00:00,000 --> 00:10:00,000\n<i>Hello subtitle</i>\n\n' > $N/share/a.srt; printf '20000\ta.mpg\n' > $N/share/.tivotool-resume
    python3 tests/fake/hme_client.py 17289 | grep -q "hme ok" || fail "HME player session"
    sleep 0.5; grep -q "a.mpg" $N/share/.tivotool-resume && [ "$(cut -f1 $N/share/.tivotool-resume | head -1)" -ge 20000 ] || fail "HME resume position not saved"
    ok "HME player app: menu, stream commands, resume, subtitles, pause and skip keys"
    kill -INT $HMOPID 2>/dev/null; wait $HMOPID 2>/dev/null
    ok "HMO server: container XML, file transfer, traversal refused"
    unset TT_TIVO_REMOTE_PORT TT_TIVO_SCHEME TT_FAKE_LOG FAKE_TIVO
fi
# MFS Live writer: refuses a disk without the boot partitions instead of writing a backup WinMFS cannot use
$TT backup $T/plain.img $T/l.tbk -f live >/dev/null 2>&1 && fail "live backup of a disk without boot partitions was accepted"
ok "MFS Live backup refuses a disk without kernel/root/var partitions"
# restore with other swap and /var sizes: MFS moves and still checks out
$B/mkimage $T/layout.img --layout
rm -f $T/sized.img
$TT restore $T/layout.img $T/sized.img --swap 16 --var 12 >/dev/null 2>&1 || fail "resized restore"
$TT mfsck $T/sized.img >/dev/null 2>&1 || fail "resized volume check"
$TT cat $T/layout.img /MFS/Recording/stream4 > $T/layout.bin && [ -s $T/layout.bin ] || fail "layout stream"
$TT cat $T/sized.img /MFS/Recording/stream4 | cmp - $T/layout.bin || fail "resized stream"
$TT info $T/sized.img > $T/parts.txt || fail "resized partition list"
grep -q "Linux swap .* 32768 " $T/parts.txt || fail "swap size"
grep -q "/var .* 24576 " $T/parts.txt || fail "var size"
grep -q "old var contents" $T/sized.img && fail "/var was not blanked"
# 16 MiB of swap: 4096 pages, so 128 full bitmap words with page 0 cleared
[ "$(xxd -p -s $((64 * 512)) -l 4 $T/sized.img)" = fffffffe ] || fail "swap header"
$TT restore $T/layout.img $T/small.img --var 8 --swap 8 >/dev/null 2>&1 || fail "same sizes"
cmp $T/layout.img $T/small.img || fail "unchanged sizes must copy exactly"
$TT backup $T/layout.img $T/no.img --swap 16 >/dev/null 2>&1 && fail "backup accepted --swap"
# empty entries 8 and 9 become swap and /var
$B/mkimage $T/bare.img --bare
rm -f $T/made.img
$TT restore $T/bare.img $T/made.img --swap 8 --var 8 >/dev/null 2>&1 || fail "create swap and /var"
$TT info $T/made.img > $T/parts.txt || fail "created partition list"
grep -q "8 *Linux swap *Swap .* 16384 " $T/parts.txt || fail "created swap"
grep -q "9 */var *Ext2 .* 16384 " $T/parts.txt || fail "created var"
$TT mfsck $T/made.img >/dev/null 2>&1 || fail "volume check after creating"
$TT cat $T/made.img /MFS/Recording/stream4 | cmp - $T/layout.bin || fail "stream after creating"
# without sizes, a restore still makes the missing ones at 128 MiB; a backup of the same source does not
rm -f $T/def.img $T/def.tbk
$TT restore $T/bare.img $T/def.img >/dev/null 2>&1 || fail "default restore"
$TT info $T/def.img > $T/parts.txt || fail "default partition list"
grep -q "8 *Linux swap *Swap .* 262144 " $T/parts.txt || fail "default swap"
grep -q "9 */var *Ext2 .* 262144 " $T/parts.txt || fail "default var"
$TT mfsck $T/def.img >/dev/null 2>&1 || fail "volume check after defaults"
$TT backup $T/bare.img $T/def.tbk >/dev/null 2>&1 || fail "backup of bare image"
[ "$($TT info $T/def.tbk | grep -c "Linux swap")" = 0 ] || fail "backup made a swap partition"
rm -f $T/one.img
$TT restore $T/bare.img $T/one.img --swap 8 >/dev/null 2>&1 || fail "one size given"
$TT info $T/one.img > $T/parts.txt || fail "one size partition list"
grep -q "8 *Linux swap *Swap .* 16384 " $T/parts.txt || fail "given swap size"
grep -q "9 */var *Ext2 .* 262144 " $T/parts.txt || fail "other one at the default"
# the same after a trip through our own .tbk, which keeps the empty entries only in the map it writes back
rm -f $T/trip.img
$TT restore $T/def.tbk $T/trip.img >/dev/null 2>&1 || fail "restore of our backup"
$TT info $T/trip.img > $T/parts.txt || fail "round trip partition list"
grep -q "8 *Linux swap *Swap .* 262144 " $T/parts.txt || fail "swap after round trip"
grep -q "9 */var *Ext2 .* 262144 " $T/parts.txt || fail "var after round trip"
$TT cat $T/trip.img /MFS/Recording/stream4 | cmp - $T/layout.bin || fail "stream after round trip"
ok "restore with resized swap and /var"

# a v3 backup keeps only the inodes in use: restoring must sign the free slots again, in both sectors
$B/mkimage $T/v3src.img --v3
rm -f $T/v3rt.tbk $T/v3rt.img
$TT mfsck $T/v3src.img >$T/v3.log 2>&1 || { cat $T/v3.log; fail "v3 layout source"; }
$TT backup $T/v3src.img $T/v3rt.tbk -f tbk3 >/dev/null 2>&1 || fail "tbk3 backup"
$TT restore $T/v3rt.tbk $T/v3rt.img >/dev/null 2>&1 || fail "tbk3 restore"
$TT mfsck $T/v3rt.img >$T/v3.log 2>&1 || { cat $T/v3.log; fail "volume check after tbk3"; }
for f in /MFS/hello.txt /MFS/tiny.txt /MFS/Recording/stream4; do
    $TT cat $T/v3src.img $f > $T/v3a.bin && [ -s $T/v3a.bin ] || fail "v3 source $f"
    $TT cat $T/v3rt.img $f | cmp - $T/v3a.bin || fail "$f after tbk3"
done
ok "tbk3 round trip passes mfsck"

# optional: real backups. TT_REAL_LIVE=/path/to/a.tbk checks restore(original) == restore(live backup written by us)
if [ -n "$TT_REAL_LIVE" ]; then
    $TT restore "$TT_REAL_LIVE" $T/rl_a.img >/dev/null 2>&1 || fail "restore of real backup"
    $TT backup $T/rl_a.img $T/rl.tbk -f live >/dev/null 2>&1 || fail "live backup of real image"
    $TT restore $T/rl.tbk $T/rl_b.img >/dev/null 2>&1 || fail "restore of our live backup"
    cmp -s $T/rl_a.img $T/rl_b.img || fail "live backup round trip differs"
    ok "real backup: restore(original) == restore(our MFS Live backup)"
fi
# TBK3 (mfstools v3) backup: write one from the synthetic disk and read it back. The synthetic disk does not use mfstools' zone layout, so
# restoring it is only checked on a real image: TT_REAL_TBK3=/path/to/hd.img backs it up as TBK3, restores that and verifies the result
$TT backup $T/plain.img $T/v3.tbk -f tbk3 >/dev/null 2>&1 || fail "backup to tbk3"
[ "$($TT cat $T/v3.tbk /MFS/hello.txt)" = "hello from tivotool" ] || fail "tbk3 read back"
ok "TBK3 backup written and read back"
if [ -n "$TT_REAL_TBK3" ]; then
    $TT backup "$TT_REAL_TBK3" $T/rv3.tbk -f tbk3 >/dev/null 2>&1 || fail "real image to tbk3"
    $TT restore $T/rv3.tbk $T/rv3.img --yes >/dev/null 2>&1 || fail "restore of real tbk3"
    $TT verify $T/rv3.img --zones >/dev/null 2>&1 || fail "restored real tbk3 does not verify"
    ok "real image: TBK3 backup restores and verifies"
fi
# TiVo OS version: a disk without SwSystem records and root partitions says so; TT_REAL_OSVER="path/to/a.tbk expected-version" checks a real one
$TT osver $T/plain.img 2>&1 | grep -q "no TiVo software version found" || fail "osver on a disk without a TiVo OS"
ok "osver reports a disk without a TiVo OS"
if [ -n "$TT_REAL_OSVER" ]; then
    f="${TT_REAL_OSVER% *}"; v="${TT_REAL_OSVER##* }"
    $TT osver "$f" 2>&1 | grep -q "^$v  \[active\]  MFS /SwSystem" || fail "osver of real image did not give $v"
    ok "osver of a real image gives $v"
fi
# qunlock: the task file must match the DOS qunlock.exe; nothing is sent in a dry run, and only drives are accepted
out=$("$B/tivotool" qunlock /dev/null --dry-run) || fail "qunlock dry run"
echo "$out" | grep -q "command f0 count 81 lba b5 0e 9c device a0" || fail "qunlock task file: $out"
"$B/tivotool" qunlock $T/plain.img --yes >/dev/null 2>&1 && fail "qunlock accepted an image file"
ok "qunlock registers and drive-only guard"

# repairs: a dry run writes nothing, markclean keeps every checksum valid, divorce refuses a 32-bit volume
$B/mkimage $T/fix.img >/dev/null
cp $T/fix.img $T/fix.orig
"$B/tivotool" markclean $T/fix.img >/dev/null || fail "markclean dry run"
cmp -s $T/fix.img $T/fix.orig || fail "markclean dry run wrote"
"$B/tivotool" markclean $T/fix.img --apply --yes --save $T/vh.bin >/dev/null || fail "markclean apply"
"$B/tivotool" verify $T/fix.img | grep -q "checksums are correct" || fail "markclean broke a checksum"
"$B/tivotool" divorce $T/fix.img >/dev/null 2>&1 && fail "divorce accepted a 32-bit volume"
"$B/tivotool" bootfix $T/fix.img >/dev/null 2>&1 && fail "bootfix accepted a disk without a Series 5 boot block"
ok "markclean, divorce and bootfix guards"

# partition table repairs: dry runs write nothing; the result keeps a valid header naming the surviving partitions
fixcase() { # name kind command
    "$B/mkfix" make $T/$1.img $2 || fail "mkfix $2"
    cp $T/$1.img $T/$1.orig
    "$B/tivotool" $3 $T/$1.img >/dev/null || fail "$3 dry run"
    cmp -s $T/$1.img $T/$1.orig || fail "$3 dry run wrote"
    "$B/tivotool" $3 $T/$1.img --apply --yes --save $T/$1.map >/dev/null || fail "$3 apply"
    out=$("$B/mkfix" check $T/$1.img)
    echo "$out" | grep -q "^header ok" || fail "$3 header: $out"
}
fixcase a5 s5 mfsaddfix
echo "$out" | grep -q "^parts 14" && echo "$out" | grep -q "^p2 1024 300 " &&
    echo "$out" | grep -q "^devlist /dev/sda10 /dev/sda11 /dev/sda2$" || fail "mfsaddfix result: $out"
fixcase a4 s4 apmfix
echo "$out" | grep -q "^parts 15" && echo "$out" | grep -q "^p15 1024 300 " &&
    echo "$out" | grep -q "^devlist /dev/sda10 /dev/sda11 /dev/sda15$" || fail "apmfix result: $out"
fixcase a8 8tb 8tbprep
echo "$out" | grep -q "^parts 14" && echo "$out" | grep -q "^p13 1024 100 " &&
    echo "$out" | grep -q "^devlist /dev/sda10 /dev/sda11 /dev/sda12 /dev/sda13$" || fail "8tbprep result: $out"
"$B/mkfix" make $T/full.img full && cp $T/full.img $T/full.orig
"$B/tivotool" mfsaddfix $T/full.img --apply --yes --save $T/full.map >/dev/null 2>&1 && fail "mfsaddfix dropped partitions unasked"
cmp -s $T/full.img $T/full.orig || fail "refused mfsaddfix wrote"
"$B/tivotool" apmfix $T/full.img >/dev/null 2>&1 && fail "apmfix accepted a Series 5 drive"
ok "mfsaddfix, apmfix and 8tbprep"

# mfsck: a consistent disk passes; damage to an inode, a zone map or the volume state is reported and nothing is written
$B/mkimage $T/ck.img --consistent >/dev/null
cp $T/ck.img $T/ck.orig
out=$("$B/tivotool" mfsck $T/ck.img) || fail "mfsck on a consistent disk: $out"
cmp -s $T/ck.img $T/ck.orig || fail "mfsck wrote"
printf 'XXXX' | dd of=$T/ck.img bs=1 seek=$(((64 + 64 + 50 * 2) * 512 + 60)) conv=notrunc 2>/dev/null
out=$("$B/tivotool" mfsck $T/ck.img) && fail "mfsck missed a damaged extent"
echo "$out" | grep -q "checksum mismatch" && echo "$out" | grep -q "belong to no inode" || fail "mfsck report: $out"
"$B/tivotool" mfsstate $T/ck.orig --state fschk --apply --yes --save $T/st.bin >/dev/null || fail "mfsstate"
"$B/tivotool" verify $T/ck.orig | grep -q "checksums are correct" || fail "mfsstate broke a checksum"
"$B/tivotool" mfsstate $T/ck.orig --state bogus >/dev/null 2>&1 && fail "mfsstate accepted a bogus state"
ok "mfsck and mfsstate"

# import and mfspurge: dry runs write nothing; purge zeroes only unused space; a damaged volume is refused
$B/mkimage $T/im.img --consistent >/dev/null && cp $T/im.img $T/im.orig
head -c 3000 /dev/zero | tr '\0' 'Z' >$T/new.ty
"$B/tivotool" import $T/im.img 4 $T/new.ty >/dev/null || fail "import dry run"
cmp -s $T/im.img $T/im.orig || fail "import dry run wrote"
"$B/tivotool" import $T/im.img 4 $T/new.ty --apply --yes >/dev/null || fail "import"
"$B/tivotool" cat $T/im.img /MFS/Recording/stream4 2>/dev/null | head -c 3000 | cmp -s - $T/new.ty || fail "import read back"
printf 'LEFTOVER' | dd of=$T/im.img bs=1 seek=$(((64 + 8192 + 1000) * 512)) conv=notrunc 2>/dev/null
"$B/tivotool" mfspurge $T/im.img >/dev/null || fail "mfspurge dry run"
grep -q LEFTOVER $T/im.img || fail "mfspurge dry run wrote"
"$B/tivotool" mfspurge $T/im.img --apply --yes >/dev/null || fail "mfspurge"
grep -q LEFTOVER $T/im.img && fail "mfspurge left old data"
"$B/tivotool" mfsck $T/im.img >/dev/null || fail "mfspurge damaged the volume"
"$B/tivotool" cat $T/im.img /MFS/Recording/stream4 2>/dev/null | head -c 3000 | cmp -s - $T/new.ty || fail "mfspurge zeroed a used block"
printf 'XXXX' | dd of=$T/im.img bs=1 seek=$(((64 + 64 + 50 * 2) * 512 + 60)) conv=notrunc 2>/dev/null
"$B/tivotool" mfspurge $T/im.img --apply --yes >/dev/null 2>&1 && fail "mfspurge ran on a damaged volume"
ok "import and mfspurge"

echo "all tests passed"
