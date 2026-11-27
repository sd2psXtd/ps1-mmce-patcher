# PS1 patcher v2

A generic, in-RAM CD-library patcher that boots unmodified PlayStation games
from the SD card of an MMCE device (sd2psXtd, or the MiSTer core's virtual
MMCE). The launcher reads the game's CUE image over MMCE, finds the Psy-Q
`libcd` functions in the boot EXE and its modules, replaces their call sites
with a small resident that reads sectors from the image instead of the CD
drive, and starts the game. Nothing is written to the image, and nothing
game-specific is stored in the patcher.

Status: in development. See `NEXT_SESSION.md` for the current state, coverage
results and open work, and `STATUS.md`/`HANDOFF.md` for the history.

## Layout

| Path | Content |
|---|---|
| `launcher/` | The PS-X EXE that mounts the image, analyses, places, patches and starts the game |
| `payload/` | The resident: libcd replacement (`payload/libcd/`, from the Crash 2 proof of concept), MMCE transport, stream/IRQ support; built with LLVM LTO |
| `libcd_detect.c`, `families/` | Generic libcd function detection from hashed signature tables |
| `libcd_layout.c`, `libcd_plan.c`, `plan.c`, `payload_reloc.c` | Call-site layout, patch plans, resident relocation |
| `crt0.c`, `idle_detect.c` | Start-up code analysis (heap/stack), VSync wait detection |
| `diagnostic/` | Guarded commit of a validated plan; the libcd diagnostic harness |
| `tests/`, `test.sh` | Host tests (sanitizers), placement and layout tools |
| `common/` | Code shared by launcher and payload |
| `tests/profiles/` | Hand-verified libcd addresses of four games (addresses only, no game data) |
| `tools/`, `bench/` | Investigation tooling, MiSTer/Redux bench scripts, Redux settings template (`bench/TOOLS.md`) |

## Dependencies

Checked out beside this directory: `ps1-mmce` (MMCE client library) and, for
tests and Redux runs, `pcsx-redux` with its MMCE device. Builds need LLVM/Clang with the MIPS
target and Python 3.

```sh
patcher_v2/test.sh          # from the workspace root
```

Optional game-based checks run when `PV2_TEST_EXE`, `PV2_PROFILE_DIR` or
`PV2_CORPUS` point at boot EXEs outside the repository (see `test.sh`).

## No game or SDK data

The repository contains no game files, BIOS images or SDK code. libcd and
libetc are recognised by hashes of masked instruction words (two 32-bit body
hashes, 20-bit anchor keys, per-word mask classes; `families/gen_libcd.py`,
`idle_detect.c`), generated from signature data that stays outside the
repository. Game EXEs, disc images, RAM dumps and build outputs that contain
game code belong in a scratch directory, never in this tree.
