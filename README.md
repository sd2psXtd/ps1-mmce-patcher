# MMCE Game Patcher

A generic, in-RAM CD-library patcher that boots unmodified PlayStation games
from the SD card of an MMCE device (sd2psXtd, or the MiSTer core's virtual
MMCE). The launcher reads the game's single-file disc image (`.mmcd`) over MMCE, finds the Psy-Q
`libcd` functions in the boot EXE and its modules, replaces their call sites
with a small resident that reads sectors from the image instead of the CD
drive, and starts the game. The only thing it writes into the image is its own
module pack (see below); nothing game-specific is stored in the patcher.

Status: in development. A game or module the patcher cannot handle stops with a
message; it never runs unpatched.

The MMCE Suite (`ps1-mmce-suite`) embeds the launcher: Cross on a `.mmcd` image
in its file browser boots the game through the patcher.

Internal identifiers keep the `pv2`/`PV2` prefix of the project's working
name: the payload file `PV2PAYLD.BIN`, the image blob tags `PV2P`/`PV2I` and
the C symbols. They are part of the on-card format and stay as they are.

## Layout

| Path | Content |
|---|---|
| `launcher/` | The PS-X EXE that mounts the image, analyses, places, patches and starts the game |
| `payload/` | The resident: libcd replacement (`payload/libcd/`, from the Crash 2 proof of concept), MMCE transport, stream/IRQ support; built with LLVM LTO. Each replacement function declares the libcd name it serves with `PV2_STUB(Name, symbol)` (`payload/pv2_stub.h`); `payload/build.py` builds the hook table from these declarations |
| `libcd_detect.c`, `families/` | Generic libcd function detection from hashed signature tables |
| `libcd_layout.c`, `libcd_plan.c`, `plan.c`, `payload_reloc.c` | Call-site layout, patch plans, resident relocation |
| `crt0.c`, `idle_detect.c` | Start-up code analysis (heap/stack), VSync wait detection |
| `diagnostic/` | Guarded commit of a validated plan; the libcd diagnostic harness |
| `tests/`, `test.sh` | Host tests (sanitizers), placement and layout tools |
| `common/` | Code shared by launcher and payload |
| `tests/profiles/` | Hand-verified libcd addresses of four games (addresses only, no game data) |
| `tools/` | Investigation tooling (signature learning, corpus coverage, kernel survey), toolchain discovery (`toolchain.py`), Redux settings template |

## Disc image and ps1-mmce

The patcher is a client of the `ps1-mmce` library and relies on its disc image
commands (OPEN_DISC, READ_SECTORS, GET_TOC, GET_SUBQ_AT, OPEN_DISC_BLOB). Those
are **experimental** in protocol 1.0: the commands and the `.mmcd` format may
still change in a 1.x release, and the patcher follows them. A device without
them is refused ("MMCE FIRMWARE HAS NO DISC IMAGE SUPPORT"); there is no
CUE/BIN fallback. Convert a game with `ps1-mmce/tools/mmce_disc.py pack`.

The patcher stores its data in blobs of the image, under tags that belong to
the patcher (the `ps1-mmce` documents define only the container):

| Tag | Content |
|---|---|
| `PV2P` | module pack, including its swap area (updated in place) |
| `PV2I` | index of the pack |

The first launch of a game writes both through replace views; later launches
read them through read views, and the raw sectors through the read-only `SECT`
view. A pack built elsewhere is added with
`mmce_disc.py put GAME.mmcd PV2P GAME.PV2` and `... PV2I GAME.PVI`. The
launcher looks for `GAME.MMCD`, or the only `*.MMCD` at a card root, or takes
the path from a launch request.

## Building

Checked out beside this repository (its folder name does not matter):
`ps1-mmce` (MMCE client library, 1.x) and, for the disc client test and Redux
runs, `pcsx-redux` with its MMCE device. Builds need LLVM/Clang with the MIPS
target, `ld.lld` and Python 3; `tools/toolchain.py` finds them (override with
`LLVM_BIN` and `LLD`).

```sh
python3 launcher/build.py   # launcher/build/loader.bin and PV2PAYLD.BIN
sh test.sh                  # host tests; the disc client test needs pcsx-redux
```

Or with Docker, from this directory (`ps1-mmce` beside it):

```sh
docker build -t mmce-game-patcher-builder .
docker run --rm -v "$PWD/..:/work" -w "/work/$(basename "$PWD")" mmce-game-patcher-builder
```

CI (`.github/workflows/build.yml`) runs the same build and tests on every push.

Optional game-based checks run when `PV2_TEST_EXE`, `PV2_PROFILE_DIR` or
`PV2_CORPUS` point at boot EXEs outside the repository (see `test.sh`).

## No game or SDK data

The repository contains no game files, BIOS images or SDK code. libcd and
libetc are recognised by hashes of masked instruction words (two 32-bit body
hashes, 20-bit anchor keys, per-word mask classes; `families/gen_libcd.py`,
`idle_detect.c`), generated from signature data that stays outside the
repository. libcd builds missing from the public signature set are learned
from games (`tools/learn_libcd.py`) into `families/libcd_learned.json` in the
same hash-only form: a body is stored only if it has enough fixed words that
its hash cannot be searched back to instructions; a shorter one is stored as
name, offset and length only. The learning inputs (EXEs, name maps with game
addresses) stay outside the repository. Game EXEs, disc images, RAM dumps and
build outputs that contain game code belong in a scratch directory, never in
this tree.
