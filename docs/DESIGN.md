# How the patcher works

Read this before changing `launcher/` or `payload/`. *Launcher* means the patcher's start program in this document,
not the game menu in `menu/`. The library documents in `ps1-mmce/doc` describe
the disc image format and the disc commands.

## A start, step by step

1. **Mount** (`launcher/main.c`). The launcher runs at 0x801c0000. It mounts the `.mmcd` image on the
   card, reads `SYSTEM.CNF` (numbers there may begin with `0x`: about 140 discs write the stack that way; without that file the BIOS
   starts `PSX.EXE` with 4 tasks, 16 events and the stack at 0x801fff00, and so do we: 67 discs, most of them betas), sends the game ID, finds the fastest reliable SIO rate, reads `PV2PAYLD.BIN` into
   RAM and checks that it belongs to its build. The payload stays there, so installing a resident costs no card
   access. A program that needs the room takes it; the chunks then come from the file again
   (`take_payload_room`, `launcher/card.c`).
2. **Probe the card.** No blob views: discs with modules are refused. No bursts: every byte is
   acknowledged. No overlay: see "Modules" below.
3. **Modules** (`launcher/pack.c`). Every other PS-X EXE of the disc is patched and kept in the image. A
   later start finds the result there and skips this step.
4. **Boot EXE.** It is read into RAM, then analysed, planned and patched. The call sites are written last,
   under guard (`diagnostic/guarded_commit.c`). A boot EXE that does not fit below the launcher takes
   another way: see "Programs that are too large".
   With a playlist (`.m3u`) steps 3 and 4 run for every disc: see [MULTI_DISC.md](MULTI_DISC.md).
5. **Start.** The overlay is switched on, a warning stays on the screen for 4 seconds, the game starts.

Anything unexpected stops with a message. Nothing runs unpatched.

## One program: facts, plan, install

The boot EXE and every module go through the same three stages.

| Stage | Code | Depends on |
|---|---|---|
| Facts: libcd functions, call sites, dead code, start-up code, VSync wait, kernel RAM it uses | `image_facts.c` and the files it calls | the bytes of the program, nothing else |
| Plan: which hooks, which parts of the resident, where they go | `plan_resident`, `plan_patches` in `launcher/patch.c`; `resident_place.c`, `plan.c` | the facts, the console's kernel, the other programs of the disc |
| Install: payload chunks, their configuration, the patched words | `install` in `launcher/patch.c`; `payload_reloc.c` | the plan |

Facts can be computed on a PC with the same C code (`tests/image_facts_tool.c`). Those of the boot EXE are
kept in the image, because the analysis takes seconds.

## Finding libcd

The launcher knows Sony's library functions by hashes only (`families/libcd_tables.inc`, made by
`families/gen_libcd.py`). A signature is the hash of a function body with its addresses masked. `libcd_detect.c`
accepts a match in one of two ways: the body has at least 18 fixed words (an *anchor*), or it stands at the right place
in its object file or is called by the right functions (*call rules*). Short bodies occur by chance, so they need the
second way.

Library versions that Sony never published as a whole were *learned* from games: `tools/learn_libcd.py MAP` takes a list of
addresses and names, and writes hashes to `families/libcd_learned.json`. The maps stay outside the repository.
Two callbacks that no signature finds (the data callback of a 1995 `CdRead2`) come from `data_callbacks()`. A part of the boot program with a film
player calls libetc in that program, where it cannot be looked at; one copy of the player is enough then (2002 FIFA World Cup).
A placement may name the wrong one of two equal small functions. The two that set a callback are told apart by what `CdInit` calls
(`callbacks_by_cdinit()`; Test Drive 6).

`libcd_layout.c` then decides what may be replaced. Starting from everything the program can reach, it marks
library code as *live* (kept code needs it), *hooked* (a call goes to the resident) or *dead* (room for the resident). It
refuses a program when it is not sure:

| Status | Meaning |
|---|---|
| `LIVE` | kept code needs a library function that the resident does not replace |
| `HOOKREF` | something points into the middle of a function to be hooked |
| `AMBIG` | one name, several places |
| `CUSTOM_CD` | code outside the library uses the drive's registers |
| `OVERLAP`, `OVERFLOW` | contradictory finds, or more of them than there is room for |

These rules keep `CUSTOM_CD` and the other results honest:

- A store of zero into the index or request register does nothing without a drive. Two common movie players do that at
  their start and end, directly or through the library's pointer table. It does not count.
- Only a whole-word load from the pointer table is a use of the table. The compiler also computes addresses there
  for neighbours.
