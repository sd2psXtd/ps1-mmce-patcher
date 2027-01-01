# Compatibility

As of version 0.9.0. The patcher has no list of games: it takes a game if it finds Sony's CD library in it, understands how the
game uses it, and finds room for its own code.

## Figures

3695 discs were examined (USA, Europe, and some from Asia; demo and magazine discs included). Only their programs were
looked at here, with the patcher's own analysis:

| Boot program | Discs |
|---|---|
| can be patched, with everything | 3126 |
| can be patched, without the parts that keep the sound of films whole when the console is too slow for them | 211 |
| can be patched, but loads a little more slowly | 78 |
| can be patched, but without the sound of the disc (films, music), as there is too little room | 44, list below |
| packed, or only a loader for the real program | 110; the companion app unpacks most of them, see below |
| Sony's check for modified consoles, region read first (now bypassed on other consoles) | 43, see below |
| Sony's check for modified consoles, direct start | 7, patch verified by static analysis |
| The Legend of Dragoon, unpacked on the computer | 12, verified through image preparation and static analysis |
| refused | 64, most of them cheat and magazine discs |

Of the other programs on these discs (levels, films, bonus games) 5974 can be patched, 653 do not use the CD library,
and 62 are refused.

"Can be patched" is not "played through". Some 3550 discs ran for about a minute in an emulator, with random input, next to
the unpatched disc. On a real console the following were tried, some for minutes, some for an evening:

> ATV: Quad Power Racing, Ape Escape (demo), Breath of Fire III, Cheesy, Devil Dice, London Racer II, Mega Man Legends, NBA Live 96,
> Nectaris: Military Madness, Need for Speed III, Pandemonium!, Rollcage, Rosco McQueen, Spyro the Dragon, Spyro: Year of the
> Dragon, Street Fighter EX2 Plus, Strider, Syphon Filter 2 (with its disc change), Test Drive 4, Tomba! 2, Vagrant Story, Vandal Hearts II,
> Wipeout, Wizardry: Llylgamyn Saga

