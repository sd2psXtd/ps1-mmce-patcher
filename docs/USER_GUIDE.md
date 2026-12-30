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

1. Start the companion app.
   - The program for your system (`mmce-companion-macos` for Apple silicon, `-windows.exe`, `-linux`) needs nothing else. It is
     not signed, so macOS and Windows ask before they start it the first time. Windows 10 or newer: *More info*, *Run anyway*. If a
     virus scanner does not let it through, use the next one.
   - `python3 mmce-companion.pyz` does the same with Python 3.9 or newer (on Windows: `py mmce-companion.pyz`).

   It opens a page in your browser. The page comes from your own computer, and nothing is sent anywhere (one
   exception: covers, see below).
2. Choose the SD card. An SD card that stays in the memory card device can be used through the device's USB mass storage mode.
3. *Card* → *Install the launcher* writes `BOOT.EXE` into the top folder. Boot discs and boot cartridges for these cards
   start that file. A program that was there stays as `BOOT-OLD.EXE`.

Instead of installing it you can put `mmce-launcher.exe` anywhere on the card and start it from the MMCE Suite. The Suite
can also start a `.mmcd` or `.m3u` file by itself.

## Making images

*Add games* → choose a folder → select → *Make images*. The app takes:

- CUE sheets with their BIN files, single BIN files, ISO,
- zip archives with one of these,
- CHD, if `chdman` (part of MAME) is installed, or lies in the folder of the app (Windows: `chdman.exe` from the MAME download).

The files on the computer stay as they are. Discs of one game get a playlist. Without the app:

```sh
python3 ps1-mmce/tools/mmce_disc.py pack "Game (USA).cue" "Game (USA).mmcd"
```

**Making an image can take minutes** for a few games: some programs unpack themselves on the console, and the tool runs them
on a model of the console to get at the program inside.

The app says so if a game is known not to work, or not fully (see [Compatibility](COMPATIBILITY.md)). Inside archives and CHD
images it only sees that when the image is made.

**Subchannel files (`.sbi`, `.lsd`).** Many European games of 1998 and later check the disc's subchannel (LibCrypt). A CUE/BIN
image does not have that data. Put the `.sbi` or `.lsd` file with the same name beside the image before you make the `.mmcd`; the
app takes it along. It warns if a disc looks as if it needs one. Without it such a game stops or behaves oddly, mostly some
time after the start.

**Images of an older version** may lack the list of programs. The app finds them and adds it: *Games* → *Bring older images up
to date*. For **The Legend of Dragoon**, refresh all four discs even if an earlier app already listed their programs. The updated app recognises images missing the unpacked game.

**Covers** are optional: *Get missing covers*, or drop a picture on a game. For this the serial number of a game
(`SLUS-00594`) goes to the address in *Card* → *Covers from the internet*, and only when you ask for it.

## The menu

| Button | |
|---|---|
| Up, down | choose |
| Left, right | a page up or down |
| L1, R1 | Games, Favourites, Recent, Folders, Cards, Settings |
| L2, R2 | the letter before, the next letter |
| Cross | start, open |
| Square | favourite; in *Folders*: put in the disc queue |
| Triangle | menu |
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
| Search for games again | reads the whole card anew |

Beside the slot is the speed of the link that the menu measured: about 850 kHz with a
wired controller, 2800 kHz and more without. Files that the menu writes are read back and compared.

![The settings](images/settings.png)

### Your own background

In the companion app: *Card*, *Add a picture* under *Backgrounds for the launcher*. It fits the picture to the screen and puts it into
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

**Speed.** The patcher measures the bus at each start. With a wireless adapter in the controller port, a card can deliver up to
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

- `MMCE-LAUNCHER/`: the list of games, settings, background pictures, saves you kept as files,
- `PV2PAYLD.BIN` in the top folder: part of the patcher; it is replaced when it does not fit the launcher,
- playlists beside games on several discs,
- in each image: what the patcher found and the patched sectors. The game's own sectors are never changed.

[Files](FILES.md) describes the formats.
