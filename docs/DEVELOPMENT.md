# Development

## Layout

| Path | Content |
|---|---|
| `menu/` | the game menu, *MMCE Launcher*: a PS-X EXE in C with the patcher inside |
| `app/desktop/` | the native Tauri companion and Rust MMCD backend |
| `app/companion/` | the legacy Python companion and shared UI. `page/prepare/` runs `loader-pc.bin` in a JavaScript model of the console |
| `launcher/` | the patcher's start program (`loader.bin`, linked at 0x801c0000): mounts the image, analyses, places, patches, starts. Not the menu, in spite of its name. `launcher/build.py` links the same sources once more, without what is hardware, as `loader-pc.bin` for the companion app |
| `payload/` | the resident, the code that stays in RAM beside the game: replacement of libcd (`payload/libcd/`), transport to the card, streams, VBlank interrupt. Each replacement declares the libcd name it serves with `PV2_STUB(Name, symbol)`; `payload/build.py` makes the hook table from that |
| `payload/shared_config.h` | every structure that the launcher writes into the resident |
| `payload/tick_debug.h` | what test builds measure and report (`PV2_PAYLOAD_DEFINES`), nothing in a release |
| `image_facts.c` | everything that is derived from one program alone; runs on the PS1 and on a PC |
| `libcd_detect.c`, `families/` | finds libcd's functions with hashed signatures |
| `libcd_layout.c`, `libcd_plan.c`, `plan.c`, `payload_reloc.c`, `resident_place.c` | call sites, patch plan, relocation and placement of the resident |
| `crt0.c`, `idle_detect.c` | start-up code (heap, stack), the wait in VSync |
| `diagnostic/` | the guarded write of a checked plan; a test program for libcd |
| `common/` | code for launcher and payload |
| `tests/`, `test.sh` | tests of the patcher on this computer; `tests/profiles/` holds libcd addresses of four games, checked by hand |
| `menu/tests/`, `app/tests/` | tests of the menu and the app |
| `tools/` | packing (`mkapp.py`, `mkdist.py`), learning of signatures, statistics over many games |

[DESIGN.md](DESIGN.md) explains `launcher/` and `payload/`; read it before a change there. [GAME_NOTES.md](GAME_NOTES.md) has
the games and measurements behind single rules.

Names inside begin with `pv2`/`PV2`, the project's working name: `PV2PAYLD.BIN`, the blobs `PV2P`, `PV2I`, `PV2F`, and the C symbols. They are
part of the format on the card and stay.

## Projects it needs

Checked out beside this one; the folder of this one may have any name.

