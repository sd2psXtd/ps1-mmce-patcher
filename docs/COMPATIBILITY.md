# Compatibility

As of version 0.9.0. The patcher has no list of games: it takes a game if it finds Sony's CD library in it, understands how the
game uses it, and finds room for its own code.

## Figures

3688 discs were examined (USA, Europe, and some from Asia; demo and magazine discs included). Only their programs were
looked at here, with the patcher's own analysis:

| Boot program | Discs |
|---|---|
| can be patched, with everything | 2838 |
| can be patched, without the parts that keep the sound of films whole when the console is too slow for them | 530 |
| can be patched, but loads more slowly | 30 |
| can be patched, but without the sound of the disc (films, music), as there is too little room | 48, list below |
| packed, or only a loader for the real program | 110; the companion app unpacks most of them, see below |
| starts on European consoles only | 42, see below |
| refused | 90, most of them cheat and magazine discs |

Of the other programs on these discs (levels, films, bonus games) 5974 can be patched, 653 do not use the CD library,
and 62 are refused.

"Can be patched" is not "played through". Some 800 discs ran for one to two minutes in an emulator, with random input, next to
the unpatched disc. On a real console the following were tried, some for minutes, some for an evening:

> ATV: Quad Power Racing, Ape Escape (demo), Breath of Fire III, Cheesy, Devil Dice, London Racer II, Mega Man Legends, NBA Live 96,
> Nectaris: Military Madness, Need for Speed III, Pandemonium!, Rollcage, Rosco McQueen, Spyro the Dragon, Spyro: Year of the
> Dragon, Street Fighter EX2 Plus, Strider, Syphon Filter 2 (with its disc change), Test Drive 4, Tomba! 2, Vagrant Story, Vandal Hearts II,
> Wipeout, Wizardry: Llylgamyn Saga

Please report how others do, see [Reporting a fault](TROUBLESHOOTING.md#reporting-a-fault).

## Games that are refused

They stop with `UNSUPPORTED LIBCD USE`, `BOOT EXE LAYOUT UNSUPPORTED` or `NO LIBCD CALLS`, mostly because a part of the game drives the CD
controller itself.

> Alundra 2, Arc the Lad, Area 51, Baby Universe, Beyond the Beyond, Geom Cube, Hot Shots Golf, The Legend of Dragoon, Marvel vs. Capcom,
> The Misadventures of Tron Bonne, Motor Toon Grand Prix (USA) and 2 (Europe), Myst, Power Play: Sports Trivia, Sol Divide,
> Spyro the Dragon (Japan, first edition)

Cheat discs, swap discs and screen savers talk to the drive to change the disc. They are refused too.

## Games that start on European consoles only

These have Sony's check for modified consoles, which asks the disc drive questions that only a drive can answer. On a European
console (its ROM says so, whatever the game's region) the check ends by itself before it asks anything, and the games run
unchanged. On American and Japanese consoles they are refused. The patcher does not work around the check.

> Arc the Lad III, Ballistic, Capcom vs. SNK Pro, Chase the Express (Japan), Crash Bandicoot Racing (Japan), Crash Bash, The Emperor's New Groove,
> Grind Session, International Track & Field 2 / 2000, MLB 2002 to 2004, NCAA Final Four 2001, NCAA GameBreaker 2001, NFL GameDay 2001 to 2005,
> NHL Blades of Steel 2000, PoPoLoCrois Monogatari II, Street Fighter EX2 Plus, Tomba! 2 (USA), Vandal Hearts II, Wild Arms 2

## Games without the sound of the disc

Their programs leave too little room. They run, and sound effects are there, but films and music from the disc are silent:

> Attack of the Saucerman, Beatmania (Europe), Deception III, Demolition Racer, Digimon Rumble Arena, Dinosaur, Kagero: Deception II, Metal Gear Solid (demos),
> Monster Rancher (Europe), Monster Rancher 2, R/C Stunt Copter, Red Asphalt, SimCity 2000, Spec Ops: Airborne Commando, Wizardry (both Japanese
> collections), Zoboomafoo

These read slowly as well: Dead or Alive, Demolition Racer (Europe), Destruction Derby Raw, Digimon Rumble Arena, Monster Rancher, Ridge Racer (USA), Ridge Racer
Revolution (Europe).

## Programs that start others in their own way

- **Packed boot programs** (Gran Turismo, Lunar, Rollcage, NBA Live 96 and others) work if the image was made, or brought up to date, by
  the current app or `mmce_disc.py`: it unpacks them on the computer.
- **A program that unpacks and starts the next one by itself** is not supported yet. The game stops at that point, mostly after its
  logos: Asterix & Obelix Take on Caesar, DD Raw, Disney's Donald Duck, Jonah Lomu Rugby, The Jungle Book Groove Party, Rayman 2, Rayman Rush,
  Rollcage Stage II, Spider, Sydney 2000, Trash It, V.I.P.

## Known faults

| Game | |
|---|---|
| Car and Driver, Le Mans 24 Hours | no room for the patcher's code in one of the programs |
| Darkstalkers 3 (USA) | stops after its film |
| NBA Fastbreak '98 | its films bring a packed CD library of their own, which the patcher does not see: the game stops there |
| Devil Dice | short gaps in the sound of the film: the game keeps the interrupts off for too long |
| Raiden Project (Europe) | stops |
| Striker Pro 2000 | the films are left out |
| Riven, some compilations | discs of the set cannot be changed, see [Games on several discs](MULTI_DISC.md#results) |

## Several discs, copy checks

- 102 of 124 sets that were tried can be used with a playlist.
- European games with LibCrypt need their `.sbi` file, see [the user guide](USER_GUIDE.md#making-images).
