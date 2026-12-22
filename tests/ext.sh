#!/bin/sh
# Writing to Linux partitions, checked with e2fsck. usage: ext.sh <build dir>   (needs e2fsprogs)
set -e
B=${1:-build}
T=$B/exttest
TT=$B/tivotool
rm -rf "$T"; mkdir -p "$T/root/etc" "$T/root/empty"
fail() { echo "FAIL: $*"; exit 1; }

# an Apple partition map with one ext partition starting at sector 64
mkdisk() { # <disk> <fs image>
    python3 - "$1" "$2" <<'PY'
import struct, sys
fs = open(sys.argv[2], "rb").read()
d = bytearray(64 * 512)
d[0:2] = b"ER"; struct.pack_into(">H", d, 2, 512); struct.pack_into(">I", d, 4, 64 + len(fs) // 512)
def entry(i, start, count, name, kind):
    o = i * 512
    d[o:o + 2] = b"PM"
    struct.pack_into(">III", d, o + 4, 2, start, count)
    d[o + 16:o + 16 + len(name)] = name; d[o + 48:o + 48 + len(kind)] = kind
entry(1, 1, 63, b"Apple", b"Apple_partition_map")
entry(2, 64, len(fs) // 512, b"Root", b"Ext2")
open(sys.argv[1], "wb").write(d + fs)
PY
}
check() { # the partition must be clean
    dd if="$T/disk.img" of="$T/check.fs" bs=512 skip=64 2>/dev/null
    e2fsck -fn "$T/check.fs" >"$T/fsck.log" 2>&1 || { cat "$T/fsck.log"; fail "$1: e2fsck"; }
}
same() { # <path on the partition> <expected local file>
    $TT cat "$T/disk.img" "/2-Root/$1" | cmp -s - "$2" || fail "content of $1"
}
rnd() { head -c "$2" /dev/urandom > "$T/$1"; }

rnd small 20; rnd mid 5000; rnd big 400000; rnd huge 1500000; : > "$T/nil"
cp "$T/mid" "$T/root/etc/rc"; cp "$T/big" "$T/root/etc/big"

for opts in "-t ext2 -b 1024" "-t ext2 -b 4096" "-t ext3 -b 1024" "-t ext2 -b 1024 -O ^filetype" "-t ext2 -b 1024 -r 0"; do
    rm -f "$T/fs.img"
    mke2fs -q -F $opts -d "$T/root" "$T/fs.img" 16M
    mkdisk "$T/disk.img" "$T/fs.img"
    check "$opts fresh"
    # shrink, grow through single and double indirect blocks, empty, grow again
    for f in small mid huge big nil huge small; do
        $TT put "$T/disk.img" /2-Root/etc/rc "$T/$f" --yes >/dev/null
        check "$opts replace $f"; same etc/rc "$T/$f"; same etc/big "$T/big"
    done
    for f in small big nil huge; do
        $TT put "$T/disk.img" "/2-Root/empty/new-$f" "$T/$f" --new --yes >/dev/null
        check "$opts add $f"; same "empty/new-$f" "$T/$f"
    done
    # enough names that the folder needs more blocks
    i=0
    while [ $i -lt 90 ]; do
        $TT put "$T/disk.img" "/2-Root/empty/a-fairly-long-file-name-number-$i" "$T/small" --new --yes >/dev/null
        i=$((i + 1))
    done
    check "$opts many names"; same empty/a-fairly-long-file-name-number-89 "$T/small"; same etc/big "$T/big"
    $TT put "$T/disk.img" /2-Root/etc/missing "$T/small" --yes >/dev/null 2>&1 && fail "replaced a missing file"
    $TT put "$T/disk.img" /2-Root/etc/rc "$T/small" --new --yes >/dev/null 2>&1 && fail "added over a file"
    check "$opts refusals"
    echo "ok   $opts"
done

# a folder with a hashed index, as e2fsck or a newer kernel would leave it
rm -rf "$T/root/idx"; mkdir -p "$T/root/idx"
i=0
while [ $i -lt 200 ]; do : > "$T/root/idx/existing-file-with-a-long-name-$i"; i=$((i + 1)); done
rm -f "$T/fs.img"; mke2fs -q -F -t ext2 -b 1024 -O dir_index -d "$T/root" "$T/fs.img" 16M
e2fsck -fyD "$T/fs.img" >/dev/null 2>&1 || test $? -le 1
mkdisk "$T/disk.img" "$T/fs.img"
i=0
while [ $i -lt 30 ]; do
    $TT put "$T/disk.img" "/2-Root/idx/added-$i" "$T/small" --new --yes >/dev/null
    i=$((i + 1))
done
check "indexed folder"; same idx/added-29 "$T/small"
$TT ls "$T/disk.img" /2-Root/idx | grep -q existing-file-with-a-long-name-199 || fail "indexed folder lost a name"
echo "ok   indexed folder"

# an unclean filesystem whose bitmap forgot a file's blocks: they must still not be handed out
rm -f "$T/fs.img"; mke2fs -q -F -t ext2 -b 1024 -d "$T/root" "$T/fs.img" 16M
first=$(debugfs -R "blocks /etc/big" "$T/fs.img" 2>/dev/null | awk '{print $1}')
debugfs -w -R "freeb $first 300" "$T/fs.img" >/dev/null 2>&1
mkdisk "$T/disk.img" "$T/fs.img"
$TT put "$T/disk.img" /2-Root/etc/rc "$T/big" --yes >/dev/null
same etc/big "$T/big"; same etc/rc "$T/big"
echo "ok   stale bitmap does not cross-link"

# a refused new file leaves the disk as it was: no room for the folder to grow, or an extent-mapped folder
mkdir -p "$T/small-root/d"; : > "$T/nil"
refuses() { # <disk fs options> <size> <what>
    rm -f "$T/fs.img"; mke2fs -q -F $1 -b 1024 -d "$T/small-root" "$T/fs.img" "$2"
    mkdisk "$T/disk.img" "$T/fs.img"
    if [ "$3" = full ]; then
        i=0
        for size in 65536 1024; do
            head -c $size /dev/urandom > "$T/fill"
            while $TT put "$T/disk.img" "/2-Root/fill-$i" "$T/fill" --new --yes >/dev/null 2>&1; do i=$((i + 1)); done
        done
    fi
    i=0
    while cp "$T/disk.img" "$T/before.img" &&
        $TT put "$T/disk.img" "/2-Root/d/a-fairly-long-file-name-number-$i" "$T/nil" --new --yes >/dev/null 2>&1; do
        i=$((i + 1))
        [ $i -lt 100 ] || fail "$3 folder never refused"
    done
    [ $i -gt 0 ] || [ "$3" = full ] || fail "$3 folder: nothing could be added"
    cmp -s "$T/disk.img" "$T/before.img" || fail "$3 folder: refusal changed the disk"
    check "$3 folder"
    echo "ok   $3 folder refusal"
}
refuses "-t ext2 -m 0" 2M full
refuses "-t ext2 -O extent" 8M extent

# too big for the partition: refused, and nothing changed
rnd toobig 20000000
cp "$T/disk.img" "$T/before.img"
$TT put "$T/disk.img" /2-Root/etc/rc "$T/toobig" --yes >/dev/null 2>&1 && fail "accepted a file that cannot fit"
cmp -s "$T/disk.img" "$T/before.img" || fail "a refused write changed the disk"
echo "ok   too big is refused untouched"
