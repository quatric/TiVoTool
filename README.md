# TiVoTool

Back up, restore, browse and serve TiVo drives and images, in one small cross-platform C program.

- **Images:** raw drive images, byte-swapped Series 1 dumps (`dd conv=swab`), `.vhd` (fixed and dynamic), `.zip`, `.gz`,
  mfstools `.bak`/`.tbk` (v1 and v3, zlib, either byte order).
- **File systems:** MFS (32-bit and 64-bit, big and little endian, multi-drive volume sets) and ext2/3/4 partitions.
- **Backup / restore:** drive or image to raw `.img`, `.vhd` or an mfstools `.tbk`/`.bak`; and back again.
  Byte swapping is detected and preserved.
- **Explore:** list and extract files straight from the MFS inside any of the above, without restoring.
  Recording streams show under `/MFS/@streams`.
- **TiVo network:** `tivotool tivo discover` (mDNS), `tivo remote <ip> <keys...>` (network remote on port 31339, or MindRPC with `--rpc --mak KEY`),
  `tivo nowplaying <ip>` and `tivo pull <ip> <n|text|all> <out> [--decrypt out.mpg]` (`all` takes a folder and skips files it already has) (TiVoConnect with your Media Access Key), and
  `tivo hmo <folder>`, which announces a folder of MPEG files to the TiVo (UDP 2190 beacon plus TiVoConnect XML, as pyTivo and tivohmo do) so it shows in My Shows.
  Right-click in the image browser (macOS, Windows, GTK) for Extract and Extract All; the macOS right-click menu was seen working, the extraction itself is the same code as the Extract button and the command line, and the Windows and GTK menus only compile. `tivo pull <ip> all <folder> --decrypt` downloads every recording and decrypts it to `.mpg`.

`tivotool tivo status <TSN>` asks account.tivodatabase.com for a TiVo's service state (only the TSN is sent); the TiVo window has an Account Status tab for it, and Find TiVos fills in the TSN. Checked against the real site with a made-up TSN, which answers "Never Set Up"; the macOS tab was seen, GTK compiles, the Windows tab compiles.

The macOS and Windows apps have the same in a TiVo window, with an on-screen remote shaped like a TiVo remote (TiVo, Live TV, Guide, direction pad with Select, thumbs, Info, channel, transport, number pad; one shared layout in `src/remote_layout.h`, with icon buttons drawn from the PNGs in `resources/remote` made by `tools/make_icons.py`; the macOS and GTK versions were seen running, the Windows one only compiles) (File > TiVo Remote and Recordings); the GTK build has it too. The GTK window now compiles (GTK 3.24, checked on macOS with Homebrew GTK; `make gtk`) and its main and TiVo windows were clicked through against a fake TiVo, but not on Linux, and its save dialog did not draw under macOS GTK. Recording downloads follow kmttg (HTTP digest as user `tivo` with the Media Access Key, session cookie, retry while the TiVo is busy); they have only been run against a fake TiVo that enforces the same digest and cookie.
  This is the TiVoConnect/HMO transfer protocol, not the on-TiVo HME application SDK. Files are served as they are: no transcoding, so .ty files need remuxing elsewhere.
  Tested only against local fake servers (no real TiVo was available); MindRPC needs `openssl` on PATH and some newer TiVos want a client certificate (`--cert`).
