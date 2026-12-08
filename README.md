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
  `tivo nowplaying <ip>` and `tivo pull <ip> <n|text> <out> [--decrypt out.mpg]` (TiVoConnect with your Media Access Key), and
  `tivo hmo <folder>`, which announces a folder of MPEG files to the TiVo (UDP 2190 beacon plus TiVoConnect XML, as pyTivo and tivohmo do) so it shows in My Shows.
  The macOS and Windows apps have the same in a TiVo window (File > TiVo Remote and Recordings); the GTK build has it too but that code has never been compiled.
  This is the TiVoConnect/HMO transfer protocol, not the on-TiVo HME application SDK. Files are served as they are: no transcoding, so .ty files need remuxing elsewhere.
  Tested only against local fake servers (no real TiVo was available); MindRPC needs `openssl` on PATH and some newer TiVos want a client certificate (`--cert`).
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

Recording titles are read from the MFS database objects (Recording, Showing, Program) and shown in `@streams` as `Title - Episode [id].ty`; `tivotool titles <image>` lists them. Verified on real Series 1, Series 2 and DirecTV images; not confirmed on 64-bit (Roamio) volumes.

`mfsadd` / `mfsexpand` (32-bit MFS: Series 1 to TiVo HD) default to a dry run; `--apply` writes. The checksum code is verified against real volumes (`tivotool verify`), and an expanded copy of a real Sony image re-verifies and re-opens, but this has not been tried on a physical TiVo drive: work on an image or a backup first. 64-bit (Roamio-class) volumes are refused.

Verified on real TiVo backups from the MarioCube restore-image library (MFS Live `.tbk` files from a Series 1, Series 2 and TiVo HD): the MFS tree, `@streams` recordings (real `.ty` data) and the ext root all browse and extract, and a backup converts to a raw image.

Reading and imaging are tested against synthetic disks built by `tests/mkimage.c`. Real-world MFS, mfstools backups
and Roamio-era images should be verified against your own drives before you rely on them for recovery.
`tivotool decrypt in.TiVo out.mpg --mak KEY` decrypts TiVoToGo downloads (program and transport streams; a port of
tivodecode-ng). It is only tested against a synthetic program stream, so treat transport-stream output as unverified.
Not implemented yet: applying `mfsadd`/`mfsexpand` (planning works), restoring v3 (TBK3) backups onto a disk,
recording titles from the MFS object schema.

See [CREDITS.md](CREDITS.md). TiVoTool is licensed GPL-3.0-or-later (see LICENSE).
