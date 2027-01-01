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

For the patcher, a program with such code has a CD driver of its own. A check of the recognised form is left out of that
judgement (`find_check` in `libcd_layout.c`); any other use of the controller is still refused (`CUSTOM_CD`, see
[DESIGN.md](DESIGN.md#finding-libcd)).

## How the patcher deals with the check

The launcher recognises two versions. Both have a 767-instruction routine that drives the CD controller.
`find_check` in `libcd_layout.c` locates its state dispatch, then fingerprints the whole routine **and** its initialiser,
masking address fields that vary between builds. Only the matched drive routine is exempt from the custom driver check.
A region read alone is insufficient.

- **Region first (794 instructions).** The initialiser reads the console ROM byte at `0xbfc7ff52`. If it is `E`, the game
  sets its pass state before issuing any command. The launcher leaves European consoles alone. On other consoles it changes
  only `lbu $3,-0xae($3)` to `li $3,'E'`. The next instruction sets `$2` independently, so removing the load delay has no
  effect on the comparison. The game's own branch sets both state variables. The disc region does not select this patch.
- **Direct start (771 instructions).** A four-instruction initialiser stores state one without reading the ROM. On every
  console the launcher changes its first instruction from `li $2,1` to `li $2,0`. The original store now selects state zero.
  On all seven examined discs the jump table sends that state to the success return without a drive command.

Each change is a single `PATCH_WORD` in the normal plan. The validator checks the original instruction, bounds and
overlaps before installation. Neither change alters the BIOS or the answers to CD commands.

## Which games

| Discs | Check | European console | Other consoles |
|---|---|---|---|
| 43 | the check asks for the region first ([list](COMPATIBILITY.md#games-with-sonys-check-for-modified-consoles)) | unchanged | forced `E` branch |
| 12 | *The Legend of Dragoon*: the check is in the outer loader | unpack on PC | unpack on PC |
| 7 | *Alundra 2*, *Marvel vs. Capcom*, *The Misadventures of Tron Bonne*: direct start | state zero | state zero |
| 1 | *Spyro the Dragon* (Japan, first edition): another form of the check | refused | refused |
| | *Spyro: Year of the Dragon* (USA, Rev 1, Greatest Hits): the check is in a part that is loaded later, where the patcher does not see it | runs | **hangs** at the dragon egg |

*Dino Crisis* (USA, first pressing) and the demo of *Resident Evil 3* start and stop in a check of their own.

There may be more like the last row of the table: all runs of the disc collection used a European BIOS, where the check ends by itself.

## The Legend of Dragoon

The outer loader contains the check, an embedded 512-byte PS-X EXE header and byte-pair encoded text.
Its drive accesses used to stop the unpacker before it found the game. The companion now decodes the text first
and stores the complete game in `UEXE` under the original boot LBA. The embedded header is excluded from
`PEXE` because its following sectors contain compressed data. The launcher starts the unpacked game directly.

All four discs in each of the German, Japanese and North American sets produced the same program as the original
decompressor for their region. Each regional program has 28 recognised CD call sites. Gameplay and disc changes
still need runtime testing. For existing images use *Games → Bring older images up to date*.

### What the Rust app leaves out

The image tool in Python (`ps1-mmce/tools/`) and the app built on it support this game. The desktop app in Rust (`app/desktop`) has
the rest of the program search, but not this part. It was left out on purpose: the only use of this step is to start the
game without the loader that holds the check, and the author of the port (Claude) does not write code for that.

| Python | What it does | In the Rust app |
|---|---|---|
| `bpe_program()` in `psx_unpack.py`, called first by `programs()` | recognises the loader and decodes the game's text | missing |
| `nested` in `put_programs()`, `mmce_disc.py` | keeps the embedded header, at the sector after the loader, out of `PEXE` | missing: that header is listed as a program of its own |
| the same `nested`, handed to `unpacked_programs()` | stores the game in `UEXE` under the LBA of the loader | missing: no such entry |
| `test_bpe()` in `tests/psx_unpack_test.py` | the decoder, with a made-up program | no counterpart |

What that means:

- An image **made by the Rust app** has no `UEXE` entry for the loader. The launcher finds only the loader, and the game does not run
  (all 12 discs). No other game is known to need this step.
- An image **made by the Python tool** keeps working. *Bring older images up to date* in the Rust app leaves the index of an image
  alone if it lists a program that the app cannot find itself.
- **To add the index** to an image: `python3 ps1-mmce/tools/mmce_disc.py programs GAME.mmcd`, or *Bring older images up to date* in the
  Python app. Nothing else in the image changes.

To close the gap, port the two functions above; `UEXE` and the launcher need no change. The format of the blobs is in
`ps1-mmce/doc/ps1-mmce-image.md`.

## Verification and limits

A host scan of 7,681 distinct executables found 49 region-first and seven direct-start matches, including secondary
programs. These are executable counts, separate from the boot disc figures above. All 56 passed layout analysis and
the host checks of the patch decision for both ROM cases. This does not establish that each game boots or plays.
Code loaded later outside the analysed programs and other check implementations remain uncovered.

- `GetID` **through Sony's library** is answered, like every command of the library: with "licensed disc" and the region
  that the name of the boot file stands for (`SCES`, `SLUS` …; `cd_disc_id` in `payload/libcd/disc_services.c`). It describes the
  mounted image. The check above does not get this answer, because it does not call the library.

## With the original disc in the drive

Then the check has a real drive to ask, and can run unchanged, while the game's data comes from the card.

State of 2026-12-29: *Spyro: Year of the Dragon* Rev 1 was tried this way in PCSX-Redux with a BIOS of an SCPH-101. With an empty drive it hung,
with the disc in the drive it went on to the title and the demos. **That says little about a console**: the emulator has no counters for the two `Test`
commands, so it shows only that the check goes on when there is a disc. Nobody has tried it on a console yet.

## Open

1. Test both initialisers with the drive empty on an American or Japanese console. The direct one passed on a European console
   on 2026-12-30: Alundra 2, Marvel vs. Capcom and The Misadventures of Tron Bonne (USA) were played there.
2. Find the check in parts that are loaded later, and stop with a message instead of a hang.
3. Run the collection with an American BIOS and without input, to find other games like *Spyro* Rev 1.
4. Investigate the different check in the first Japanese edition of *Spyro the Dragon*.
