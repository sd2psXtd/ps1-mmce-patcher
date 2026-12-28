# Troubleshooting

## The patcher stops

It shows `STOPPED - NO PATCH APPLIED / NOT STARTED` and the reason in the last line. Switch the console off and on again
afterwards.

| Last line | Meaning | What to do |
|---|---|---|
| `MMCE FIRMWARE HAS NO DISC IMAGE SUPPORT` | the card's firmware has no disc commands | update the firmware, see [the user guide](USER_GUIDE.md#the-card) |
| `MMCE FIRMWARE HAS NO PLAYLISTS (.M3U)` | the same for games on several discs | update the firmware, or start the image of a single disc |
| `MODULES NEED A PACK: MMCE FIRMWARE WITHOUT BLOB VIEWS` | the firmware is too old for games with several programs | update the firmware |
| `NOT A .MMCD IMAGE OR UNSUPPORTED VERSION` | the file is damaged, or not made by `mmce_disc.py` or the app | copy it again or make it again |
| `UNSUPPORTED LIBCD USE`, `BOOT EXE LAYOUT UNSUPPORTED` | the game uses the drive in a way the patcher does not know | the game does not run, see [Compatibility](COMPATIBILITY.md) |
| `NO ROOM FOR RESIDENT`, `NO ROOM TO START THE BOOT EXE` | the game leaves no memory for the patcher's code | the game does not run |
| `NO .MMCD AT EITHER MMCE ROOT`, `MULTIPLE IMAGES - NAME ONE GAME.MMCD` | the patcher was started without a menu | start the game from the menu |
| `PV2PAYLD.BIN NOT FOUND AT CARD ROOT`, `PV2PAYLD.BIN IS FROM ANOTHER BUILD` | the patcher's second file is missing or does not fit | start the game from the menu, which writes the file |
| `PACK ... FAILED`, `PATCHED SECTORS REFUSED BY THE MMCE` | writing into the image failed | check that the SD card has free space and is not write-protected; check it for errors on the computer |
| `EXE READ NOT REPRODUCIBLE - REFUSING`, `MMCE CALIBRATION FAILED`, `MMCE READ RECOVERY FAILED`, `... READ FAILED` | the card does not answer reliably | clean and reseat the card; try without other devices; try the other slot |

## The game starts, but something is missing

Some games leave less room than the patcher needs for all its parts. It then leaves out the least important ones, and says so
in the summary before the start. The launcher shows it only with *Settings*, *Debug* on.

| Message | Effect |
|---|---|
| `NO ROOM FOR VSYNC IDLE POLL`, `VSYNC WAIT AMBIGUOUS - NO IDLE POLL` | loading is slower |
| `NO ROOM FOR BURSTS: SLOW READS` | loading is a lot slower |
| `NO ROOM FOR THE SOUND OF THE DISC` | films and music from the disc are silent |
| `NO ROOM TO LEAVE OUT LATE FRAMES` | the sound of films may have gaps |
| `NO ROOM TO WAIT FOR THE MDEC` | films may show broken blocks |
| `NO ROOM FOR THE TIME OF CD AUDIO` | games that follow the position of an audio track may lose the beat |
| `MODULE REFUSED (READS WILL FAIL)`, `A PROGRAM ON THIS DISC CANNOT BE LOADED: NO ROOM` | one of the disc's programs could not be patched. The game stops when it wants to start it: a demo, a bonus game, sometimes the game itself |
| `LIBCRYPT CHECKS WILL FAIL: NO ROOM`, `SUBCHANNEL OVERRIDES IGNORED: ...` | the disc's copy check will not find its data |
| `A DISC OF THE PLAYLIST CANNOT BE USED` | the game starts, but not all its discs can be put in |
| `GAME ID NOT SENT` | the memory card does not change to the game's virtual card |

## Other things

**The first start takes minutes.** Discs with many programs (demo discs, some large games) need that once. It is also
needed again after an update of the launcher.

**The game stops or behaves oddly after a while, and it is a European one.** Many need the disc's subchannel data: put the `.sbi`
or `.lsd` file beside the disc image and make the `.mmcd` again.

**The game stops when it asks for another disc.** Start it from its playlist, not from a single image. Then open the lid, wait a
second and close it.

**The game went on with the wrong disc.** The lid was opened by accident: each opening and closing puts in the next disc. Open and
close it again until the right one is in.

**Everything is slow, or the sound has gaps.** Clean the contacts of the card. Try without a multitap or adapter, and with
the card in the other slot. A wired controller costs speed, some models more than others. *Settings* in the menu shows the speed that
the link takes: below 500 kHz something is wrong with the contacts.

**The console starts something else than the menu.** `BOOT.EXE` is only started by a boot disc or cartridge that knows it. Any
program that starts EXE files does as well.

**The menu does not show a game.** The name has to end in `.mmcd` or `.m3u`. *Settings* → *Search for games again*. Files in
`MMCE-LAUNCHER`, `MemoryCards` and folders that begin with a dot are left out.

**The app does not find the card.** Type or choose the path in the dialog. On Linux the card has to be mounted.

**The app cannot make images from CHD files.** It needs `chdman`, which is part of MAME (`brew install rom-tools`, `apt install
mame-tools`). On Windows, take `chdman.exe` from the [MAME download](https://www.mamedev.org/release.html) and put it into the folder of the app.

## Reporting a fault

Please tell:

- the game with its region and serial number, and how the image was made,
- the versions of the launcher (in *Settings*) and the card's firmware,
- slot, controllers and adapters in use,
- what the summary said before the game started (a photo), and what happened,
- whether the disc itself, or its CUE/BIN image in an emulator, does the same.

Do not attach game files, images, or `.mmcd` files.