- `$gp` set by the start-up code is not a use of the table, but an access relative to `$gp` can be one.
- Words around a "call" that are no instructions mean that it is data (`libcd_layout.h`, `data`).
- A 16-bit access through a sum with an index is a table of numbers (libspu's notes), even if the address before the sum
  lies in the pointer table (`numbers()`; Power Rangers).
- An odd address into the library is a number, also in a function of its own (0x20943, what the film library writes to the bus
  controller). In a program linked at 0x00010000 the word `sll v0,v0,2` is 0x00021080 and so an address, too. One into the middle of
  a function counts only beside another one, as in a jump table (Sol Divide).

61 boot discs have a CD driver of their own because of one function: Sony's check for modified consoles, which talks to the
drive's test commands. The patcher does not work around the check ([MODCHIP_CHECK.md](MODCHIP_CHECK.md)). In 54 of them the check itself reads the region in the
console's ROM (`0xbfc7ff52`) first and is over at once if that is `E`, before the first command. On such a console the function
stays as it is and does not count as a CD driver (`find_check` in `libcd_layout.c`: 794 instructions, recognised as a whole by a
sum; one other word, and the program is refused). On all other consoles these programs are refused as before. The index of the
pack and the kept analysis hold the kind of console, so an image that was prepared on a European console is examined again
on another one. 12 of the 54, The Legend of Dragoon, still stop: their boot program unpacks the real one by itself.

A driver function (`CD_cw`, `CD_sync` …) is hooked only where kept code calls it; `CD_initvol` always keeps an entry,
because code loaded later calls it (NASCAR 2000). Code that calls the driver is mostly libds, Sony's second
library: a command queue on top of the driver, which stays in place (`payload/v2_driver.c`). It stores its callbacks
straight into the library's variables, and `callback_slots` in `image_facts.c` finds those. Programs whose code does that
share a resident only among themselves (see [below](#modules-that-need-more-room-than-their-own-code)). The resident always uses the program's own two variables if it is not shared and they lie side
by side: Sony's check of the disc's subchannel (LibCrypt) sets them too, and that may be in an overlay, where the launcher
does not see it (Men in Black: Crashdown).

## The resident

The resident replaces the libcd functions the game calls. It is not one block: the build cuts the payload
into chunks, and the launcher installs only those the game needs. It uses this room, in this order:

1. the libcd code that is dead once its callers are redirected, and the data that only such code uses (below),
2. kernel RAM that the BIOS CD driver no longer needs (`launcher/kernel_ram.c`),
3. the part of the stack reserve the game cannot reach (`crt0.c`), if its start-up code is recognised. The stack keeps room for the program's two largest frames
   and 4 KiB, 8 KiB at least.

The data is the names of the drive's commands, the texts of errors, the tables of both and those of the parameters of each command: 1 to 2 KB in
nearly every program. `dead_data` in `libcd_layout.c` starts from the addresses that dead functions make, and takes only what shows its own end: a
text up to its NUL, a table of pointers to such texts or into dead functions, 32 small numbers. What any other code uses stays, and so does what a
table in use points at. In all 3177 boot programs that was the library's data and nothing else.

A few files are longer than the program its start-up code knows: behind the start of the heap lies the first of several parts that are loaded there in turn
(Darkstalkers 3). Dead code there is no room (`leave_exchanged_part` in `image_facts.c`). Koudelka puts the second half of its file in place again when it
goes back to its start; what lies there is no room either (`leave_renewed_part`). Other programs that jump to their start leave their data as it is.

Sony's `CdStatus` changes no register but `$v0`, and an unpacker written in assembler (The Grinch) counts on that. So `cd_status` is written in assembler too
(`CD_STATUS_FUNCTION` in `payload/libcd/hooks.h`).

The facts say which kernel RAM a program uses itself (`kernel_use` in `image_facts.c`): each address it stores to or reads from
there is cut out of that room, with some bytes around it. A program that reads the header of its own EXE file at 0x8000f800 (Urban
Chaos) keeps everything from there to 0x80010000. A program with its stack in the scratchpad gets no VSync idle poll, which
would need more stack than there is.

The BIOS loads the boot EXE by the length in its header, also past the end of its file (All Star Tennis '99, Sitting Ducks), and so does the launcher. What
follows there is another file, though, which the game reads: it is never patched (`make_runs` in `pack.c`). Some discs give a directory more sectors than it
has; what follows may be anything, so entries that lie outside the disc are left out (`walk_directories`; All Star Racing 2, Truck Racing, MLB 2005).

Demo discs pass values from one program to the next in the kernel's memory, at 0x8000df00. 82 programs have that address in a variable, where
`kernel_use` does not see it; `pv2_image_facts` looks for the pointer itself and keeps the 128 bytes free.

There is a hidden use as well: the kernel calls the handlers of events itself (`OpenEvent` with `EvMdINTR`, timers mostly), with its own `$gp`,
0x8000f440 or 0x8000f450. A handler compiled with small data then reads and writes its variables in the kernel's memory, not
in the program. Nobody notices on a console; with our code there, it is damaged: the timer of Battle Stations added 1 to an
instruction sixty times a second. One disc in 17 has such a handler. `kernel_gp_use` finds it from the call of `OpenEvent`, follows the
functions it calls, and cuts what they reach that way. The same goes for functions that a program puts into the kernel's chain of interrupts (`kernel_chain_use`; a copy
of the pad library of 1995 in NBA Shoot Out and X-Men).

The stack reserve is not free either if the program hands a buffer to a function that reaches through it (Metal Gear Solid: 96 KB of speech from
0x801e7800; `high_buffer` in `crt0.c`).
A program may call `CdInit` on a small stack, of a task or in the scratchpad (Mortal Kombat Mythologies: 1056 bytes). The idle poll then runs on the stack of the
VBlank step (`v2_idle.S`). If `CdInit` itself was called on the scratchpad (Micro Maniacs), it always does.

Which kernel RAM is free was measured on 16 BIOS versions (`tools/kernel_survey.py`). It is the same for all, and retail consoles have only two
kernels, one up to version 2.0 and one from 2.1 on. The launcher knows them by a hash of these 32 KB of the ROM. With
another BIOS no kernel RAM is used.

When room is short (`resident_place.c`), parts go in this order, and with the first set that fits the launcher is done:

| Part | Bytes | Without it |
|---|---|---|
| the acknowledged path under the bursts (`PV2_NEED_BASE`) | 2600 | if bursts stop working at every rate of the ladder, reads fail |
| the check of overlays for a movie player (below) | 620 | only if the program has a player of its own |
| leaving out late frames (`cd_stream_skip`) | 860 | the sound of a film the CPU is too slow for has gaps |
| waiting for the MDEC (`cd_stream_mdec`); with a player of the program's own also its pace (`cd_stream_pace`) | 620 | a player with one buffer may show broken blocks; a player of its own runs too fast |
| hooks nobody calls | | calls through a pointer that was not found |
| *the stack reserve is used from here on* | | |
| the VSync idle poll | 1200 | slower loading |
| the sound of the disc | 1700 | silent films, no music |
| the time of audio tracks, the LoadExec hook | 620, 900 | |

Every byte of the resident counts here: 1800 bytes more once took the parts for late frames from half of all programs with films. So after a change
of the payload, `tests/module_room_tool.c` goes over all boot programs, and the number of programs with each part is compared.

At the stack reserve, the idle poll and the sound everything before is tried again, and at the end the three small stream
parts once more. The launcher names what is missing (`NO ROOM ...`). Bursts are used if they do not cost the LoadExec hook:
without them a movie runs at a quarter of its speed. Before the first line of this table existed, bursts came on top of the
acknowledged path, and a third of all movie players had no room for sound.

Some games (Capcom's: Mega Man, Dino Crisis, Breath of Fire) write one entry behind the kernel's thread table.
`image_facts.c thread_table` recognises them, and the kernel RAM there stays free.

Reads go through a chain of steps chosen at install time (`payload/mmce_pipe.c`): the module redirect (only
without an overlay), bursts, then the acknowledged path as the fallback. If there is no room for that one,
`pv2_burst_last` takes its place (28 bytes): it fails, so that the bursts are tried again. That needs two things: all
readers ask for whole pieces of 256 or 412 bytes, and the resident reads its pack through bursts too (*The head of the
pack* below).

**The rate is never fixed.** What the wiring takes depends on the setup, for example on a wired controller,
which shares the lines with the card. `payload/burst_rate.h` lists 13 burst rates (reload 3 to 33), and the card
can follow the clock in six ways (firmware `doc/ps1-mmce-burst.md`, *Clock modes*). The launcher tries every rate
with every clock mode (`launcher/burst_probe.c`) and hands the game a ladder of up to seven pairs, fastest first,
each with the clock mode that lost the fewest pieces. One lost piece of 16 is allowed: once a single unlucky piece
cost a game its best rate for the whole session. A clean clock (no controller, or a BlueRetro) gives reload 3 in
mode 8; a wired controller reload 5 in mode E. From reload 10 on the pair without hysteresis comes first, so the ladder
still holds if a controller is plugged in during the game.

In the game (`burst_count`) a rate stays in use while fewer than a fifth of its pieces fail: that is about what the
next slower one would cost. After every 256 good pieces (100 KB) the faster rate gets one try. Behind the slowest rate
comes the acknowledged path (if it is there), from which a burst is tried again every four reads. Its own rate was measured by the
launcher too, and `read_result` lowers it if the link fails. A failed read is repeated up to 48 times before the game
hears of it.

**The receive loop** (`payload/burst_rx.S`). SIO0 must get each byte while the one before it is shifted out: if the clock pauses for just
one bit, the receiver takes a bit that nobody sent. At reload 3 that window is 24 CPU cycles, and waiting for "room for a byte"
takes up to 10 of them. A loop that waits for each byte loses one piece in five there or all of them, which looked like a limit of the wiring.
So only one byte in four waits; the other three are written 8 * reload cycles after the one before, and the console's clock and the CPU's are
the same one. All channels of the DMA are held for the length of a piece, interrupts are off, and the loop runs once against memory first, so
that it is in the cache. After "all sent" it waits one byte's time more: that comes up to one bit before the last byte is in the FIFO, too
early to read it from reload 10 on.

| KiB/s, BlueRetro only, no bad piece | reload 3 | reload 4 | reload 5 | reload 8 | reload 12 | reload 27 |
|---|---|---|---|---|---|---|
| pieces of 2048 bytes | 1270 | 970 | 784 | 498 | 335 | 150 |
| pieces of 412 bytes | 1075 | 849 | 699 | 457 | 313 | 143 |

**What a burst read looks like.** One request brings up to a whole sector: pieces of 256 bytes of user data, or of 412
bytes with the header in front (five of them end where the user data ends). Each piece has two sums that start from
what was asked for, so an old or a foreign piece is noticed. If the next request is for the same disc and format and
at most 15 sectors further on, `READ_NEXT_BURST` (0x1A) asks for it with one byte instead of eleven. Between two
selections the bus rests for 100 us, and 15 us before and after.

**Zeros are not sent.** Many sectors end in zeros: 10 to 20 % of a typical movie, 58 % of Ape Escape's. The request says
that we know the status byte `AC` for "the rest of this sector is zero" (`BURST_ZEROS`), and the card then sends that one
byte instead of the pieces. It never is the first answer to a request, because it has no sums of its own.

**No DMA beside a piece.** The clock must not pause inside a piece: the console's receiver would take a bit that was
never sent. A running DMA stops the CPU at random and so makes the clock pause. Beside the MDEC's transfers up to 40 %
of the pieces failed. So `burst_pieces` takes the enable bits of all DMA channels away in DPCR and gives them back after
the last piece; the transfers wait and go on. Now two pieces in 25,000 fail there. (Before, a pause after each byte
avoided the fault at a quarter of the speed.)

**Behaviour of the drive that games depend on**

- **Every command succeeds**, also one the resident has nothing to do for (`CdlStandby`, `CdlGetparam`, `CdlReset`, ...:
  `control_impl`). Games repeat a refused command for ever: Ape Escape and Kurushi do it with Standby, Grandia hung with
  Getparam before its first read. Getparam gives back the mode and the filter that were set.
- One interrupt step per VBlank. A second one in the same VBlank can keep a game from ever leaving its interrupt.
- `CdlGetlocL` answers in every mode, also for audio sectors: games watch it for the end of a clip.
- `CdInit` clears a piece of the stack below it, as Sony's code does by accident. Some games read variables there that they
  never set.
- `CdlSetloc` to the place where the drive already begins to read stops nothing. Army Men 3D begins that read in the callback that
  its Setloc waited for.
- `ResetCallback` is recognised by the shape of libetc's function table, because the resident must survive it.
- **EPC cannot be written** on the PS1's CPU: `mtc0` to it does nothing (PCSX-Redux allowed it in its interpreter). If a
  callback inside our VBlank step makes a kernel call, that exception overwrites EPC, and the kernel's own handler
  would then return into our step. So `v2_irq.S` returns to the game itself, one instruction further if that is a GTE
  command, as the BIOS does. The VBlank is still pending, comes again at once with the right EPC and then goes to the
  original handler (`pv2_irq_busy = 2`).

- **The BIOS reads and writes a memory card's sector in its VBlank handler.** It needs 9 ms and must be done before the next VBlank, when the
  program looks at the pads; behind a step of ours there was not enough time left (Need for Speed III: "save failed" while the music played). `pv2_bus_taken`
  (`payload/v2_idle.S`) looks at the BIOS's state of both cards and starts no transfer while one has a sector to read or to write. `card_state()`
  (`launcher/kernel_ram.c`) finds the address of that state in the console's kernel.
- **A CD callback may change the kernel thread** (This Is Football): the step then returns to the thread that is current now, not to the one it
  came from.
- **Registers of a callback.** Programs written in assembler, and those that set the library's callback variables themselves, count on more
  registers than C code may. `v2_irq.S` keeps all of them, `$k1` too (NFL Blitz).
- **The first word of RAM is 3** on a console. Dead or Alive reads through a null pointer and needs it.
- **The BIOS leaves values in the registers** when it starts a program (`hi_copy.S` sets the same ones). CyberSpeed stores through `$s1` without setting it.
- **A slow command ends later.** `CdControl` returns when the drive has understood; the end of Stop, Pause, Init and a seek is an interrupt of its own. Some
  programs set the callback for it only after the call (Tilt!). So the resident keeps that end (`complete_deferred` in `v2_sdk.c`) and reports it in the next VBlank, in
  the VSync poll, or before the program's next command. `CdSync` reports it as well: after it nothing may be outstanding, for the program may set another
  callback next (Wing Commander IV).
- **`CdInit` leaves the drive in mode 0x20**, sectors of 2340 bytes. This Is Football 2 reads that way without a Setmode.
- **`CdRead` of the libraries up to about 1996 sets just the mode it is asked for**, later ones add 0x20, and it stays so. The program may read on with it
  (Off-World Interceptor Extreme). `plain_read_mode` in `image_facts.c` tells them apart.
- **`$s7` in a callback is the one of `CdInit`.** Some programs keep one address there for ever (Novastorm: 0x1f800000, and its CD callback stops if it
  is anything else; Mortal Kombat 4). `cd_init` notes it, `worker_invoke_callback` sets it.
- **A disc needs time to turn.** The first sector comes 0.24 s after `CdInit`, not at once: Novastorm still uses what its boot program left in the
  buffer it reads to (`cd_stream_reset`, `first_sector()` in `tests/test_stream.c`).
- **A read that is only started brings nothing before the program's next look.** Beast Wars: Transmetals starts it with `CdControlF`, and then its main
  loop writes "reading" into the variable where its ready callback has written "done". From a drive the first sector takes longer than a picture. So after
  `CdControlF` with a sync callback the first sector waits for the second VBlank (`cd_stream_late`, `begun_only()` in `tests/test_stream.c`).
- **`CdStatus` is the drive as it is now**, not the reply to the last command: the drive reports with every sector and at the end of a read. Casper waits
  for a plain 2 after `CdRead`.
- **`CdSync(1)` right after a command nobody waited for says "busy" once**, and the completion still comes afterwards. Speed Racer starts its music when the drive
  becomes free, World Cup 98 sets the callback when it hears "busy".
- **`CD_flush` keeps a completion that waits**, but another command after the flush drops it (Resident Evil 2 and Street Skater, both with libds).
- **A command before the next one has been reported**: libds sends its next read as the answer to a Pause, so that Pause must be over by then (Sword of Camelot).
- **`CdlSetloc`** to a time before 00:02:00 is right (it means sector 0), a time that is none is an error. A command of `CdControl` with a position is a Setloc
  first, and no callback hears of that one.
- **`CdlGetlocL`** has a header to tell after a Pause and after `SeekL`, which reads sectors to find its place, but not after a Setloc alone (Math on the Move, Star Ixiom).
- **`CdRead` of 0 sectors** moves the drive there and is over with the first sector, which it does not store (Hello Kitty's Cube Frenzy).
- **`CdSearchFile` copies its result even to address 0**, and `CdPosToInt` reads from there (The Hive).
- **The same VBlank can come to our step up to six times**, if the program's handlers serve another interrupt first (Dance Dance Revolution). It counts once:
  the program's own VBlank count tells.
- **A program's VBlank count may stand still for ever**: NFL GameDay (Europe) loads its main program over the handler that counted, and each `VSync` ends by its timeout.
  Then `cd_idle_poll` goes by its own clock.
- **A thread's block may be written by a callback** (Who Wants to Be a Millionaire puts a function of its own there, to go on in after the interrupt). So
  `pv2_thread_work` stores the interrupted registers there first and returns to what it holds afterwards.

**Streams** (`payload/v2_stream.c`). About half of all games load through a ready callback that calls `CdGetSector`.
What it gets depends on the callback:

| Callback | Pace |
|---|---|
| takes the data itself | up to the drive's rate (150 or 75 sectors a second), from a credit that every VBlank fills |
| libcd's `StCdInterrupt` (a movie) | the same, and more lines of each VBlank (`RING`) |
| only notes that a sector is there | two sectors per VBlank, 6.4 ms apart as from a drive: the program needs the time between two (see below) |
| libds, while the program waits for a whole file | as fast as the card |

Of an audio sector that nobody reads only the header is fetched, unless the resident plays it (next section).

**A callback that only sets a flag** (Electronic Arts' loaders: NBA Live 96, NHL 2000). The program's main loop sees the flag, calls
`CdGetSector` and clears the flag. If the next sector is told before that, the flag is lost and the program waits for ever. So `fire_held`
never tells such a program (it left the last sector in place when its callback ended) two in a row: it says `FLAGGED`, the tick keeps the lines quiet for four rounds
(48 lines) in which the program runs, and tells it then, or at the next VBlank (`flagged()` in `tests/test_stream.c`). If there is no room for
another sector after that, the tick ends at once: the lines were quiet long enough already. With 48 more the step reached into the next VBlank on
the console, every second one was lost, and so was half of the speed (NBA Live 96: 60 sectors a second, now 120).

The credit counts in 1/4800 s (`cd_stream_config` in `v2_stream.c`): a VBlank adds 80, in PAL 96, and a sector costs
64, or 32 at double speed. It never grows above 256 for films and sound and 130 for loads, so a program that did
not take its sectors for a while does not get them all at once.

**The sound of the disc** (`cd_stream_sound`). The PS1's CD controller can play XA sectors that the CPU writes into it
(*Sound Map*): registers 0xbf801800 to 3, SMEN and BFWR in HCHPCTL, 2304 bytes a sector. It decodes and mixes them as if
they came from a disc. So nothing has to be decoded on the CPU, and `CdMix` and the mute commands work. All this was
measured on a real console; emulators do not have it, the launcher tests for it (`g.sound_map`).

- The controller has room for three sectors. `BFWRDY` comes after a sector if there is room for another one, else when the
  one that plays is over. So after a third one it does not come at once, although the sector was taken.
- A sector must not come too fast. In 0.41 ms the controller takes it (`BFWRDY` comes), but bytes are missing and the sound is full of small
  gaps; from 0.50 ms on it is whole. DRQSTS never asks to wait. How fast the CPU writes is set in the bus register 0xbf801018: 0x20843 (the BIOS's value) is
  too fast, 0x20943 (libcd's) gives 0.55 to 0.68 ms. Sony's movie library changes between the two while a film runs, one sector of five came too
  fast in Need for Speed III. So `cd_stream_sound` sets 0x20943 before each sector. Heard with numbered pieces of sound in
  the SPU's record of its CD input (`ps1-mmce-speed/src/sound_heard.c`).
- The last byte of a sector must come in the right one of two CPU cycles, or the sector is lost: no `BFWRDY`, and nothing of
  it plays. Which one is right differs after each power-on. The timer of the *serial* port tells the cycle (hardly any program uses it), and
  the first losses tell which is right. Even then 2 to 10 in 100 are lost, most in a busy game. So the cycle that was right
  before is kept for three losses in a row.
- Exactly the 2304th byte must hit that cycle: more bytes after it neither save a lost sector nor harm a good one. Which of the two is right
  changes with the lowest digit of the bus register 0xbf801018 (odd or even), and with nothing else that was tried. The CPU's write takes the same time either
  way, so a loss shows only by the missing `BFWRDY` (`ps1-mmce-speed/src/sound_last.c`).
- The cycles are told apart with the baud timer of the serial port for a cable (`CD_PUT_AT`). A program that uses the port sets its own rate:
  Wipeout's menu leaves 1, and more than half of the sectors were lost. So 0x88 is set whenever the sound begins, but not while
  the port is switched on for sending or receiving.
- When a sector is seen to be over late, the end of the next one is not counted from then, but from the end that was expected (plus 8 ms). In a film a
  VBlank may pass without a step, the look came up to 27 ms late, and a lost third sector was noticed only when nothing was left to play.
- Lost, or taken as the third? This cannot be seen at once. A clock tells when the sector that plays is over. A sector after
  which `BFWRDY` did not come stays *open* until 8 ms after that time. If it comes, the sector was taken, and the clock is set
  right. If not, it was lost and is written again.
- The clock is root counter 1, the lines since the VBlank whose tick came last, however late that was. It must never be behind and
  catch up later. With VBlanks as its unit it did: Vagrant Story lets none through for up to 64 ms, a sector that was
  taken seemed lost, and one of 20 was missing in its film. Programs that set the counter to 0 get whole VBlanks instead. More
  than 4096 lines at once are not believed: after that long the controller is empty anyway, so the time does not matter.
- 160 ms is all the sound we can have ahead. If a program lets no interrupt through for longer, there is a gap, where a drive would
  play on without the CPU. Devil Dice's film player holds back seven VBlanks (117 ms) every 1.4 seconds, and up to 19 between two films:
  one gap in five seconds remains there. Neither our tick nor its callbacks take that time (measured).
- 53.3 ms are 839.2 lines with 60 pictures a second and 833.3 with 50, but 831.4 and 840.8 on a console that has only the
  video clock of the other region. The launcher measures it (`sector_lines`): 0.9 % too slow was a gap every four seconds,
  and too fast is worse, for a sector that was taken then seems lost. It switches to the game's kind of picture when it knows the
  region, and measures only the foreign kind. A console with both clocks changes them up to a second after the switch and
  loses some 100 lines then, so only the right rate twice in a row or 1.5 seconds of the wrong one count.
- An open sector must be there to write it again. For films with `cd_stream_skip` it is read from the card again, so all three
  buffers are used: 160 ms of sound. Everything else has two, and the sector waits in the stream's buffer while it is open.
- Never write a fourth sector. The controller counts it, and its count is wrong from then on: `BFWRDY` comes at once after every
  sector (it stays away only while the count is exactly three), then not for several ends, and at a count of seven almost
  everything that waits is dropped. Seen with `ps1-mmce-speed/src/sound_map.c`.
- The VBlanks, for the pace of the stream, are the program's own count (libetc) if it is known. libetc serves some without our
  tick: every sixth in Wipeout. Without that count, root counter 1 tells how many there were.
- A game that waits in VSync only for a moment leaves us too few steps, and the time for the next sound sector passes. When the last
  sector is more than two VBlanks old, `cd_stream_vblank` says so and the tick reads in the VBlank itself. This also
  goes while the game is in a BIOS function that returns into its own code (clearing memory takes 100 ms in X-Men).
- HCHPCTL must stay at 0x20. Else the sound stops at the end of a sector, and each time it is switched on again `BFWRDY`
  comes for nothing. Sony's movie library writes 0 and 0x80 there for every sector. It reaches the four registers through
  pointers that lie side by side in its data; the launcher lets them point to four bytes nobody needs (`movie_library`).
  A library in an overlay still writes there: `call_program`, the only way into the program's callbacks, puts it back, and such
  a program gets two buffers.
- For each frame Sony's movie library reads the sector's place from the data register, four bytes, and copies them into the frame's header
  (`StHEADER.loc`). 28 programs end a film by that place (London Racer II, Wipeout 3, Cool Boarders 2). `movie_library` makes
  the copy read the resident's sector buffer. The code is the same five words in every version that has it.
- The gap between two sound sectors of a film (8, 16 or 32 sectors) is known after the first two, so the next one is
  read early enough even if the film's data lags behind.
- **Music** is mostly one of eight or sixteen pieces that lie sector by sector side by side in one file. As long as a stream
  has brought nothing but sound since its start, it goes from one sector of ours straight to the next one: how far that is
  follows from the sector's format and the speed (rounded: a European console has a little fewer lines in a sector's time, and seven instead
  of eight cost another read for every sector), because it must come when this one has been played (4, 8, 16 or 32
  sectors). That is 2.4 KiB a sector instead of 7, a third of the bus. The place where a program looks for the end of its
  piece, a data sector in the place of our next sound sector, is read as before, and `GetlocL` tells the last sector of ours.

- Data between the music that nobody takes does not hold it up: after six sectors in a row that the program left alone, the others do not wait for it either (Trick'n
  Snowboarder: half of the time was lost, and the music had gaps).
- The distance of the sound sectors is measured from two of the same channel. A film may begin with its sound, or have two languages (Casper, Invasion).

**Audio tracks** (`cd_stream_music`). The same controller plays them. The card makes four sectors of a track into one XA
sector (firmware `doc/ps1-mmce-burst.md`, *Sound of audio tracks*), which the resident reads from sector 0x60000 on: 18.75
a second, 3.4 ms of the console's time each. Position, reports and the end of the track come from `cd_stream_audio` as
before.

A track with data is silent and sends no reports, as on a drive (psx-spx, *Play*, *Report*), and nothing is read for it. This matters: Pandemonium's
menu asks for track 21 of a disc that has three. With reports of track 1 it asked again four times a second.

**Films the CPU is too slow for** (`cd_stream_skip`). Some players get through only 110 to 125 of the 150 sectors a second
on the real console: their picture ring is full in every second VBlank (Wipeout, Breath of Fire III, Syphon Filter 2). With
a drive the sectors go on, and a frame that finds no place is lost. We hold the sector instead, so the film got slower, and
the sound, which is between the pictures, had a gap ten times a second.

Now sound and pictures go their own ways:

- When the sound controller has room, the next sound sector is read ahead of the pictures in front of it. Where it is
  follows from the distance of the last two. A first look at 412 bytes tells if it is sound of this film. This also happens
  while a picture sector waits for a place in the player's ring; the picture is read again afterwards.
- The pictures step over sound sectors that have been played.
- The sound is read ahead only if at most one of its sectors waits in the controller. Each jump from the pictures to the sound and back costs
  the card the three sectors it has ready (below).
- If the sound is more than 16 sectors ahead at the end of a frame, the next frame is left out. Its first 412 bytes tell how long
  it is, and the first 412 bytes behind it must be the start of the frame after it. Nothing else of it is read.
- Some films fill each frame's place up with empty sectors (Need for Speed III: 8 of 9). Before a frame is looked at, they are
  stepped over, up to the last sound sector.
- Then the frame after it, if that was not enough. Never the last one: the player waits for it to end the film.
- The end of a frame is seen in the buffer (last sector of its frame, delivered just now). A look must not pass for it: the first
  sector of a frame that has only one, a black picture, is the last one as well. Wipeout's film once stood still for ever, because the same
  one was looked at again and again. So a look at a frame wipes the header out.
- **The pictures keep to the sound.** After each sound sector the credit is moved half of the way to where the pictures should be: 17
  sectors before their sound if all three buffers are in use, 11 with two. That is as far as the sound can be ahead. Before, the
  pictures ran on their own clock, a little faster than the sound, waited for its next sector, and came after three to six VBlanks
  in turn in place of four.
- If a look shows something else, the sound waits for the pictures again until the next one in order has been played.

This works only for Sony's movie library: the data callback must be its `data_ready_callback`. The signature tables lack that
function in some versions, so `image_facts.c data_ready` takes the address that `CdRead2` passes to `CdDataCallback`.

**Patience.** The card keeps the next three sectors in a row ready. After a jump it has none of them and answers `BUSY` for about a
millisecond. The tick used to go back to the program after three such answers, so with two jumps for each sound sector a film lost much
of its VBlanks: the intro of Need for Speed III showed 8 pictures a second. A film now waits for seven (`irq_work`): 15 pictures a second,
the film's own rate, and 46 `BUSY` answers in a run in place of 1157 (console, BlueRetro only). Everything else still leaves after three.

**No DMA at the last byte of a sound sector either.** If a transfer of the MDEC's comes between the look at the CPU cycle and the byte, the byte
comes in the wrong cycle, and the sector is lost. In films that was one of seven. `cd_stream_sound` holds all DMA channels back for those four
bytes, now it is about one of 25, and those are written again in time.

**The program calls `StCdInterrupt` itself.** In films of 24 bits it leaves while the MDEC puts out and only notes that a sector is there
(`StCdIntrFlag`). The program calls it again from the interrupt after that, which we do not see, and also if it got the sector from
us meanwhile. Then the next sector may be there only in part, or the buffer holds sound that was read ahead. It took pictures with the end of a
sound sector, the MDEC got fewer blocks than it puts out, and the picture stood still: for ever in Breath of Fire III (3 of 17 starts), for half a
minute in Wipeout. `StCdInterrupt` asks `CdReady` first and leaves only for an error. So `cd_ready` tells a film's question from an interrupt of an error if no
sector waits. It must do so twice: newer libraries look at what `CdReady` returns (5), Wipeout's older one ignores that and looks only at the
seek error bit in the reply (`result[0] & 4`). A program that asks outside of interrupts gets 0 as from a drive. The other way round, `cd_stream_skip` does not read a
sector a second time that the program took like that: the library drops the frame of a double sector. (`puts_out` in `tests/test_stream.c`.)

Counting the sectors a second does not show such faults: the film ran at 150 all the time. Count the pictures that change on the
screen (`bench/RIG_BACKLOG.md`).

What the leaving out does on the console, with a wired controller (which costs a third of the bus): Wipeout 149 sectors a second instead
of 118, Breath of Fire III 142 instead of 114, Syphon Filter 2 149. The sound starts anew at 2 to 5 of 100 sectors. How often
differs from run to run by a factor of three, so one run each does not tell which of two rules is better.

A callback may take long, or wait for something. Two rules come from that:

- The time a callback takes does not count as transfer time. `step_sample` measures from the start of the step to the last
  byte (`delivered.at`). Once it did count: the estimate of lines per KiB (`xfer_lpk`) grew until no
  step fitted into a VBlank, and Soul Reaver got no sector for 16 seconds. If a step does not fit although the VBlank is
  fresh, the estimate now shrinks.
- A callback may wait for the end of the sound transfer that the previous sector started. Inside a step
  interrupts are masked, so it waits in vain (Soul Reaver again: 0.25 s per sector). `fire_held` keeps a sector while DMA
  channel 4 has an interrupt pending. **Do not allow nested interrupts there instead**: Metal Gear Solid's handlers
  switch threads, and it stays black.

**Films with a player of their own.** Some programs unpack films without Sony's library, and they count on the pace of a drive:

- A player waits for the MDEC's output for a short time only and then takes it for done (Votoms Gaiden). If frames come faster than a drive brings them, slices of
  two frames get mixed. So the last sector of a frame comes no earlier than a drive would have brought it, counted from the first frame.
- A player that begins with a later frame (`StSetStream`) refuses the ones before it. Those never go to the MDEC, so nobody waits for that (Phix).
- `cd_stream_extra_lines` finds such a player by the MDEC's output interrupts or by sound that comes with data the program takes, and gives it the lines of a movie.

If a movie player's ring is full, its callback leaves without a look at the sector. A drive would go on and the picture
would be lost; here the sector is kept and offered again at the next VBlank (`fire_held`, at most 60 times).

Some players have one buffer for the MDEC's input and unpack the next frame while the MDEC still reads the last one. A
drive brings the next frame when that is long over, but our steps take most of the time from the MDEC, and the frame
gets overwritten: blocks in wrong colours (Syphon Filter 2; only the real PS1 shows it, the emulator's MDEC needs no
time). So the last sector of a frame waits until the frame before it went through DMA channel 0 (`cd_stream_mdec`), at
most 12 VBlanks. A program that is short of room goes without this first (the launcher says so). "Channel 0 is idle"
is not enough: the program may not have started the transfer yet. Its end address is no proof either, because equal
frames (a black picture) end at the same one. So once the channel is idle, bit 0 of its address register is set as a
mark: the DMA ignores it, and the next transfer wipes it out.

A player with two buffers must not wait, it would lose up to 40 % of its speed. It is recognised by three transfers whose ends
are farther from the one before than the longest transfer is; two that share addresses start the count again. Three things
to know here, all from the console:

- The channel can move a block between the reads of its address and its count, so the same transfer seems to end 0x80
  bytes off. This must not count as another one.
- A short transfer can begin and end between two looks, and always the one of the same buffer. Its end address is still in
  the register afterwards, so it is not missed.
- Nothing shared is no proof of two buffers (the end of a long frame, seen after a short one); the distance is.

There is a second way to a sector. A player in 24 bits leaves it alone while the MDEC puts out (`StCdIntrFlag`), and takes it
itself in the DMA interrupt at the end of the slice. That goes through `cd_ready`, which asks `cd_stream_mdec` as well and
answers 5, an error; `StCdInterrupt` returns then, and the sector is offered again. Without this one frame in about 300 was
broken when the card was fast (BlueRetro only), and none with a wired controller: only the first console test without it showed that.

**A movie player the launcher never saw** (Silent Hill, Twisted Metal 4: an overlay without a header that the game loads itself) has its own copy of
libcd's `dma_execute`, which waits for the drive's data for ever. So `cd_overlay_check` looks at every new ready callback, and at the functions
it calls first, for a call with DMA channel 3 to a function that computes a channel's registers, and turns that function into a jump to
the resident's (`payload/st_dma_match.h`). What the function does is the mark, not its bytes: there are at least twelve builds of it.

**A sector must stand while it is copied, and none may get lost.** A step from an interrupt may load the next sector into the same buffer, so none runs during
`CdGetSector` (`pumping`; without it one of about a hundred sectors a program fetched itself was torn: half of it was the next one). `ReadN`/`ReadS`
without a position does nothing to a read that runs, as on a drive (Strider sends it for each sector). When a read is stopped (Pause, Setmode), a sector
that was loaded but not told to the program is where it goes on.

**A callback may take the whole sector onto its stack.** libcd's callbacks run on libetc's interrupt stack, which has 4 KiB. Ours has 1280
bytes and lies right above the sector buffer, so a ready callback with a local array of 2 KB (V.I.P., Rayman 2, Tobal 2, Gran Turismo 2: some 160 discs
have such a function) would write its own frame into the sector it is copying. `image_facts.c` looks for the largest frame of a
function that calls `CdGetSector`, itself or through one that only passes it on, and the launcher makes the stack larger by that much
(`sector_stack` in `launcher/patch.c`); a shared resident has the largest frame of all it serves.

`CdGetSector` copies as much as the sector has left, whatever count it gets. Games pass the bytes of a file's last sector
as words, and 0 if that sector is full (Ape Escape); the drive's DMA then delivers the sector and filler behind it.

libetc serves a VBlank that arrives during another handler itself, so our step does not see it: every tenth one during
a movie. `cd_stream_vblank` counts the lines since the last step and gives the credit for those too.

Streams run inside the VBlank interrupt, so each call may only take a limited number of screen lines
(`IRQ_BACKGROUND_LINES`). A movie player gets 38 more (`RING`): it does little else meanwhile. With less the movie
is slow, with more the decoder starves (Devil Dice, real PS1: 221 KB/s at 160 lines, 263 at 198, 245 at 214). The
curve has dips (190 lines: 230), so measure a new value and its neighbours. A game that loads through its callback
while it plays gets 50 lines less with bursts: they are fast enough, and the picture needs the time.

**The quiet time.** After its transfers the step keeps the lines quiet for 48 lines before the game reads the
controllers. For a movie that time is too good to waste, its decoder needs it. So `irq_quiet` masks the VBlank and
returns to the game; root counter 0 interrupts twice, 24 lines each, and `v2_irq.S` then lets the VBlank through. Two
interrupts because the counter is 16 bits wide. If the game uses that counter itself, the step waits as before. A game
that saves I_MASK in that time and restores it later turns the VBlank off again, but the counter with it on, which
puts it right. A game that sets the counter up for itself in that time (WCW Backstage Assault) ends it: at the next interrupt
of any kind `v2_irq.S` sees that the counter's target is not ours any more, and turns the VBlank on.

**Music comes later in the picture.** A program that waits for the VBlank in a loop of its own, not in libetc's `VSync`, has no
idle poll, so all reads are done in the VBlank step. For music that was 5 ms before the program saw its VBlank: 1.8 to read a sector, 0.6 to
write it to the CD controller, 2.8 to keep the lines quiet. Street Fighter EX2 Plus draws its character screen for almost a whole picture and shows it at the
next VBlank, finished or not: parts were missing in two pictures of three. So if a stream has nothing but sound (`cd_stream_vblank` returns 0x80 or 0x82),
the step only counts the VBlank, starts root counter 0 (`irq_quiet`, nine rounds, 107 lines) and hands the VBlank on. The counter's last interrupt runs
the rest of the step (`LATE`). By then the program's own VBlank work is over, the read ends more than 48 lines before the next VBlank, so
there is no wait, and it returns to the program directly. A program that uses the counter gets the music as before, and so
does one that turned the counter's interrupt off meanwhile, for that VBlank.

The same is done for everything but films while the screen is interlaced, with four rounds. Hello Kitty's Cube Frenzy and Kensei ask in their own VBlank handlers which field is
shown (`GetODE`) and wait for the other one. With our step in front that was the wrong one, the handler waited for a whole picture, the next VBlank was pending
when it was done, and the main program never ran again.

Kensei's handler takes 35 lines, longer than one round of the counter. The BIOS kernel looks at the root counters behind the program's
events: it acknowledged our counter's interrupt and returned from the exception at once, so libetc behind it never acknowledged the VBlank,
which came again, and the program's event for it twice. The kernel has a flag for that (`ChangeClearRCnt`). It is off from
the moment the VBlank is handed on to the counter's first round (`pv2_irq.acknowledge`; the launcher takes the address from the kernel's own function, since the
oldest consoles have it elsewhere).

**One place on the disc, one format.** The VBlank step and the idle poll of a movie player may ask for the same
sector within a line of each other. The card prepares three sectors for one format, so readers that disagree
throw away each other's sectors: Devil Dice once stood still for 12 seconds. `pv2_burst_step` picks the format from
the sector size alone, and the firmware lets two readers take turns.

## Modules

A disc may have 48 modules with an overlay and 16 without one (`PV2_MODULES`, `launcher/launcher.h`).

The disc's directory does not name all programs: about one game in twenty keeps some inside an archive file
(Ape Escape, Dead or Alive, Rageball). So `mmce_disc.py` looks at every sector and lists all programs in the image (blob
`PEXE`, see `ps1-mmce-image.md`); `read_programs` (`launcher/pack.c`) adds those that the directory does not have, and the
headers of all other files need not be read. An image without the list works as before.
`python3 ps1-mmce/tools/mmce_disc.py programs GAME.mmcd` adds it.

**Programs without a PS-X EXE header** (blob `REXE`, only with an overlay): plain files that the boot EXE reads and jumps to (Diablo, Madden NFL 2005). They are
analysed like modules; load address and entry come from the list. The first words at the entry become a jump to the module starter, so the
entry has to be the exact address at which the program is entered. An entry of 0 means a part of a program: it is patched only if that needs no starter
(a film player with the movie library alone).

**Programs inside programs** (blob `UEXE`): the text of a boot EXE that unpacks another one (Gran Turismo), or that only reads one from an archive (NHL 97). The
launcher analyses and starts the program inside.

**Checksums.** Some programs check their own bytes after the load: a CRC-32 in the header, a byte sum in the last word, or a CRC-16 behind `CRCF` at the end of
the file (Electronic Arts, 1996). `pack.c` writes the sum that fits the patched text (`tests/test_program_crc.c`).
Others keep the sum somewhere else (`sum_elsewhere`, `tests/test_program_sum.c`): the sum of the bytes in the table of the archive, one sector before the program
(Ark of Time); its sector is served with the new sum. Or the sum of the words as two instructions in a short start program (Warhammer: Shadow of the Horned Rat,
Andretti Racing). That program stays as it is, and the last word of the header, which nobody uses, makes up for our changes.

### With an overlay (SET_DISC_OVERLAY)

The pack holds only the sectors that patching changed, plus a table that says where they belong. The card
serves them in place of the originals. A module can be read by the boot EXE, by another module or by its
own overlay loader, and it always arrives patched. No resident needs to know about it.

The table has a fixed number of entries, one for each run of changed sectors. `make_runs` joins runs that lie close
together: the gap it accepts grows from 2 in single steps until the module fits into its share of the entries that are
still free. The first start writes every sector of every run at about 23 KiB/s, so a gap that is too large costs seconds.

**The head of the pack** is one more entry of that table: the first four sectors of the disc, which are empty on every
PS1 disc. Through the window (sector + 0x80000) `read_pack` finds there the names of the modules, what LoadExec needs
to know about each (`struct pv2_module_start`), the module starter and the disc record of a playlist. So a resident reads
its pack like the disc.

### Without an overlay

The pack holds every sector of every module, and the boot EXE's resident redirects its reads there. Reads
by a *module* are not redirected: its resident has no table, so it gets the unpatched original.

### Modules that need more room than their own code

A resident needs about 25 KB plus 3.6 KB of buffers. Few modules have that much dead libcd code, so parts
of the resident lie outside the module's text, in kernel RAM or in its stack window: its *segments*. A CdRead
of the module's file does not bring them. The *module starter* does (`payload/starter.c`, 3 KB, position
independent). It runs on the stack and has three entries:

| When | What happens |
|---|---|
| CdRead into RAM, then a jump | A copy of the starter lies somewhere in the module's text, over whatever was there. The first two words of the module jump to it. It copies itself onto the stack, reads the segments (what it covered is the last one), puts the two words back and starts the module. |
| BIOS LoadExec | The replacement (`pv2_load_exec`) finds the name in the pack and reads the text itself, with bursts if it can. For the sectors that hold its own code, and for the segments, it reads the starter onto the stack and jumps to its second entry. |
| BIOS LoadTest, Load | `pv2_load`: the header, or the header and the text. A program tests with LoadTest until the disc is ready, then calls LoadExec (The Lost World); its stub becomes a jump to `pv2_load` with an odd address for the header. |
| The module returns | See below. |

There is one more way: a module that is read with CdRead while the boot EXE stays in RAM may call the boot
EXE's resident through trampolines (`launcher/share.c`). A module without a `CdInit` of its own is a *part of the boot program* (`part_of_boot`: a menu with a film player in
FIFA). It has no RAM of its own and always uses that way.

A program may put its own functions into the library's callback variables without a call (libds does, and libcd's own `CdControl` clears
one of them for the time of a command). The resident uses the program's variables then, through two pointers (`pv2_sdk.sync_at`,
`cd_stream_config.ready_slot`). In a shared resident every trampoline of such programs sets the pointers to those of its own program; as
that takes more registers, they save the temporary ones too (`share_build`). All programs that share must be of that kind, the boot EXE
included. Star Wars Episode I needs it: its boot EXE and its film player both have libds.

`mark_readable` (`launcher/patch.c`) decides after the boot EXE is placed which modules can be read: no piece of
the boot resident outside the boot EXE may lie where the module goes. The others are refused and reported:
`MODULE ONLY BY LOADEXEC`, or `NO ROOM TO LOAD MODULE` with a warning on the screen. With an overlay the card
refuses the reads (guard mask), without one the redirect step does.

### Modules that return

Many programs play a movie or a logo in a module and go on when it returns (Nectaris, Breath of Fire III). The
module's segments have replaced pieces of the boot EXE's resident by then. So:

- The boot EXE's resident is placed with its data inside the boot EXE (`place_for_modules`, `home`). Only code and
  constants lie outside. They never change, and the launcher keeps a copy of them in the pack
  (`struct pv2_boot_image`), written again only when it differs.
- The module's resident gets `pv2_back` (`payload/v2_back.S`). The starter makes it the module's return address, if
  the sum over those places says that the boot EXE's resident is really there.
- The sum counts whole words, so every segment must end at one (`plan_segments`, `tests/test_segments.c`). A segment with an
  odd end left one to three bytes of an earlier program in RAM. Then the sum was wrong, and the film player of Pandemonium and of
  X-Men vs. Street Fighter stopped in the halt loop instead of returning.
- `pv2_back` reads the starter onto the stack. Its third entry brings the pieces back, then the exception vector and
  the jump at the module's entry (the module may be called again), and continues at the caller.

If any of this has no room, or if another program started the module, its return address is a halt loop: its
caller's resident is gone.

### Programs that are too large

The launcher patches a program between 0x80010000 (0x8000e800 for the few that begin there, `PV2_PROGRAM_LOW`) and its pack buffers at 0x801bb000. Two things share that room
with it: the module's record and the pieces outside its text. If there is little room, both get just what a usual resident
needs (`RECORD_LEAST`, `HI_LEAST`), so a program may have about 820 sectors in RAM (`PROGRAM_ROOM`). Larger ones exist, and
most of what they hold is working memory that was linked as zeros. So `load_program` (`launcher/pack.c`) leaves
the longest run of zero sectors out, the *hole*. The analysis sees the addresses of the whole program
(`struct pv2_target`: `hole_at`, `hole`; `image.h`). Syphon Filter 2 has 954 sectors, 149 of them are such a hole. No patch and no piece of the resident may lie in
the hole: the build of the pack stops if one does. A program that is still too large is refused.

A **boot EXE** of that kind, or one that lies over the launcher, is packed as the last module (`BOOT_PACKED`) and
started from there: `load_packed` reads the text up to the launcher. `hi_copy.S` clears the hole and all other RAM,
then the module starter reads the rest of the text, the part that lies over the launcher, and the segments. No
resident is shared with a module then (`share_off`).

The stack fields in the header of a boot EXE are not checked. The BIOS ignores them; only `SYSTEM.CNF` counts.
The header of a loaded program may hold rubbish there (Cheesy), or an address in a mirror of the RAM (Andretti Racing). The starter
then gives it a stack at 0x801f4f00.

### Load and Exec instead of LoadExec

A program that loads the next one with the BIOS's `Load` and starts it with `Exec` gets `pv2_load`: it copies the patched text from the pack. That does not
work if the new program lies over the one that asks. Namco Museum Vol. 4 copies a piece of code with both calls to a free place for it. The analysis finds
that piece (`exec_sites` in `image_facts.c`), and the launcher makes a LoadExec of it.

`Load` runs on the stack of the caller, which may have 700 bytes (the demo discs of Psygnosis): no large arrays there.

### The boot EXE again

A module can start the boot EXE again. If the disc has modules, the boot EXE is packed as the last one of
them, and so is every copy of it on the disc. Exception: its resident is shared with a module.

## What is kept in the image

| Blob | Content | Valid for |
|---|---|---|
| `PV2P` | module pack | the index that names it |
| `PV2I` | module list, table and everything the boot EXE's plan needs to know about the modules | this launcher build, directory, boot EXE position, kernel setup and card abilities |
| `PV2F` | facts of the boot EXE | this launcher build and this program text |

The index is emptied before a pack is written and filled last, so an interrupted write leaves no usable
index. Values that change from start to start (file handles, SIO rate) are written into the
modules' residents again when they differ.

Layout of `PV2P`: with an overlay the table (`OVL1`, see `ps1-mmce-disc.md`) at offset 0; the start values;
below the names, for a playlist, the disc record (`struct pv2_disc_record`); then the boot resident's pieces (`struct pv2_boot_image`); from 4096 - 128 the names of the modules
(hash) and where their records are; at 4096 the starter (3 KB) and behind it 32 bytes for each module (`struct
pv2_module_start`); at the end 32 KB for the bytes of the boot
resident's pieces, if a module may return; from 8192 per module its sectors (all, or the changed ones) and its record (`struct pv2_module_record`: what BIOS
Exec needs, the segments and their bytes). Offsets of sectors are multiples of 2048.

## Memory while the launcher runs

| Range | Use |
|---|---|
| 0x80010000–0x801bafff | module being patched, later the boot EXE; at the top `PV2PAYLD.BIN`, until a program needs the room |
| 0x801bb000–0x801bffff | calibration buffers; then the pack table, the index and the sector sums (`PACK_BUFFERS`) |
| 0x801c0000–0x801f0bff | launcher. The linker script stops the build if it grows beyond this. What runs only before the first program is looked at (`EARLY`) lies where the plan is made later (`PLANNED`). |
| 0x801f0c00–0x801f7fff | layout workspace; the stack window of the game |
| 0x801f8000–0x801fcfff | launch request at start, then the detection workspace |
| 0x801fd000–0x801fefff | launcher stack |
| 0x801ff000–0x801fffff | tables of the pack (`VALUES` in `launcher/pack.c`), then the last step of the start |

A boot EXE that reaches into the launcher is patched below it and moved just before the start.

The last step (`start_boot`, `launcher/hi_copy.S`) runs at 0x801ff000. It clears all RAM from 0x80010000 on that
holds neither the boot EXE nor the resident. Some games depend on that: Williams Arcade's Greatest Hits copies
the code that starts its next program one instruction short and runs what lies behind it, at 0x801f0024. With our
leftovers there it hung, and only on the start that built the pack. One word is set again: the BIOS leaves the rest of its own stack
below 0x801fff00, and Cheesy goes through a list there that only ends at such a word (0x801ffba4). A large boot EXE
(`BOOT_PACKED`) does not get it: the module starter lies there, from 0x801ff000 on.

## Rules for changes

- Every build is checked for instructions the PS1 does not have and for load delays, also across branches
  (`tools/verify_isa.py`). The payload build lets LLVM fill more branch delay slots than it does by default. That
  can create a load delay fault, which `load_delays` in `payload/build.py` repairs with a `nop`.
- `payload/peephole.py` then goes over LLVM's assembly: offsets move into the loads and stores, and useful instructions
  into delay slots. That makes the payload 4 % smaller. `tests/test_peephole.py` runs every function before and
  after it in a small CPU model, along all its branches, and compares every store and call.
- All state of the stream code is in one structure (`stream_state`), that of the command hooks in another (`cd_state`): one
  address in a register instead of many.
- The stream resident is tight. After a payload change compare its size and look for new `NO ROOM` messages
  over many games, not one. The first thing a game loses is the idle poll (`VSYNC IDLE POLL: OFF`): 100 bytes more
  cost it in about one game of ten.
- PCSX-Redux looks for interrupts only at branches. Code that opens a short window for interrupts must be
  tested on a console.
- **The launcher must not read card data over the loaded boot EXE.** Between loading it and the start, `reread` and stack
  buffers are free, the module scratch area is not. Twice a file was read into it there (`refresh_values`,
  `keep_boot_image`), and the damage showed only in large programs.
- Test with whole games, not only with starts: 20 real faults showed only in runs of whole discs. Compare with an unpatched run before looking for a fault here:
  Tekken 2 and Parasite Eve II also stop without the patch in PCSX-Redux.
- A test with random input proves little about one game: before looking for a fault, run it again with other input (`Resident Evil`, `Omega Boost` and six more only looked dark).
- The launcher has less than 1 KB left (`launcher/build.py` prints its end; the limit is 0x801f0c00). Large buffers that are needed only for a
  moment belong into the ranges above, not into `.bss`.
