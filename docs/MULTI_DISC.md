# Games on several discs

How the change of discs works, and what was found out about the games. The [user guide](USER_GUIDE.md#games-on-several-discs) tells how to use it.
It works on a real console: Syphon Filter 2, started with disc 2, asked for disc 1; the lid was opened and closed by hand, and the
game went on with its film and into the first mission from the other disc.

## For the player

1. Put the images into one folder and write a text file `Game.m3u` beside them, one image per line, disc 1 first:

   ```
   Game (Disc 1).mmcd
   Game (Disc 2).mmcd
   ```
2. Start the `.m3u` like an image. The game always starts with the first disc.
3. When the game asks for another disc, open the lid, wait a second, close it. That puts in the **next** disc; after the
   last one comes the first again. With two discs it is always the right one.

The first start takes longer, because the modules of all discs are searched. The card needs firmware with `CHANGE_DISC`; without it the
launcher says so.

A game that is started from an image instead of a playlist gets none of this code and loses no room.

## Results

124 sets of the corpus, each as a playlist, started twice in the emulator:

| Result | Sets |
|---|---|
| Starts, all discs can be changed | 102 |
| Starts, but a disc has no common place for the resident and is left out, with a warning | 10: Riven (2), Street Fighter Collection (3), All Star Action, Monte Carlo Games Compendium, PlayStation Underground 4.1 to 4.3 |
| Not supported as a single disc either | 11: The Legend of Dragoon (3), Lunar: Silver Star Story (2), Arc the Lad III, Wild Arms 2, Chase the Express (Japan), PoPoLoCrois II, two Russian compilations |
| First start took longer than the test's 2 minutes | 1: PlayStation Underground 3.3 |

These results predate support for The Legend of Dragoon's compressed loader. All three sets now pass image preparation.
The playlist runs still need to be repeated.

What two games do with it:

- **Red Alert** reads its file list once. Changing the disc in the title menu gives a black screen, as with a real drive.
  Change it when the game asks for it.
- **Grandia** says "insert disc 1 and press the RESET button" if disc 2 is in. Reset starts the launcher again, and that
  always begins with disc 1.

## What the games need

Counted over the 176 multi-disc sets of the corpus (332 discs; for 116 sets it has at least two discs).

| Question | Result |
|---|---|
| Is the boot program the same on every disc? | 84 of 116 sets: yes, byte for byte |
| And the others? | Metal Gear Solid (Germany), Abe's Exoddus and Rebel Assault II differ in **one byte**. Resident Evil 2, Street Fighter Collection, Rival Schools, the Underground magazines: separate programs. Riven, Xenogears, Amerzone: rebuilt for each disc |
| Do the other programs on the discs match? | nearly always, where the boot program does |
| Does the patcher take these games today? | 106 of 116 different boot programs: yes |
| Do they look at the lid? | at least 27 of 124 titles test the lid bit of the drive's status (Parasite Eve II, Syphon Filter 2, Grandia, Koudelka, Star Ocean 2, Ace Combat 3, Valkyrie Profile ...); 8 more use `CdDiskReady` or `CdGetDiskType`. For 63 nothing was found in the programs; overlays were not searched |

Two conclusions:

- **The patched program in RAM stays valid over the change.** Only the image, the track table, the overlay with the patched
  modules and the subchannel data are different.
- **The lid must be reported to the game.** Otherwise a game that waits for it hangs at "insert disc 2" even if the card
  has changed the disc.

## The lid

The controller answers `CdlNop` with its status. Bit 4 means "the lid is or was open". It stays set until the first
`CdlNop` after closing, so asking a few times a second is enough and no opening is missed.

The game no longer uses the controller, so the resident may. Measured on the test console (it has an xStation): 311
questions, all answered, 1.1 ms on average, 5.1 ms at most; the first answer after power on had bit 4 set, the second had not.
The resident does not wait: it sends the command in one VBlank and takes the answer in a later one.

xStation changes discs the same way, so players may know it. PSIO uses a list file and has the SD card pulled out and put back.

## The card

Command `1B CHANGE_DISC` (disc handle, disc number or 0 for "next"), described in `ps1-mmce/doc/ps1-mmce-disc.md`:

- The new image goes where the old one was. The work area is static, so this costs hardly any RAM.
- The disc handle and read-only views stay and show the new disc. The overlay is remembered for each disc.
- If the new image cannot be mounted, the old one stays and the command reports it.
- It belongs to the disc commands only. The memory card part and the normal MMCE commands stay as they are.

The playlist is an `.m3u` text file. Emulators use the same format. `OPEN_DISC` takes its path instead of an image.

Memory cards need nothing new: the card's game list already knows the first disc of a set. The launcher sends the ID of disc 1.

## The launcher

`look_at_discs` mounts each disc once and leaves out those with another sector layout. Then, from the last disc to the first
(`launcher/main.c`):

1. The modules of the disc are patched into the pack in **its own** image, as with a single disc.
2. The boot EXE of disc 1 is loaded and patched beside them, to see where its resident goes. **It must be the same place for
   every disc**, because the program in RAM stays the same over a change (`prepared[n].seal.places`).
3. `link_discs` writes a record into each pack (`struct pv2_disc_record`): the number of the next disc, and its track
   table, lead-out and subchannel range.

Step 2 would cost seconds for each disc. The seal in the record names the boot EXE and the places it was made for, so a later
start believes it and only checks the first disc. If that one disagrees, the discs are done again.

## The resident

`change_disc` and `pv2_change_tick` in `payload/mmce_pipe.c`, installed only for a playlist (`PV2_NEED_CHANGE`):

- The VBlank tick asks for the lid eight times a second and takes the answer four VBlanks later.
- **Lid open:** each status answer to the game has bit 4 set. What it still reads comes from the old disc.
- **Lid closed for half a second:** the running read ends (or is broken off after two seconds), `CHANGE_DISC` with the number
  from the record, then the new record is read from the same place of the pack. All in one interrupt, about 20 ms.
- A console that is used with its lid open all the time never changes the disc: the lid must have been closed before.
- If the card refuses, the old disc is still there.

## What was considered instead

| Idea | Why not |
|---|---|
| All discs in one big image | works with today's firmware, but everybody would have to pack their images again, and the file gets up to 3.5 GB |
| Change by itself when the game seems to wait | nothing tells reliably that a game waits for a disc; a wrong guess breaks a running game |
| Buttons on the pad | could collide with the game |
| Button on the card | the lid does the same and works with every card |

## Rules

1. Each opening and closing of the lid is the **next** disc, after the last one the first again.
2. The launcher always starts with the first disc.
3. All discs of a set must have a common place for the resident.

## Open

1. Opening the lid by accident also changes the disc. Opening it again (often enough) brings the right one back.
2. Games with a boot program rebuilt for each disc (Riven, Xenogears): what they do after the change is not tested.
3. Discs without a common place for the resident (10 sets, mostly compilations) would need the resident in the place that
   suits all discs, chosen before the first one is patched.
