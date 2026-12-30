# MMCE Game Patcher

Starts unmodified PlayStation games from the SD card of an MMCE memory card (sd2psx and relatives). The console's disc
drive is not used.

It consists of three programs:

| | What it is | File in a release |
|---|---|---|
| **MMCE Launcher** | the game menu on the console, with the patcher inside | `mmce-launcher.exe` |
| **MMCE Companion** | an app for macOS, Windows and Linux: makes the disc images, finds covers, prepares the card | `mmce-companion.pyz`, or one program without Python for each system |
| **The patcher** | finds Sony's CD library in a game and replaces it, in RAM only, with code that reads from the card | part of the launcher; also in the [MMCE Suite](https://github.com/sd2psXtd/ps1-mmce-suite) |

Games are single files (`.mmcd`), made from your own discs' images (CUE/BIN, ISO, zip or CHD). Films, the sound of the
disc, audio tracks, saving, and games on several discs work. Controllers may be wired or wireless: the patcher measures
what the bus takes at every start and uses the fastest rate that is reliable.

![The launcher's list of games](docs/images/launcher.png)

*The launcher, and the app on the computer, with made-up games:*

![The companion app](docs/images/companion.png)

## What you need

- A PlayStation that can start a program from the card or a cartridge. The card's `BOOT.EXE` is enough if something on
  the console starts it: a boot disc, a boot cartridge, or the MMCE Suite.
- An MMCE card whose firmware has the **disc commands**, see [the user guide](docs/USER_GUIDE.md#the-card).
- Your own games as disc images.

## Quick start

1. Start `mmce-companion`. It opens a page in your browser.
2. Choose the SD card, then *Card* → *Install the launcher*.
3. *Add games* → choose the folder with your disc images → *Make images*.
4. Put the card into the console and start `BOOT.EXE`.

The first start of a game takes longer than the later ones: the patcher looks through every program on the disc and keeps
what it found in the image.

## Does my game work?

Of 3688 discs that were examined (USA, Europe, and some from Asia), the patcher takes the boot program of about 3500; see
[Compatibility](docs/COMPATIBILITY.md) for what that means, for the games it refuses and for known faults. A game it cannot
handle stops with a message. It never runs half patched.

## Documentation

| | |
|---|---|
| [User guide](docs/USER_GUIDE.md) | card, images, menu, several discs, memory cards |
| [Troubleshooting](docs/TROUBLESHOOTING.md) | messages on the screen and what to do |
| [Compatibility](docs/COMPATIBILITY.md) | tested games, refused games, known faults |
| [How the patcher works](docs/DESIGN.md) | for changes to `launcher/` and `payload/` |
| [What games taught us](docs/GAME_NOTES.md) | the games and measurements behind the rules in the code |
| [Games on several discs](docs/MULTI_DISC.md) | how the disc change works |
| [The check for modified consoles](docs/MODCHIP_CHECK.md) | how the patcher stops Sony's check from waiting for the drive |
| [Files](docs/FILES.md) | what lies on the card and in an image |
| [Development](docs/DEVELOPMENT.md) | layout, build, tests |
| [Releasing](docs/RELEASING.md) | order of the projects, checklist |
| [Changelog](CHANGELOG.md) | |

## Building

Needs Docker, and the projects [ps1-mmce](https://github.com/sd2psXtd/ps1-mmce) and
[ps1-exe-loader](https://github.com/sd2psXtd/ps1-exe-loader) checked out beside this one:

```sh
./build.sh          # everything, with its tests
./build.sh dist     # the files of a release, in build/dist
```

[Development](docs/DEVELOPMENT.md) tells how to build without Docker.

## No game data

This repository contains no game files, no BIOS and no code from Sony's library. The library is recognised by hashes, see
[Development](docs/DEVELOPMENT.md#signatures). The covers that the companion app can get belong to their publishers.

## Licence

MIT, see [LICENSE](LICENSE). The launcher's fonts are unscii by Viznut (public domain) and Spleen by
Frederic Cambus (BSD 2-Clause, `menu/assets/spleen-LICENSE.txt`), the companion app's is Barlow by Jeremy Tribby (SIL Open Font License,
`menu/assets/OFL.txt`).

*PlayStation is a trademark of Sony Interactive Entertainment. This project has nothing to do with Sony.*
