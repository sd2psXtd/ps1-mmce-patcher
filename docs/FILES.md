# Files

What lies on the card and in the images, besides the container itself (`ps1-mmce/doc/ps1-mmce-image.md`).

All numbers are little endian. Checksums are FNV-1a, 32 bits.

## Cover: blob `XCOV` in a `.mmcd` image

`.mmcd` images hold named blobs (`ps1-mmce`, `tools/mmce_disc.py`: `put_blob`,
`get_blob`). A cover needs no other file:

| Offset | Bytes | |
|---|---|---|
| 0 | 4 | `MCV1` |
| 4 | 2 | width, 16 to 256, a multiple of four |
| 6 | 2 | height, 16 to 200 |
| 8 | 8 | 0 |
| 16 | 512 | 256 colours: 5 bits red, green, blue from bit 0 on, bit 15 set |
| 528 | width × height | a byte a pixel, rows from the top |

A colour of 0 would be transparent on the console; black is `0x8000`. The
launcher shows a cover in up to 172 × 108 pixels of its screen of 512 × 240, whose
pixels are 0.625 times as wide as high: a square on the TV. The app makes
176 × 112. For a playlist, the cover of the first disc counts.

Other blobs the launcher reads: `GMID` (serial number) and `NAME` (title,
UTF-8, up to 127 bytes).

## The patcher's data: blobs `PV2P`, `PV2I`, `PV2F`

| Blob | |
|---|---|
| `PV2P` | module pack: the sectors that patching changed, which the card serves in place of the originals. On a card without that command, every module in full |
| `PV2I` | index of the pack |
| `PV2F` | analysis of the boot program |

They belong to one build of the patcher and are made again when it changes. [DESIGN.md](DESIGN.md#what-is-kept-in-the-image) has their
layout. `PV2PAYLD.BIN` in the card's top folder is the resident's code, the same for all games; the launcher and the MMCE Suite write it if it is
missing or does not fit.

## Names

`Title (Region) (Disc 2) (Remark).mmcd`. The title ends before the first bracket
after a space. The region is the first bracket that begins with USA, Europe,
Japan, or a country of Europe. Files of one folder that differ only in
`(Disc N)` (also `Disk`, `CD`; N up to 16) are one game.

## Playlist: `.m3u`

One image a line, up to 16, in the order of the lid. A name counts from the
playlist's folder, or from the card's top folder if it begins with `/`. The
playlist of a game has the name of its discs without `(Disc N)`; the launcher
then shows the playlist and not the discs.

## `MMCE-LAUNCHER/`

The search for games leaves this folder out, as well as `MemoryCards` and
names that begin with a dot.

| File | |
|---|---|
| `LIBRARY.DAT` | the list of games: `MLB1`, number of games, bytes of names, checksum, the entries (`game_t` in `menu/src/library.h`), the paths. Without it, or with a wrong checksum, the list is empty until the search has ended |
| `STATE.DAT` | settings, recent games, favourites: `state_t` in `menu/src/state.h`, begins with `MLS3` and a checksum. `MLS1` files, without the background, and `MLS2` files, without the link speed, are read too. A favourite is the checksum of the game's path |
| `CONSOLE.DAT` | what differs from console to console, for preparing games with the app: `MCON`, version 1, flags (1: European, 2: the BIOS kernel is a known one, 4: the CD controller plays sound that it is given), then two values that the patcher's resident needs from the BIOS (`launcher/console_facts.h`). Words of 32 bits |
| `PREPARE.DAT` | only while games are prepared: which ones, how far it is, what failed (`list_t` in `menu/src/prepare.c`) |
| `BACKGROUNDS/*.mcv` | background pictures: the format of a cover with 512 × 240 pixels; at offset 8 the checksum of everything from offset 16 on (0: not checked), then four bytes of 0. The name is what the settings show: up to 47 bytes with `.mcv`. The launcher takes 48 pictures |
| `Disc queue.m3u` | the last disc queue |
| `SAVES/*.mcs` | a save: its directory entry (128 bytes), then its blocks of 8192 bytes. The usual format of memory card programs |
| `CARDS/*.mcd` | a whole memory card, 131072 bytes; `.mcr` is read too |

New files are written as `NAME.new` and take the place of the old one when they
are whole.
