# What games taught us

Many rules in the code exist because one game, or one measurement on a console, needed them. A comment in the code gives the rule and
one example; this document has what was seen. [DESIGN.md](DESIGN.md) explains how the parts work together, and has the long
stories of films and of the disc's sound.

Before you remove a rule that looks pointless, look here. Before you add one, compare with an unpatched run of the game.

## The bus

Card and controllers share the lines of SIO0. Code: `payload/mmce_pipe.c`.

| Seen | Rule |
|---|---|
| A controller that has just seen a card transaction may not answer: a BlueRetro on a console missed 25 % of the polls 0.2 to 2 ms after a transfer, none after more than 2 ms (sd2psx statistics, 2026-11-25) | `PAD_QUIET_LINES`: nothing in the last 3 ms before a VBlank |
| The controller in the card's port sees the address byte of every selection too. At the speed of our transfers a wireless receiver may read it wrong, and lose its way (suspected: Retro Fighters Defender Pro; fine in the menu and the link test, which always sent it at 250 kHz, not in games, at no speed) | `0x81` goes at the rate of controllers, the rest of the selection fast (`begin_transaction`, `starter.c`). 32 us a request |
| The card ACKs the last byte of a block up to 1 ms late if its SD card is slow. With a fixed pause 0xFF was read for "available", and the retry dropped what the card had read ahead | that byte waits for its own ACK (`receive_payload`) |
| The MiSTer core waits 60,000 cycles (1.8 ms, 28 lines) for the ACK of a byte that never gets one. That was three quarters of every transaction | the terminator is not clocked (`finish_transaction`) |
| Silent Hill's card check failed when a step ran between its parts, or an interrupt of the card driver came during a step. It tried again for 40 s and wrote the card's test frame 63 each time | `card_quiet`, and interrupts are off during a step |
| Need for Speed III: `firstfile` on `bu00:` never returned after a tick inside the BIOS | no tick while the BIOS runs (`game_code`) |
| Need for Speed III: "save failed" while music played. The BIOS needs 9 ms for a sector in its VBlank handler | `pv2_bus_taken` in `payload/v2_idle.S` |
| A step of usual size on a slow place of the SD card ran into the next VBlank. The handler of Hello Kitty's Cube Frenzy waits for the other field and never came out of it again | `burst_end`: a request ends with the piece after that line |

## When reads run

The idle poll in VSync, the program's own polls and the VBlank tick share the work (`payload/mmce_pipe.c`).

| Seen | Rule |
|---|---|
| Steps of a fixed 1 or 2 KiB ran once a frame or never: on a MiSTer a byte costs 11 us at reload 0x0C, a sector more than a frame (the stream of Need for Speed III; Spyro: Year of the Dragon reads 256 sectors and needs 0.68 a frame) | steps are sized from the measured cost (`step_bytes`) |
| Killing Zone and Granstream Saga reach their VSync late in every frame and never call `CdReadSync`: one `CdRead`, then nothing | at least 256 bytes a step |
| NHL Powerplay 98 calls `CdReadSync(1)` a thousand times a frame without reaching its VSync, and its frame counter stands still while it loads | the idle poll only serves a read if it runs between two polls (`seen`) |
| Castlevania: Symphony of the Night loaded at 8 sectors a second: with the resident in kernel RAM every VBlank after an idle step was refused | `idle_restore_point` |
| X-Men vs. Street Fighter clears memory in the BIOS for 100 ms, and its music had a gap each time | a ROM function that returns to the program counts as the program |
| Need for Speed III's races ran at 0.7 of their speed with 160 lines of transfers in every frame | transfers in the tick only if the idle poll made no step for two VBlanks |
| BursTrick's film player waits in VSync too: 44 sectors a second of 150 | not so for films |
| Spyro: Year of the Dragon gives a read its sectors + 120 VBlanks and then starts it again | a `CdRead` that nobody serves gets the time of a waiting program |
| Rayman waits 200 times while the BIOS swallows every VBlank (InitCARD, StartPAD) and lives on the timeout of VSync. With our call in the loop that took 0.5 s instead of 0.03 | `IDLE_PASSES` in `payload/v2_idle.S` |

## One tick for each VBlank

`pv2_irq_tick` in `payload/mmce_pipe.c`, `payload/v2_irq.S`.

- **The same VBlank comes again** if the kernel serves another interrupt first and returns: a sound driver on root counter 2 has 120 or 240 a second.
  With a second tick the counter was due again, and so on: Syphon Filter 3 stood still in its first film. Dance Dance Revolution brings one up to six times.
- **A handler of the program may open the interrupts itself**, and be interrupted before the original one saw the VBlank (Jackie Chan Stuntmaster). That is not the
  same place, but right behind a `mtc0` to SR.