| | |
|---|---|
| [ps1-mmce](https://github.com/sd2psXtd/ps1-mmce) 1.1.0 or newer | client library for MMCE, the disc commands, `tools/mmce_disc.py` |
| [ps1-exe-loader](https://github.com/sd2psXtd/ps1-exe-loader) 1.x | starts programs from the menu; CMake toolchain file |
| [ps1-mmce-boot](https://github.com/sd2psXtd/ps1-mmce-boot) 1.x, built (`build/images`) | the boot cards in the companion app; without it the app has none, and `make dist` stops |
| `pcsx-redux` (optional) | tests in the emulator. Needs its MMCE card device |

The disc commands of ps1-mmce are **experimental**: commands and the `.mmcd` format may change in a 1.x release, and the
patcher follows them.

## Build

`./build.sh` builds and tests everything in a container. `./build.sh TARGET ...` passes targets to `make`:

| Target | Result |
|---|---|
| `patcher` | `launcher/build/loader.bin` and `PV2PAYLD.BIN`; what the MMCE Suite embeds |
| `menu` | `build/menu/mmce-launcher.exe` |
| `app` | `build/mmce-companion.pyz` |
| `standalone` | `build/standalone/mmce-companion`, for the system it runs on; needs PyInstaller, so mostly without the container |
| `test`, or `test-patcher`, `test-menu`, `test-app` | tests on this computer |
| `check` | looks for instructions the PS1 does not have, and at the RAM layout |
| `dist` | `build/dist`, the files of a release |

Without the container: LLVM 23 with the MIPS target and `ld.lld`, GCC for `mipsel-linux-gnu`, CMake, Make, a C and C++ compiler and
Python 3.9 or newer. `tools/toolchain.py` looks for LLVM; `LLVM_BIN` and `LLD` name another place. **The LLVM version matters**: the
patcher fits into its place with little more than 1 KB to spare, LLVM 19 makes it too large. Version 23 gives the same bytes in the container and on macOS.

`SDK_ROOT` and `LOADER_ROOT` name other places of the two projects.

## Native companion

Build the launcher and patcher with `make menu` or `./build.sh menu`, then run `make desktop` on the target system.
It uses Rust 1.95 or newer, Node.js and the Tauri system dependencies. The bundles appear under
`app/desktop/target/release/bundle/`. Use the platform setup in the official documentation. [Tauri prerequisites](https://v2.tauri.app/start/prerequisites/)

For a development window, run `cargo run --locked --manifest-path app/desktop/Cargo.toml`. The app embeds the shared UI,
the generated launcher and patcher, and the boot card assets if built. The asset paths can be set with `MMCE_LAUNCHER` and
`MMCE_BOOT_CARDS`. The latter points to the directory containing `BootCard.ini`.

The webview loads a local session on a random loopback port. A per-process token authorizes file operations.
The preparation worker reads binary sectors from that session while the Rust backend streams image imports and commits MMCD metadata.

`make test-desktop` checks the HTTP interface with synthetic discs, verifies newly written MMCDs using the SDK and checks
that the native backend can open an SDK-produced image.

## Tests

- `make test`: sanitizers are on. Some tests cut functions out of the sources with `sed` and run them against a model of the drive, the
  card or a program; `test.sh` says which.
- `test-app` runs the patcher on a made-up disc too if Node.js is there.
- The test of the disc commands needs `pcsx-redux` and is left out without it.
- **With your own games** (none is part of this project): `PV2_TEST_EXE`, `PV2_PROFILE_DIR`, `PV2_CORPUS`, see `test.sh`.
  `tools/corpus_db.py` makes a database of all programs of a disc collection. After a change of the analysis compare all of them with the version
  before: `tests/image_facts_tool.c` prints a line for each program that must stay equal.
- **In the emulator**: `python3 menu/tests/emulator_test.py FOLDER` drives the menu with made-up games and memory cards.
  `launcher/run.py GAME.zip` starts one game with the patcher.
- **On a console**: nothing else shows speed, races, load delays in code from other sources, or faults of the CD and memory
  card hardware. PCSX-Redux forgives a lot of that.

## Rules

- No game data in this repository: no programs, images, RAM dumps, BIOS files, covers, and no code cut from games or Sony's library.
  Build outputs may contain game code; they belong into a folder outside.
- A program that the patcher does not understand stops with a message. It must never run half patched.
- PS1 code is MIPS I. `tools/verify_isa.py` runs in each build.
- The launcher writes a value into the resident with `SET(…, structure, field, …)`, never at a number: the structures are in
  `payload/shared_config.h`.
- A change that is only for the reader gives the same bytes: compare `loader.bin` and `PV2PAYLD.BIN` with those from before.
- The resident is tight: after a change of `payload/` compare its size, and the messages about missing room over many games.

## Signatures

libcd and libetc are recognised by hashes of masked instruction words: two 32-bit hashes of a function's body, 20-bit
keys for the search, classes of masks (`families/gen_libcd.py`, `idle_detect.c`). They are made from signature data that stays
outside the repository (`PSYQ_SIGNATURES`). Without that data `test.sh` leaves out the check that the tables can be made again.

Versions of the library that are missing there are learned from games (`tools/learn_libcd.py`) into
`families/libcd_learned.json`, as hashes too. A body is stored only if it has so many fixed words that its hash cannot be
searched back to instructions; of a shorter one only name, offset and length. What they are learned from, programs and lists of names with
game addresses, stays outside.
