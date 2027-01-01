# Changelog

Versions follow [Semantic Versioning](https://semver.org/). Until 1.0.0 the interface for programs that embed the patcher
(`launcher/pv2_request.h`) may change.

## 0.9.0 (unreleased)

First release with the game menu and the companion app.

### MMCE Launcher (new)

- All games of the card in one list with covers; favourites, games started last, folders.
- Games on several discs as one entry, playlists, a disc queue.
- Memory card manager for both slots, with files on the SD card.
- Starts the last game by itself, if you want that. NTSC and PAL.
- A game's start shows a bar, the percentage and what is being done; with *Debug* on, the messages of the patcher.
- Looks as you like it: eight sets of colours, backgrounds (moving shapes, stars, the cover of the game, your own pictures), two sizes
  of text and of covers.
- Measures how fast the link to the card may be, and reads back what it writes.
- *Prepare*: does the long first start of a game beforehand, for one game or for all.
- Carries a checksum, so that a boot card (ps1-mmce-boot 1.1.0) loads it in four seconds instead of 24 and notices a damaged copy.
- *Link test* and a *Careful* link speed, for all games or for one, if a wireless receiver does not cope with the fast speeds.

### sd2psXtd Companion (new)

- A desktop app for macOS, Windows and Linux that needs no Python. The Python app stays for The Legend of Dragoon and other systems.
- Sends a program to a PlayStation over DevLink.
- Makes `.mmcd` images from CUE/BIN, BIN, ISO, zip and CHD, with the `.sbi` or `.lsd` file beside them; warns if a disc looks as if
  that file is missing.
- Tells which games are known not to work.
- On Windows it reaches all drives, shows a card by its name, and waits for virus scanners.
- Names with accents and umlauts, also in CUE sheets of any encoding.
- Covers, titles, playlists, background pictures for the launcher; brings images of older versions up to date.
- Prepares games for the console: their first start is as short as every other.
- Installs the launcher and sees which version is on the card, to offer an update.
- Installs boot cards (ps1-mmce-boot), so that the console starts the launcher without a boot disc or cartridge.

### Patcher

- Programs with little room: the patcher's code is spread over the free places before parts of it are left out.
- Every change to a program's own code is checked in one plan before the first one is written.
- A disc whose table of changed sectors would contradict itself gets a complete copy of its programs instead.
- **Speed:** reads in bursts without an acknowledge for each byte, up to 1270 KiB/s on a console with a wireless controller and 750 with a
  wired one (137 before). The rate is measured at each start and follows the bus during the game.
- **Loading** in the background of a waiting program loses no time any more: Need for Speed III, Rayman 2 and others were at half the drive's speed.
- A slow moment of the SD card does not make the link slower any more.
- Games that stand still while they load get two sectors with each request: 7 to 8 % shorter loads in Vanishing Point, little or nothing in others.
- **Sound of the disc:** films, XA music and audio tracks are played by the console's CD controller.
- **Films** keep their sound if the console is too slow for all pictures, and the pictures come evenly: the intro of Need for Speed III shows
  15 a second (8 in earlier builds).
- The sound of films is whole again: the CD controller lost bytes if the program had set the bus to its fastest (Need for Speed III), and
  the gaps that are left are fewer.
- Consoles with both video clocks: the sound of films ran by the wrong one in 60 Hz games, and in some starts of 50 Hz games.
- Films are not torn any more: the game sees its vertical blank before the patcher reads. Wipeout's intro also shows more pictures, 21 a second instead of 18.
- Wipeout's menu music has no holes any more.
- Music and speech that depend on the drive's error bit play again (Spyro 2).
- Each transfer to the card begins at the rate controllers use, for wireless receivers that lost their controller during games. Not confirmed yet.
- Music from the disc does not delay the picture any more: parts of the character screen of Street Fighter EX2 Plus flickered.
- The picture of some films does not stand still any more (Breath of Fire III, Wipeout).
- **Games on several discs:** playlists (`.m3u`); opening and closing the lid puts in the next disc.
- **Programs:** all programs of a disc are patched, up to 64, including those in archive files, without a header, or packed. They may start and
  return to one another through LoadExec, Load, Exec or their own loaders.
- **Games that unpack their programs themselves** and start them with the BIOS call Exec: Ace Combat 3, Destruction Derby Raw, Disney's Donald Duck,
  Jonah Lomu Rugby, The Mission, Porsche Challenge, Rayman Rush, Spider, Time Commando, Trash It, UEFA Challenge, V.I.P., WWF SmackDown! 1 and 2.
  Use *Bring older images up to date* for existing images of these and of Asterix & Obelix Take on Caesar.
- All retail BIOS versions are known now, those of the last SCPH-102 and SCPH-1002 too: games had less room for the patcher's code there.
- **The Legend of Dragoon** now unpacks during image preparation. Use *Bring older images up to date* for existing discs.
- **Sony's check for modified consoles** now takes its European branch on other consoles too. For the direct check in
  Alundra 2, Marvel vs. Capcom and The Misadventures of Tron Bonne, the launcher selects the completed state on all consoles.
  The three games (USA) were played on a European console; the other form is not tried on consoles of other regions yet.
- Games with very many programs (Rayman 2, V.I.P.) stopped with "PACK CLOSE FAILED" at the end of their first start on a console:
  the card needs more than a second for the checksum of all of them.
- Marvel vs. Capcom crashed at its first fight: a part of Sony's library that only its start needs, and that the game loads over later,
  is no room for the patcher's code any more.
- Large programs, programs with their stack or data in the kernel's memory, and those with checksums over themselves.
- **Saving** while music plays: reads do not get in the way of the BIOS's memory card functions any more (Need for Speed III).
- Many games' own ways to use the library, see [How the patcher works](docs/DESIGN.md). Among those that stopped in earlier builds and run now: 2002 FIFA World Cup,
  All Star Racing 2, All Star Tennis '99, Arc the Lad, Asterix & Obelix Take on Caesar, Beast Wars: Transmetals, Car and Driver Presents: Grand Tour Racing '98, Casper, Darkstalkers 3, The Grinch, Hello Kitty's Cube Frenzy, Hot Shots Golf,
  Kensei, Koudelka, Le Mans 24 Hours, Men in Black: Crashdown, NBA Shoot Out, NFL GameDay (Europe), Novastorm, Resident Evil 2 Dual Shock, Rise 2, Risk (Europe), Silent Hill (USA), Sitting Ducks, Skullmonkeys,
  Sol Divide, Star Wars Episode I, Tactics Ogre, Test Drive 6, The Hive, TNN Motorsports HardCore TR, TOCA World Touring Cars, Total Drivin, Truck Racing, WCW Backstage Assault,
  Wing Commander IV, X2: No Relief, The X-Files.
- Images of the following games must be made again, or brought up to date with the app: Actua Ice Hockey, Dexter's Laboratory, Le Mans 24 Hours, Silent Hill (USA),
  Star Wars Episode I: Jedi Power Battles, Test Drive Le Mans, TNN Motorsports HardCore TR, Total Drivin.
- More room for the resident in nearly every game: it also uses the texts and tables that Sony's CD library leaves behind.
- Films of programs that unpack them without Sony's library keep the pace of a drive (Votoms Gaiden, Phix).
- Needs ps1-mmce 1.1.0. The build needs LLVM 23.

## Before

Development versions without a number: only the patcher, embedded in the MMCE Suite.