- **Street Fighter Alpha 3** resets root counter 1 at every VBlank and waits in a loop of three instructions: the lines and the place always say
  "the same". So only a tick that did something is followed by a skipped one, never two in a row.
- **Need for Speed III** waits in a short loop while its callback loads. The tick ended less than 40 lines before the next VBlank, which was taken for the
  same one: every second VBlank was lost. Its callback also registers itself again after each sector, and was taken for one that only sets a flag. From the
  start to the menu it took 24 s, with both corrected 16; the drive takes 18.5 (emulator).
- **Final Fantasy VIII's films** ran at half their speed when the place of a tick's first part was compared, for the program had run meanwhile. After a tick that
  went on later, the place of its last part counts.

**The exception vector.** Knockout Kings 2000 and 2001, Tomb Raider II and III install their own after `CdInit`. The tick then stopped, and Knockout Kings
waited for ever for the callback of its Setloc: `irq_attach` takes the vector over again. Jackie Chan Stuntmaster and MTV Sports go on to the four words
they found there, which were ours: hence two entries. Sony's light gun library (Project: Horned Owl) goes on to ours right behind its own code
and must stay in front, as it reads the beam's place first.

**The quiet time** ends early in two cases. The BIOS's StartCard turns the VBlank on (Road Rash Jailbreak): it never got to the original handler, and
the game never went on. WCW Backstage Assault sets the counter up for itself.

**The time between two sectors.** A drive's come 6.7 ms apart. Soul Blade waits in a loop for so many sectors and then sets the next address and
count: with two sectors in one tick it was too late and waited for ever. Guardian of Darkness has one buffer and copies every sector out of it byte by byte: 14
lines, so one round of the counter was too short.

**Registers and stacks.** Kurt Warner's Arena Football Unleashed exchanges `$k1` with `$sp` in its task switcher, so `$k1` is kept. The deepest use of
the tick's stack that was measured: Need for Speed III 720 bytes, Primal Rage 428, PO'ed and Discworld 368 (2026-12-05).

**I_MASK is never restored.** Need for Speed III changes it in a callback. An old mask written back left a timer's interrupt on that nobody handled any
more: "unresolved exception".

## Films

- **How many lines a film gets** (`IRQ_BACKGROUND_LINES` and `RING`). Devil Dice on the console, KiB/s; full speed is 305:

  | Lines | 160 | 170 | 182 | 190 | 194 | 198 | 202 | 214 |
  |---|---|---|---|---|---|---|---|---|
  | KiB/s | 221 | 227 | 255 to 263 | 230 | 249 | 263 | 259 | 245 |

- **One buffer or two for the MDEC** (`cd_stream_mdec`). BursTrick has two and fell from 148 to 89 sectors a second when it had to wait. Street Sk8er's
  short transfers begin and end between two looks, always those of the same buffer; the end address is still in the register.
- **A film player of the program's own** is known by the end of the MDEC's output interrupts (Final Fantasy VIII). Star Gladiator and Power Diggerz have none: there it is sound that
  comes with data the program takes. The idle poll had given them some steps, and the film only two thirds of its sectors.
- **The header by hand.** In the whole-sector mode `StCdInterrupt` reads 12 bytes from the drive's data register before its DMA. When they were not
  counted, each header check of Tony Hawk's Pro Skater 2 failed.
- **The data callback after the header.** It marked the place of a rejected header as filled. The ring stayed full, and the decoder of Need for Speed III
  ran past the end of RAM on a frame that was not there. The sixth argument of `dma_execute` tells if it is wanted.
- **The last frame.** Mortal Kombat Trilogy waits for it. A sector for which the ring has no place is kept, not dropped.

## Commands and callbacks

`payload/v2_sdk.c`, `payload/v2_stream.c`, `payload/v2_disc.c`, `payload/libcd/`.

- **The error in `CdStatus` is the last command's, not the first byte of its reply.** That is the track after `GetlocP` and the minute after
  `GetlocL`. Spyro 2 asks for the position in every frame, took track 1 for an error and began its music, and every dialogue, again twice
  a second: silence, and no talking.
- **A callback after `CdControlF` returned.** Spyro sends Setloc and only then waits for its callback; one that came inside the call was never seen. Parasite Eve
  II sets the callback right after the command. Gran Turismo 2 takes the size of its reads from the result its callback gets for GetTD, read 0 and never
  finished.
- **Commands from a callback.** Legend of Legaia chains Setloc, Setmode and the read from its sync callback.
- **The end of the command before.** Blast Radius pauses in its ready callback, seeks at once, and took the end of the Pause for that of its seek. Armored Core: Master of
  Arena sets a callback between Setmode and SeekL, and means the seek.
