# User guide

## The card

Games need a memory card with MMCE whose firmware has the *disc commands*. They are new in the sd2psXtd firmware:

| Firmware | What works |
|---|---|
| without disc commands | nothing: the patcher stops with `MMCE FIRMWARE HAS NO DISC IMAGE SUPPORT` |
| disc commands without bursts | games run, but load slowly, and films are slower than from a disc |
| disc revision 8 | everything but audio tracks |
| disc revision 9 or newer | everything |

The card can be in either slot. The other slot is free for an ordinary memory card.

## Setting up

1. Open **sd2psXtd Companion**. The Tauri desktop app uses your operating system’s webview and runs without Python.
   The legacy `mmce-companion.pyz` opens in a browser and needs Python 3.9 or newer.

2. Choose the SD card. An SD card that stays in the memory card device can be used through the device's USB mass storage mode.
3. *SD card* → *Install the launcher* writes `BOOT.EXE` into the top folder. Boot discs and boot cartridges for these cards
   start that file. A program that was there stays as `BOOT-OLD.EXE`. The app sees which version of the launcher is on the
   card and offers an update when it comes with a newer one.
4. Without a boot disc or cartridge: *SD card* → *Boot card*, choose your console, *Install the boot card*. This is a memory card
   image with [FreePSXBoot](https://github.com/brad-lin/FreePSXBoot) that starts `BOOT.EXE`; it becomes a new channel of the
   device's boot card, and boot cards that are there stay. Then put the device into slot 1, turn on *Autoboot* in its PS1
   settings, choose the channel, start the console with the lid open and open the memory card manager.
   A boot card from before 2027 loads the launcher slowly (24 seconds). Install it again for the same console: it takes the
   place of the old one, which stays as `BootCard-…-OLD.mcd`.

Instead of installing it you can put `mmce-launcher.exe` anywhere on the card and start it from the MMCE Suite. The Suite
can also start a `.mmcd` or `.m3u` file by itself.

## Making images

*Add games* → *Choose source folder* → select discs → *Import to SD card*. The app takes:

- CUE sheets with their BIN files, single BIN files, ISO,
- zip archives with one of these,
- CHD, if `chdman` (part of MAME) is installed, or lies in the folder of the app (Windows: `chdman.exe` from the MAME download).

The files on the computer stay as they are. Discs of one game get a playlist. Without the app:

```sh
python3 ps1-mmce/tools/mmce_disc.py pack "Game (USA).cue" "Game (USA).mmcd"
```

For a few games making an image takes longer: some programs unpack themselves on the console, and the app runs them on a model of
the console to get at the program inside. That is a few seconds with the desktop app and up to five minutes with the Python tools.

**The Legend of Dragoon** needs the Python tools (`mmce-companion.pyz` or `mmce_disc.py`): the desktop app makes an image of it
that does not start. It leaves images from the Python tools as they are, see [what it leaves out](MODCHIP_CHECK.md#what-the-rust-app-leaves-out).

The app says so if a game is known not to work, or not fully (see [Compatibility](COMPATIBILITY.md)). Inside archives and CHD
images it only sees that when the image is made.

**Subchannel files (`.sbi`, `.lsd`).** Many European games of 1998 and later check the disc's subchannel (LibCrypt). A CUE/BIN
image does not have that data. Put the `.sbi` or `.lsd` file with the same name beside the image before you make the `.mmcd`; the
app takes it along. It warns if a disc looks as if it needs one. Without it such a game stops or behaves oddly, mostly some
time after the start.

**Images of an older version** may lack the list of programs, or a part of it. The app finds them and adds it: *Library* → *Bring older
images up to date*.

**Prepare them for the console** (beside the import button, and *Prepare N games for your console* on the *Library* page) lets the app do
what the console otherwise does at a game's first start; see [Starting a game](#starting-a-game). It takes about a second for most games. The app has to
know your console for that: start the launcher on it once with this card, it leaves a note there. The launcher on the card and the app
must be of the same version.

**Covers** are optional: *Get missing covers*, or drop a picture on a game. For this the serial number of a game
(`SLUS-00594`) goes to the address in *SD card* → *Cover downloads*, and only when you ask for it.

## Run a PS-X EXE over DevLink

1. Set the adapter to USB DevLink mode for PS1, connect it to the computer, and start the PS1 DevLink loader on the console.
2. Open **DevLink** in the desktop companion. Choose the adapter, using **Refresh** if you just connected it.
3. Choose a PS-X EXE and click **Send and run**. The tab reports when the console loader accepts the launch.

## The menu

| Button | |
|---|---|
| Up, down | choose |
| Left, right | a page up or down |
| L1, R1 | Games, Favourites, Recent, Folders, Cards, Settings |
| L2, R2 | the letter before, the next letter |
| Cross | start, open |
| Square | favourite; in *Folders*: put in the disc queue |
| Triangle | menu: start, favourite, [link speed](#a-controller-that-loses-its-way), [prepare](#preparing-games), show in its folder |
| Circle | back |
| START | the last game; in *Folders*: start the disc queue |
| SELECT | in *Folders*: empty the disc queue |

The list is there at once after the start; a search in the background finds what is new. Programs (`.exe`) start too.

**Settings:** Up and down choose, left and right change. Everything is kept on the card.

| | |
|---|---|
| Colours | Black, Grey, Blue, Green, Amber, Console, Winter, Midnight |
| Background | Plain, Gradient, Shapes, Stars, the cover of the chosen game, or [your own pictures](#your-own-background) |
| Background brightness | Dark, Medium, Bright; Full dims a picture only behind the lists |
| Text size | Normal: 16 games on the screen; Large: 11 |
| Covers | Off, Small in the corner of the list, Large beside a narrower list |
| First page | the page the menu begins with |
| Start the last game | off, or after 3, 5 or 10 seconds without a button |
| Debug | Off: a game's start shows a bar; On: everything the patcher does, as text |
| Video | NTSC or PAL for the menu; games choose for themselves |
| Games card | the slot of the card with the games |
| Link speed | Automatic, or [Careful](#a-controller-that-loses-its-way) for all games |
| Link test | how fast the card can be read, and whether the controllers keep up |
| Prepare games | [makes the first start of games short](#preparing-games) |
| Search for games again | reads the whole card anew |

Beside the slot is the speed of the link that the menu measured: about 850 kHz with a
wired controller, 2800 kHz and more without. Files that the menu writes are read back and compared.

![The settings](images/settings.png)

### Your own background

In the companion app: *SD card*, *Add a picture* under *Backgrounds for the launcher*. It fits the picture to the screen and puts it into
`MMCE-LAUNCHER/BACKGROUNDS` on the card, as many as you like. Then choose it in the launcher under *Settings*, *Background*.

### Memory cards

**Cards** looks after memory cards in both slots: copy, move, delete, bring deleted saves back, format, change the virtual card,
keep saves (`.mcs`) and whole cards (`.mcd`) as files on the SD card and put them back. Left and right change the
memory card, Cross is for the chosen save, Triangle for the whole card. Everything written is read back.

![The memory cards](images/cards.png)

## Starting a game

The screen shows how far the start is and what is being done. Then the game starts. If the patcher has to stop, the reason
appears as text. With *Settings*, *Debug* on, everything it does and all its warnings appear as text; switch it on if a game does not
run as it should.

![A game starts](images/start.png)

- **The first start takes longer.** Every program on the disc is examined and patched. That takes 5 to 30 seconds for most games
  and up to a few minutes for discs with very many programs. **Do not switch off meanwhile**; if it happens, the next start does
  it again. Nothing breaks.
- **Later starts** take a few seconds.
- **After an update** of the launcher, the first start of each game takes longer again. Each time that leaves some unused space
  in the image; `mmce_disc.py compact GAME.mmcd` gives it back.
- With Debug on, a line in the summary such as `NO ROOM FOR ...` means that the game runs without that part. See
  [Troubleshooting](TROUBLESHOOTING.md).

### Preparing games

The long first start can be done beforehand, for one game (Triangle, *Prepare*) or for many (*Settings*, *Prepare games*: all, or the
favourites). The console does one after the other, 10 to 30 seconds for most, and starts the launcher again in between; hold a button when the list
appears to stop it.
Games that are ready already are left out. At the end the launcher says which games cannot be prepared, and why. If the console is switched off
meanwhile, the launcher asks at its next start whether to go on.

For this the launcher has to be the card's `BOOT.EXE`. The companion app does the same in a fraction of the time.

### A controller that loses its way

Controllers and memory cards share their lines. Some receivers of wireless controllers do not cope with the fast speeds of the card: the
controller disconnects, or vibrates again and again, while a game loads. *Settings*, *Link test* reads a game at each speed that works, asks the
controllers in between, and counts the answers that are missing. If they are missing at the fast speeds only, choose *Link speed*: *Careful*,
in the settings for all games or in the menu (Triangle) of one. Reading is then at most 490 KiB/s, still more than the 300 of a
disc drive.

![The link test](images/link-test.png)

### Speed

The patcher measures the bus at each start. With a wireless adapter in the controller port, a card can deliver up to
about 1270 KiB/s, with a wired controller about 750, because it shares the lines and makes them slower. A disc drive has 300.
Games get less than that, for they work in between. If a controller is plugged in during a game, the rate goes down by itself.

**Saving** goes to the memory card in the console, as with a disc. An MMCE card changes to the game's own virtual card if it is
set up to do so.

## Games on several discs

Put the images into one folder. The app writes the playlist, `Game.m3u`; you can also write it yourself, one image per line,
disc 1 first:

```
Game (Disc 1).mmcd
Game (Disc 2).mmcd
```

The menu shows the game as one entry and starts it with the first disc. When the game asks for another disc, **open the
console's lid, wait a second, close it.** That puts in the next disc, and after the last one the first again.

*Disc queue:* Square in *Folders* puts discs in a row, START starts them. That is a playlist without the file.

## What is written to the SD card

- `MMCE-LAUNCHER/`: the list of games, settings, a note about the console, background pictures, saves you kept as files,
- `PV2PAYLD.BIN` in the top folder: part of the patcher; it is replaced when it does not fit the launcher,
- playlists beside games on several discs,
- in each image: what the patcher found and the patched sectors. The game's own sectors are never changed.

[Files](FILES.md) describes the formats.