Please report how others do, see [Reporting a fault](TROUBLESHOOTING.md#reporting-a-fault).

## Games that are refused

They stop with `UNSUPPORTED LIBCD USE`, `BOOT EXE LAYOUT UNSUPPORTED` or `NO LIBCD CALLS`, mostly because a part of the game drives the CD
controller itself.

> Area 51, Baby Universe, Beyond the Beyond, Geom Cube,
> Motor Toon Grand Prix (USA) and 2 (Europe), Myst, Power Play: Sports Trivia,
> Spyro the Dragon (Japan, first edition)

Cheat discs, swap discs and screen savers talk to the drive to change the disc. They are refused too.

## Games with Sony's check for modified consoles

The following games read the console region before testing the drive. The launcher leaves the European path unchanged
and selects that same path on other consoles by replacing the region load. See [how it works](MODCHIP_CHECK.md).

> Arc the Lad III, Ballistic, Capcom vs. SNK Pro, Chase the Express (Japan), Crash Bandicoot Racing (Japan), Crash Bash, The Emperor's New Groove,
> Grind Session, International Track & Field 2 / 2000, MLB 2002 to 2005, NCAA Final Four 2001, NCAA GameBreaker 2001, NFL GameDay 2001 to 2005,
> NHL Blades of Steel 2000, PoPoLoCrois Monogatari II, Street Fighter EX2 Plus, Tomba! 2 (USA), Vandal Hearts II, Wild Arms 2

Alundra 2, Marvel vs. Capcom and The Misadventures of Tron Bonne start the drive check directly. The patcher now
selects the completed state on every console. All seven disc versions passed static analysis. The American versions of all three
were played on a European console with an empty drive on 2026-12-30 (first mission, fights, first dungeon). Of the games that read
the region first, Crash Bash (USA) ran there as well, which only shows the European path: consoles of other regions are not tried yet.

## Games without the sound of the disc

Their programs leave too little room. They run, and sound effects are there, but films and music from the disc are silent:

> Attack of the Saucerman, Beatmania (Europe), Dead or Alive, Deception III, Demolition Racer, Destruction Derby Raw, Digimon Rumble Arena, Dinosaur,
> Kagero: Deception II, Metal Gear Solid: VR Missions and the VR disc of Integral, Monster Rancher (Europe), Monster Rancher 2, Monster Rancher Battle Card:
> Episode II, PlayStation Picks, R/C Stunt Copter, Red Asphalt / Rock & Roll Racing 2, Ridge Racer (USA), Ridge Racer Revolution (Europe), SimCity 2000,
> Spec Ops: Airborne Commando, Wizardry (both Japanese collections), Zoboomafoo

These read slowly as well: Attack of the Saucerman, Destruction Derby Raw, Digimon Rumble Arena, Monster Rancher (Europe), Monster Rancher 2, Monster Rancher Battle Card:
Episode II, PlayStation Picks, Ridge Racer (USA), Ridge Racer Revolution (Europe). And, with sound: Action Man: Destruction X.

## Programs that start others in their own way

- **The Legend of Dragoon** needs images made or refreshed with the current companion or `mmce_disc.py`. All 12 discs passed image preparation with the Python tool. Disc 1 (USA) was played on a
  console up to its first scenes; the other discs and disc changes are not tried yet.
- **Packed boot programs** (Gran Turismo, Lunar, Rollcage, NBA Live 96 and others) work if the image was made, or brought up to date, by
  the current app or `mmce_disc.py`: it unpacks them on the computer.
- **Programs that unpack others and start them** with the BIOS call `Exec` work if the image was made, or brought up to date, by the current
  app: it finds these programs on the computer. Seen running in the emulator, next to the unpatched game: Ace Combat 3, Asterix & Obelix Take
  on Caesar, Destruction Derby Raw, Disney's Donald Duck, Jonah Lomu Rugby, The Mission, Porsche Challenge (Europe), Rayman Rush, Spider,
  Time Commando, Trash It, UEFA Challenge, V.I.P., WWF SmackDown! 1 and 2. On a console, in their levels: Rayman 2, Spider and V.I.P.
  (2026-12-30, American versions). Their first start takes several minutes, because each of up to 61 programs is prepared; later starts do not.
- **Not found this way**, so the game stops after its first screens: Moto Racer World Tour, Rollcage (demo), Rollcage Stage II, and the demos of the
  "Powerline" menu on McDonald's Demo 03 (Europe). The Rayman 2 demo on Play Zone 24 (Germany) goes black after its logos, the reason is not known.
- **Not known:** Sydney 2000, The Jungle Book Groove Party, Destruction Derby Raw (demo). In the emulator the unpatched discs do not get far either.

## Known faults

| Game | |
|---|---|
| NBA Fastbreak '98 | its films bring a packed CD library of their own, which the patcher does not see: the game stops there |
| Gekido (Europe) | its copy protection asks the drive for its position and gets no answer it accepts: stops at a black screen |
| Devil Dice | short gaps in the sound of the film: the game keeps the interrupts off for too long |
| Spyro: Year of the Dragon (USA, second pressing "Rev 1", Greatest Hits) | on American and Japanese consoles it stops at the dragon egg in front of the title: Sony's check for modified consoles is in a part of the game that the patcher does not see, and waits for the disc drive, which is empty. The first American pressing has no such stop. European consoles run both |
| Raiden Project (Europe) | stops |
| Kingsley's Adventure | reads the disc in a way of its own: stops |
| Codemasters Demo Disk (Europe) | the demo of Micro Maniacs stops; the full game runs |
| Striker Pro 2000 | the films are left out |
| Riven, some compilations | discs of the set cannot be changed, see [Games on several discs](MULTI_DISC.md#results) |

## Several discs, copy checks

- 102 of 124 sets that were tried can be used with a playlist.
- European games with LibCrypt need their `.sbi` file, see [the user guide](USER_GUIDE.md#making-images).
