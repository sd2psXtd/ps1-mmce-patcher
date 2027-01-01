# Releasing

## Order of the projects

Each needs the one before:

1. **Card firmware** (sd2psXtd) with the disc commands. Put its version into [the user guide](USER_GUIDE.md#the-card).
2. **ps1-mmce**, tag `v1.1.0` or newer.
3. **This project.** `PS1_MMCE_REF` and `PS1_EXE_LOADER_REF` in `.github/workflows/build.yml` name the tags it is built with.
   The boot cards in the companion app are built from the tag `PS1_MMCE_BOOT_REF` of ps1-mmce-boot.
4. **MMCE Suite**: `PATCHER_REF` there names the tag of this project. The Suite embeds `loader.bin` and `PV2PAYLD.BIN`.

## Checklist

1. Update `VERSION` and the package version in `app/desktop/Cargo.toml`, refresh `app/desktop/Cargo.lock`, and add a dated heading in `CHANGELOG.md`. The form is `1.2.3`, or `1.2.3-beta.4` for test versions. The version
   is in the header of `mmce-launcher.exe` (at 0x60, after `MMCE LAUNCHER` at 0x4c); the companion app compares it with the one on
   a card and offers the update. So give every file that leaves this computer its own version.
2. `./build.sh all test check dist`.
3. `python3 menu/tests/emulator_test.py FOLDER`.
4. After changes of `launcher/` or `payload/`: a survey of many games in the emulator against the version before, then on a console at
   least a game with films, one with audio tracks, one with several programs, one with a large boot program (Syphon Filter 2), and one that saves;
   with a wired and with a wireless controller. Start one of them from the menu, with a `PV2PAYLD.BIN` of the version before on the card.
5. [Compatibility](COMPATIBILITY.md): version, figures, games; the serial numbers in `app/companion/compatibility.json` belong to it.
6. Look through `git status` and the changes for game data, names, paths and addresses of your own machine.
7. Tag `vVERSION` and push it. The workflow builds everything again, makes the app for macOS, Windows and Linux, and creates a **draft** release with all
   files (`tools/release_files.sh`), a pre-release if the version has a `-`.
8. Try the files of the draft: the app on each system, the launcher from a freshly prepared card. Then publish it.

## Files of a release

| File | |
|---|---|
| `mmce-game-patcher-VERSION.zip` | launcher, app for Python, short instructions, licences |
| `mmce-launcher.exe` | the game menu; becomes `BOOT.EXE` on the card |
| `mmce-companion.pyz` | the app, for Python 3.9 or newer |
| `sd2psXtd-Companion-VERSION-windows-setup.exe`, `-macos.dmg`, `-linux.deb` | the companion app, with the launcher and the boot cards inside |
| `mmce-sd-card-VERSION.zip` | for the top folder of the SD card: the launcher as `BOOT.EXE`, the boot cards |
| `mmce-companion-macos`, `-linux`, `-windows.exe` | legacy standalone companion builds |
| `mmce-game-patcher-core-VERSION.zip` | `loader.bin`, `PV2PAYLD.BIN`, `pv2_request.h`, for programs that embed the patcher |
| `SHA256SUMS` | |

A user's images keep working over a release. The patched data in them belongs to one build, so the first start of each game takes
longer again; mention that in the notes.