- **`CD_flush`.** Resident Evil 2 (Dual Shock version) flushes right after libds has sent a command from the VBlank callback; the library then waited for the answer for
  ever. Street Skater sends Pause, flushes and sends Pause again. Told of the first one, libds sent the next read, and the second Pause ended that.
- **`WaitEvent`.** Wipeout waits for the event that libcd's default sync callback posts.
- **CdMode after a search.** Tobal 2 looks for its own speed bit there. Without it, it waits for three pictures that it does not count yet.
- **Setmode in a running stream.** Lilo & Stitch changes to XA with the filter (0xc8) and waits for its ring buffer; the stream must not stop.
- **When the data callback comes.** Croc counts its sectors there, never within a read started since. Army Men 3D fetches the header first and the data in the callback.
- **CdReadBreak** puts back the callbacks that `CdRead` found (Grudge Warriors, libds).
- **What is left on the stack.** Soviet Strike's file search tests a name on its stack before anything was written there. With the directory name of the call before still
  in place it looks for the directory in itself, and the game jumps into an overlay that was never loaded.
- **Small stacks.** A buffer of 2 KB on the caller's stack ran into the thread data of My Disney Kitchen.
- **Files in audio tracks.** Tekken 2 looks up `TEKKEN2.DA`. 16 Tales looks up a directory, `\\MOVIES`.
- **The first sector of a film** is read whole, for the size of its pictures, by Sheep Raider and Danger Girl.
- **Tracks.** Rascal starts when a report has told it of its track.

### How the drive behaves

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

## Programs and memory

What the analysis and the launcher look for (`image_facts.c`, `crt0.c`, `libcd_detect.c`, `launcher/`).

- **RAM that looks free.** MediEvil calls `InitHeap(0x801d4fdc, 0x623020)`: the heap runs past the end of the real RAM. Breath of Fire III does the same. Tony Hawk's Pro Skater
  2 has an allocator of its own up to 0x801fe000. Castlevania: Symphony of the Night builds 0x801f0000 with a lui alone. Metal Gear Solid keeps the
  kernel's heap at 0xa000e800, Monster Rancher makes a new thread table in it, Space Hulk asks for 16 threads, Wing Commander IV writes to 0xa000f700.
- **Start-up code behind the data.** Marvel vs. Capcom links the functions that only its start needs, `CdSearchFile` among them, 383 KiB behind the rest
  of libcd, and loads characters over them. A piece of the resident lay there: crash at the first fight. (`start_part` in `libcd_layout.c`;
  Darkstalkers 3 has 94 KiB between its two parts and uses both.)
- **SetConf first.** Dead or Alive asks for 0x16 events. One of its modules lay at 0x8000e900, which was no longer free after SetConf. Its boot EXE also claims that place itself, so
  the modules are packed again.
- **SetConf resets the root counters.** On a MiSTer the next card read failed, and every game stopped at the volume descriptor.
- **The stack comes from `SYSTEM.CNF`.** Rayman 2 (USA) keeps 0x801f8600, just above its data, and crashed with the 0x801ffff0 of its header.
- **Leftovers in RAM.** The programs of Williams Arcade's Greatest Hits copy the code that starts the next one to 0x801f0000, one instruction short, and run whatever is behind it.
- **Null pointers.** Dead or Alive takes the first word of RAM for a pointer to a list wherever a costume has none: at 3 is a zero, at 0x3c1a0000 nothing.
- **Best fit.** Spyro: Year of the Dragon had 81 bytes to spare in total and found no place for a small chunk, as others had split the large gaps.
- **Functions without neighbours** (Psy-Q 4.6 and 4.7: one object for each). None of Gran Turismo 2's callback setters was found, nor the `CdStatus` that NHL Championship 2000 asks for the
  motor after every read. Soul Reaver's `CdStatus` passed for `CdMode`. Tenchu 2 waits for its music until `CdLastCom` says GetlocP. In Test Drive 6 libetc's `SetVideoMode`
  lies where a setter should.
- **Numbers that look like addresses.** 0x8005405d kept `CD_cw` alive in 20 programs. 0x80020009 is a factor. Ninja copies a BIOS patch up to the start of a library function.
  Rescue Shot clears 0x1910c.
- **Sharing a resident** (`launcher/share.c`). Bushido Blade 2's film player leaves the boot EXE alone and comes back to it. Every module of Real Bout Fatal Fury loads over it, so
  there the room is better used for the idle poll. NHL 98's modules have pieces in the kernel's RAM.
- **Checksums.** Sheep Raider, Ark of Time and Electronic Arts' games of 1996 read a program again until its sum is right.