- **Writing v3 backups:** `tivotool backup <disk> <out.tbk> -f tbk3` writes an mfstools v3 (TBK3) backup of an MFS disk: raw partitions, volume header, log and every inode with its data, zlib compressed. A real 64-bit TiVo HD XL-class image backed up to a file that restores here to an image whose zone maps verify and whose 27,636 non-stream files match the original. Not checked against the real `mfsrestore`; 32-bit, Series 1 and little-endian MFS are untested.
- **TiVo software version:** `tivotool osver <image>` (also shown by `info` and in each app's Image Information window) reads the running TiVo OS from the MFS `/SwSystem` records (the one matching `ACTIVE`, with model and platform), each root partition's `/etc/build-version` (build date and branch) and the boot parameters in block 0 (which root is active, `brev`). Checked on 8 real images from Series 1 to TiVo HD; a v3 (TBK3) backup shows the MFS record only.
- **Serve:** `tivotool serve` shares the image contents over HTTP with range requests.
- **FUSE:** `tivotool mount` (build with `make FUSE=1`).
- **View recordings:** `tivotool view file.ty` downloads the newest [mobipeg](https://github.com/quatric/mobipeg) on first
  use (checksum verified) and opens the file.
- Discord Rich Presence, optional sound effects (off by default).

```
make            # macOS: Universal 2 (10.9+); Linux: native
make test       # round-trip tests on a synthetic TiVo disk
build/tivotool info disk.img
build/tivotool ls "Series 1.tbk" /MFS
build/tivotool backup /dev/rdisk4 backup.tbk
```

## Status

The raw-device path was exercised without a physical drive by attaching raw TiVo images as block devices (`hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount`): `verify`, `ls`, `mfsexpand --apply`, backup from the device and `restore --yes` onto a second device all round-trip with identical stream hashes. A physical drive may still behave differently (USB bridges, sector sizes), so back up first.

Checked against 13 real MarioCube backups (Series 1, Series 2, DirecTV, Humax, Pioneer, Toshiba, TiVo HD and Roamio): all open, list and verify. One UK Series 1 backup omits the second MFS pair its volume list names; it opens as a partial volume set.

`tivotool verify` checks volume header and zone map checksums on both 32-bit and 64-bit MFS (confirmed on real Series 1/2/3, TiVo HD and Roamio images). The Windows GUI starts and stays up under Wine; its window was not inspected.

The Windows command-line core was run under Wine against real images (listing, extraction byte-identical to the macOS build, checksums). The FUSE driver compiles against macFUSE (`make FUSE=1`) but mounting could not be tested here because the macFUSE system extension was not enabled.

Recording titles are read from the MFS database objects (Recording, Showing, Program) and shown in `@streams` as `Title - Episode [id].ty`; `tivotool titles <image>` lists them. `tivo hmo <folder>` shares video, music (mp3, m4a, aac, wav, wma) and photos (jpg, png, gif) to the TiVo's Music, Photos & More menu; the TiVo's Filter decides which kinds are listed. Files are sent as they are, never transcoded, so the TiVo must be able to play them itself. Tested against a local client only. `tivo hmo` also runs a small HME application ("TiVoTool Player", `/hme/player`, announced over mDNS as `_tivo-hme._tcp`) in the style of Streambaby: a folder menu on the TV (up/down, select or right to open, left or clear to go back), then streams the video with play, pause, select, fast forward, rewind, advance (next in the folder) and replay (previous); clear or left returns to the menu, and it moves on when a video ends. No transcoding, so files must be TiVo-playable (MPEG-2 and what the TiVo accepts). The HME wire format comes from hmeforpython and was checked against a client that speaks the TiVo side; it has not run on a real TiVo, and the fast forward and rewind speeds are guesses. Subtitles come from a `.srt` file next to the video (INFO toggles them) and the position is remembered in `.tivotool-resume` in the shared folder; both are checked against the test client only, and the clock the subtitles follow is estimated unless the TiVo reports a position (the report key name is a guess).

kmttg-style management over MindRPC: `tivo rpc <ip> <type> [json fields]` sends any request, `tivo todo` and `tivo seasonpasses` list titles, `tivo delete|undelete <ip> <recordingId>` change a recording's state (request shapes follow kmttg and the arantius notes; framed and tested against a fake, untried on a real TiVo; needs openssl, macOS and Linux only).

Verified on real Series 1, Series 2 and DirecTV images; not confirmed on 64-bit (Roamio) volumes.

`mfsadd` / `mfsexpand` default to a dry run; `--apply` writes. 32-bit (Series 1 to TiVo HD) and 64-bit (Roamio-class) MFS are both supported. The checksum code is verified against real volumes (`tivotool verify`), and the zone-map builder reproduces the layout of every real zone map (`verify --zones`: 0 differences on real Series 1/2/3, TiVo HD and Roamio images). An expanded copy of a real Sony image, and of the Roamio image (7 zone maps, all checksums valid, media region grew, tree still lists), re-verify and re-open. None of this has been tried on a physical TiVo drive or booted in a TiVo: work on an image or a backup first.

Repairs known from mfstools and mfs-utils, all dry runs unless `--apply` is passed:

- `bootfix <disk>`: restores the boot partition bytes of a Series 5 or later drive from the `root=` boot parameter (mfstools `bootsectorfix`).
- `divorce <disk>`: removes the mark left by TiVo's eSATA expander from a 64-bit volume header, as mfstools does on restore. 32-bit volumes have no such mark.
- `markclean <disk>`: has the TiVo clean up recordings whose video is missing (Series 2 and later).
- `capunlock <image>`: lifts the Toshiba SD-H400 capacity lock (clips and user area sizes in the active disk configuration).
- `dumpobj <image> <path|fsid>`: prints a database object.

`bootfix`, `divorce` and `markclean` save the sector they overwrite (`--save`). None of these has been tried on real TiVo hardware.

`qunlock <drive>` unlocks a capacity-locked Quantum drive from an early TiVo, sending the same vendor ATA command (`0xF0`) as the DOS `qunlock.exe`. It identifies the drive first and refuses non-Quantum models unless `--force` is given; `--dry-run` prints the registers without touching anything. Power cycle the drive afterwards. It needs root or administrator rights and a connection that passes ATA commands through (a direct IDE/SATA port; many USB adapters do not). Linux and Windows only, and not yet tried on a real locked drive.

`mfscopy <source> <dest>` copies a whole TiVo drive, image or backup to another drive or image (the same write path as `restore`). `--expand` then adds an MFS pair in the unused space of a larger destination, and `--supersize` raises `MaxDiskSize`. It copies every sector; it does not shrink or filter recordings.

`mfssupersize <image>` sets the active disk configuration's `MaxDiskSize` to the largest value (or `--size N`), so the TiVo can use the whole drive. It is a dry run unless `--apply` is passed; the record is patched in place and the old contents are saved for undo.

`restore <in> <disk> --swap MiB --var MiB` lays the partitions out again with a different swap or `/var` size while restoring. Backups made with MFS Tools leave both partitions out; a restore to a drive or disk image creates them at 128 MiB each unless other sizes are given. A resized or new `/var` is left blank for the TiVo to set up, so anything in the old one is lost, and swap gets a new header. The source is not changed.

`backup -f live` writes the MFS Live format (WinMFS/DvrBARS `MFSLIVEV002`): boot-set partitions and MFS application partitions as zlib streams plus the small system streams (fsid up to 3000; no recordings). Written from the layout of 13 real backups and the WinMFS disassembly (header words 0x70, 0x7c and 0x84 and the stream sizes follow it); for 12 of them restoring our backup gives a raw image identical to restoring the original (the UK Series 1 one lacks a partition). WinMFS is a GUI program that could not be driven here, so its acceptance of the file is unconfirmed. Which streams WinMFS keeps is only approximated (fsid <= 3000 matches the Series 2 backups, not the TiVo HD ones, where WinMFS keeps a few more). Restoring a non-byte-swapped Live backup (Series 2 and later) used to produce a byte-swapped image; that is fixed.

Verified on real TiVo backups from the MarioCube restore-image library (MFS Live `.tbk` files from a Series 1, Series 2 and TiVo HD): the MFS tree, `@streams` recordings (real `.ty` data) and the ext root all browse and extract, and a backup converts to a raw image.

Reading and imaging are tested against synthetic disks built by `tests/mkimage.c`. Real-world MFS, mfstools backups
and Roamio-era images should be verified against your own drives before you rely on them for recovery.
`tivotool decrypt in.TiVo out.mpg --mak KEY` decrypts TiVoToGo downloads (program and transport streams; a port of
tivodecode-ng). It is only tested against a synthetic program stream, so treat transport-stream output as unverified.
Real TBK3 backups open and browse (checked against a 1.2 GB TiVo HD XL `.bak`, which uses the older 8-byte partition entries and has no inode log; both layouts are detected). v3 (TBK3) backups restore onto a disk too: `restore`, `verify` and conversion to raw/vhd/tbk rebuild the disk from the backup's own partition table. The stream stores no zone maps, slot numbers or run lists, so they are rebuilt: zone maps from the backup's zone table (the builder regenerates all 33 real zone maps I had, 32-bit and 64-bit, byte for byte from their own free space), inodes placed by the fsid hash with chain flags, and file data allocated from the zones. Checked on one real backup (a 64-bit TiVo HD XL `.bak`): the restored image verifies (volume header and all zone map checksums) and its extracted MFS tree (87,119 files) is identical to the backup's. Not done: restoring onto a different-sized drive (the layout of the backup is kept; use `mfsexpand` afterwards), little-endian 32-bit v3 backups, and anything on a physical TiVo; the 32-bit path has only the zone map check behind it.

See [CREDITS.md](CREDITS.md). TiVoTool is licensed GPL-3.0-or-later (see LICENSE).

## Working on a plugged-in drive

`tivotool drives` lists drives, and `ls`, `get` (files and folders) and `put` take a drive path in place of an image: `/dev/diskN` on macOS, `/dev/sdX` on Linux, `\\.\PhysicalDriveN` on Windows (run as root or administrator). In the apps use File > Open Drive: macOS and Linux ask for your password, Windows offers to restart as administrator. In the apps, right-click and choose Write: on a file it replaces the contents, on a folder it adds a file.

A drive edit unmounts the drive, saves the file's old contents in `~/.tivotool/undo/`, writes, flushes, and reads the file back. The limits of image editing still apply: a replacement must fit the space the file already has, a new file holds at most 452 bytes and cannot be removed, and the transaction log is not touched. Those size limits are for MFS.

Linux partitions (the folders such as `2-Linux root`) take replacements of any size and new files (mode 0755), as far as there is room. ext2 and cleanly closed ext3 only; a journal waiting to be replayed, checksummed or 64-bit filesystems and extent-mapped files are refused. Big-endian partitions can be read and extracted but not yet written. **Back the whole drive up first.** Tested on virtual disks (512-byte and 4K sectors), not on a physical TiVo drive, and no edited drive has been booted.

## Editing

`tivotool put <image|vhd|tbk|bak> <mfs path> <file>` replaces the contents of an existing MFS file (plain files and database objects such as `/MFS/ApgBoot`). The new data must fit the space the file already has; growing a file is not supported, and the transaction log is not touched. Raw images and fixed VHDs are edited in place. A `.tbk`/`.bak` backup is restored once to `<name>-edited.img`, which is edited; open that file for further writes (they are immediate) and use Back Up to pack it again, or give `--out new.tbk` to write a backup in one go. The original backup is never changed. Dynamic VHDs and TBK3 backups are refused.

Before any edit you are asked: "Later Series 2 and up need a modification to the PROM chip in order to load some of the modified assets. Are you sure you want to do this?" The GUIs (right-click, Write...) have a "Don't tell me this again" box, remembered in `~/.tivotool/settings`; the CLI takes `--yes`, or `edit_warning=off` in that file.

Tested on a synthetic image and a real DVR image (same-content replace); the macOS/GTK/Windows menus compile but the dialogs have not been clicked through, and nothing has been booted on a TiVo.

---

More open-source projects from [quatric software](https://quatricsoftware.com/).

### Partition table repairs

For a drive that MFS Tools grew and the TiVo now wants to divorce or reformat. All three only rewrite the partition map and the volume header, are dry runs without `--apply`, and save the old sectors first (`--save`, default `partition-map-backup.bin`).

- `tivotool mfsaddfix <disk>`: Series 5 and later. Moves partitions 15 and 16 into free placeholder slots. With no free slot it refuses unless `--drop-added` is given, which removes them and loses what is stored only there.
- `tivotool apmfix <disk>`: Series 4. Merges partitions 15 and 16.
- `tivotool 8tbprep <disk>`: Series 4. Merges 12 and 13 and moves 15 to 13, freeing a slot for an 8 TB upgrade.

### Checking a volume

`tivotool mfsck <disk or backup>` runs the checks of MFS Tools' `mfsck`: checksums, the zone map chain and bitmaps, every inode, and which inode owns each block. It never writes, and exits 1 when it finds a problem.

`tivotool mfsstate <disk> --state clean|ok|fschk|logchk|dbchk` sets the volume state the TiVo reads at boot (a dry run without `--apply`).

### Export, import and purge

The media tools of mfs-utils.

- `tivotool export <image> <recording> <out.tmf>`: writes a TMF file (`showing.xml` and the recording's `.ty` parts). `<recording>` is a stream id from `titles`, or a recording's MFS path or id; `--xml` writes only the XML.
- `tivotool import <disk> <stream id> <file>`: overwrites the start of an existing stream. The inode is not changed, so the file must fit what the stream already holds.
- `tivotool mfspurge <disk>`: zeroes unused space so a full image compresses well. It runs only when `mfsck` finds no problems. Use it on a drive the TiVo shut down cleanly.

Import and mfspurge are dry runs without `--apply`.
