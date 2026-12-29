# The check for modified consoles

Some games from about 1999 on look for a modchip and stop if they find one. This page tells how that check works, why it
matters to a patched game although nothing in the console is modified, and what the patcher does about it.

It is not LibCrypt. LibCrypt looks at the subchannel of European discs, and an image with its `.sbi` data passes it
([user guide](USER_GUIDE.md#making-images)).

## How the check works

A licensed disc carries four letters outside its data, in the lead-in at the inner edge: `SCEI` (Japan), `SCEA` (America) or `SCEE`
(Europe). They are in the wobble of the groove, which a CD writer does not copy. The drive reads them when a disc is put in, and
keeps the result.

An old modchip sends these letters to the drive all the time, wherever the head is. That gives it away:

1. The game moves the head to the middle of the disc, far from the lead-in.
2. It tells the drive to look for the letters there, and plays for some seconds.
3. It asks how often they were seen. A genuine drive has seen none, because there are none at that place. If there were any, something
   in the console makes them, and the game shows its stop screen.

So the check fires only on letters from *outside* the lead-in. An unmodified console with the original disc passes.

| Command | Answer | Moves the head |
|---|---|---|
| `GetID` (1Ah) | kind of disc, and the four letters. An error if there is no disc or the lid is open | no |
| `Test` 19h,04h | acknowledged; starts the search at the place where the head is, counters at zero | no, but it starts the motor |
| `Test` 19h,05h | two counters: strings begun, strings complete. Not the letters | no |
| `Setloc`, `SeekP`, `Play` | as usual | yes; they need a disc |

Source for the commands: [psx-spx, CDROM drive](https://psx-spx.consoledev.net/cdromdrive/), sections *GetID* and *19h,04h*, *19h,05h*. The
page has the lead-in, not the wobble. The three steps were read in Vandal Hearts II.

## Why it matters without a modchip

The patcher replaces Sony's CD library in the game. The check does not use that library, it writes to the controller's
registers (0x1f801800 to 0x1f801803) itself. So its commands go to the console's real drive, which is empty when a game runs from the
card. It does not find a modchip then. It waits for a drive that has nothing to read, and the game hangs.

For the patcher, a program with such code has a CD driver of its own, and it refuses all of those (`CUSTOM_CD`, see
[DESIGN.md](DESIGN.md#finding-libcd)). That is a precaution about unknown code, not a verdict about the console.

## European consoles

In most of these games the check first reads the region letter in the console's ROM (0xbfc7ff52), and ends at once if it is `E`,
before the first command. What counts is the console, not the game's region. There the patcher leaves the function as it is and
starts the game: `find_check` in `libcd_layout.c` recognises the function as a whole, by a sum over its 794 instructions.

## Which games

| Discs | | European console | other consoles |
|---|---|---|---|
| 42 | the check asks for the region first ([list](COMPATIBILITY.md#games-that-start-on-european-consoles-only)) | start | refused |
| 12 | *The Legend of Dragoon*: the same check, but its boot program unpacks the real one itself | refused | refused |
| 7 | *Alundra 2*, *Marvel vs. Capcom*, *The Misadventures of Tron Bonne*: the check does not ask for the region | refused | refused |
| | *Spyro the Dragon* (Japan, first edition): another form of the check | refused | refused |
| | *Spyro: Year of the Dragon* (USA, Rev 1, Greatest Hits): the check is in a part that is loaded later, where the patcher does not see it | runs | **hangs** at the dragon egg |

*Dino Crisis* (USA, first pressing) and the demo of *Resident Evil 3* start and stop in a check of their own.

There may be more like the last row of the table: all runs of the disc collection used a European BIOS, where the check ends by itself.

## What the patcher does, and what not

- It never changes or removes the check, and does not answer its `Test` commands.
- It does not tell a game a false region of the console.
- `GetID` **through Sony's library** is answered, like every command of the library: with "licensed disc" and the region
  that the name of the boot file stands for (`SCES`, `SLUS` …; `cd_disc_id` in `payload/libcd/disc_services.c`). It describes the
  mounted image. The check above does not get this answer, because it does not call the library.

This is a decision of the project, not a limit of the technique. A drive emulated in full would have to answer the test
commands as well. But they have one purpose only, to find out whether the disc and the console are genuine, and to answer them in the
drive's place is to get around a copy protection.

## With the original disc in the drive

Then the check has a real drive to ask, and can run unchanged, while the game's data comes from the card.

State of 2026-12-29: *Spyro: Year of the Dragon* Rev 1 was tried this way in PCSX-Redux with a BIOS of an SCPH-101. With an empty drive it hung,
with the disc in the drive it went on to the title and the demos. **That says little about a console**: the emulator has no counters for the two `Test`
commands, so it shows only that the check goes on when there is a disc. Nobody has tried it on a console yet.

## Open

1. Try it on a console: the original disc in the drive, the lid closed, the game started from the card.
2. Find the check in parts that are loaded later, and stop with a message instead of a hang.
3. Run the collection with an American BIOS and without input, to find other games like *Spyro* Rev 1.
4. If 1 works: let the refused games start on other consoles with the message "Insert the original disc". To be solved for
   that: the resident and the check must not use the drive's registers at the same time (the resident plays sound through the CD controller).
