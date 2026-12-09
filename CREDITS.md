# Credits

TiVoTool is a clean C implementation built from what these projects and their
authors worked out and documented. It would not exist without them. Thank you.

## File systems, backups and restore

- **MFS Tools** by Steven Lang ("Tiger" on the TiVo Community Forum), with the Mac OS X port by Mike Wiese, and the
  3.x versions kept alive by the TiVo Community Forum maintainers, including the
  [thess/mfstools](https://github.com/thess/mfstools) fork (64-bit MFS, Roamio support).
  The .bak/.tbk (TBAK, TBK3) formats, volume header, zone maps, inode and directory layouts, and the
  Apple partition map conventions used here were learned from its source. MFS Tools is GPL licensed;
  TiVoTool is GPL-3.0-or-later for that reason. Compression library credit in that project: Jean-loup Gailly and Mark Adler.
- **mfs-utils** ([SourceForge](https://sourceforge.net/projects/mfs-utils/)) and **jmfs**
  ([krbaker/jmfs](https://github.com/krbaker/jmfs)) - MFS structure and object documentation.
- **tivo4tiny**, **WinMFS** (winmfs_beta9_3f), **DvrBARS** and **mfsr** (DvrBUFR) - Windows backup/restore tools whose
  behaviour and partition handling were studied. `mfsr.exe` was analysed with Ghidra (static analysis only, never run).
- **ovit** ([keplersj/ovit](https://github.com/keplersj/ovit)) - TiVo disk tooling reference.
- **MarioCube** TiVo restore image repository - the .tbk/.bak/.vhd/.zip images the formats were checked against.

## TiVo files, network and remote control

- **tivodecode** by Jeremy Drake (portions from mpegcat by Kees Cook; Turing cipher by Greg Rose) and
  **tivodecode-ng** by William McBrine - .TiVo decryption research.
- **tivolibre** (fflewddur), **kmttg**, **cTiVo** (Hugh Mackworth), **pyTivo** and **tivoremote** (William McBrine),
  **Archivo** (Straylight Labs), **tivo-remote** (forty2), **tivo.py** (phpmycoder), **TivoTools** (marwatk),
  **tivo-control-server** (Matt Galloway) - TiVo file transfer, streaming and network remote protocol.
- **TiVoRPCPlus** and **TiVoRPC** (dwilliamsuk) - the Discord Rich Presence design.
- **TiVo Database** (tivodatabase.com) - model and release reference.

## Libraries and the rest of the stack

- **zlib** by Jean-loup Gailly and Mark Adler.
- **mobipeg** (quatric) - plays .ty and .ty+ files; TiVoTool downloads the newest release on request.
- **GodModeWii** (quatric) - the sound-effect design TiVoTool follows.
- **DazzleRecorder** (quatric) - build, packaging and self-update design.
- macFUSE, fuse-t and libfuse - the FUSE layer.

## Trademarks

TiVo and the TiVo logo are trademarks of their owners. TiVoTool is an independent project and is not
affiliated with or endorsed by TiVo. The logo is used only to identify the platform the tool works with.

## Sounds and artwork

- The optional sound effects (off by default) are the TiVo interface sounds, packed as in
  [GodModeWii](https://github.com/quatric/GodModeWii)'s `res/tivo.bin` (raw 32 kHz stereo PCM).
- The logo is the TiVo 2011 logo from Wikimedia Commons (`TiVo_logo_2011_RGB.svg`), used only to identify the platform.

## MFS Live backups

- The `MFSLIVEV001/V002` `.tbk` layout was worked out by reading the backup and restore code of WinMFS (mfslive.org) in Ghidra, and checked against real backups from the MarioCube TiVo restore-image library.

## MFS database objects

- The object and attribute layout and the schema ids (Recording 14, Showing 7, Program 3, RecordingPart 39) come from krbaker/jmfs (`schema.txt` and the db object classes) and thess/mfstools (`mfsdbschema.c`).

## TiVo network features
- **wr0ngway/tivohmo** - the HMO beacon and TiVoConnect container/format XML layout.
- **arantius' MindRPC gist** (gist 1009602) and **larsenv/TiVoRPCPlus**, **TiVoRPC** - the network remote and MRPC/2 framing, `bodyAuthenticate`, `keyEventSend`.
- **pyTivo**, **kmttg** and **cTiVo** - TiVoConnect Now Playing queries, digest auth with the Media Access Key and TiVoToGo downloads.

- [hmeforpython](https://github.com/wmcbrine/hmeforpython) (wmcbrine, LGPL-2.1+): HME wire format (handshake, chunking, variable-length integers, command and event numbers) for the HME player app.
- [Streambaby](https://sourceforge.net/projects/streambaby/) (abandoned HME streaming app): model for the on-TV folder menu and streaming flow of the HME player. No Streambaby code is used.
- [kmttg](https://sourceforge.net/projects/kmttg/): model for the MindRPC management commands (todo, season passes, delete).
