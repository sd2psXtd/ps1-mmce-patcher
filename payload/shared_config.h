/* SPDX-License-Identifier: MIT
 * What the launcher writes into a resident (launcher/patch.c install) and the resident reads. Both sides take the
 * places from here: the launcher writes a field with SET(), never at a number of its own.
 * All fields are words for the launcher; an address (uintptr_t) is one on the PS1, but not in the tests on a computer. */
#ifndef PV2_SHARED_CONFIG_H
#define PV2_SHARED_CONFIG_H
#define PV2_IRQ_NEXT 4             /* offsets in struct pv2_irq, for v2_irq.S; checked below */
#define PV2_IRQ_ACKNOWLEDGE 40
#define QUIET_CYCLES 25800         /* 0.76 ms of root counter 0: a round of the quiet time (irq_quiet, v2_irq.S) */
#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>
#include "burst_rate.h"
#include "starter.h"

/* The image: which file, and where the user data is in it. Magic: PV2_CONFIG_MAGIC. */
struct mmce_config { uint32_t magic, slot, fd, stride, user_offset; };

/* Values of one start (for modules in the pack: written there again at every start). baud: calibrated by the launcher,
 * raised by read_result. ack: always SIO_BLOCK_ACK_LAST, the only payload mode there is. pack_fd: handle of the pack.
 * burst: for pv2_burst_step: handle of the mounted disc (bits 0-3), trouble at the burst rate in use (4-13), number
 * of that rate (14 and up). ladder: the rates (burst_rate.h).
 * From `failures` on it is the resident's own (read_result, burst_count): here it takes less code than elsewhere. */
struct pv2_session { uint32_t baud, ack, pack_fd, burst; uint16_t ladder[BURST_LADDER]; uint32_t failures, good; };
#define PV2_SESSION_BYTES ((uint32_t)offsetof(struct pv2_session, failures))   /* what the launcher knows */

/* The read path: pv2_file_step for a byte-addressed image file, pv2_sector_step for a mounted disc
 * (ps1-mmce-disc.md; fd = disc handle, offsets lba * 2048 + n), or a step in front of it. */
typedef int (*pv2_read_step_t)(unsigned, uint8_t, uint32_t, void *, uint32_t, int);

/* Modules that are served from the pack, only without a disc overlay (pv2_redirect_step). pack_offset 0: refused. */
struct pv2_redirected { uint32_t lba, count, pack_offset; };
struct pv2_redirect_table { uint32_t count; struct pv2_redirected e[PV2_REDIRECTS]; };

/* For the replacement of LoadExec. */
struct pv2_exec {
    pv2_read_step_t step;          /* how a text and the head of the pack are read: from the disc, or (pack) from the pack */
    uint32_t pack, low, high;      /* what of this resident may lie in a module's text: [low, high) */
};

/* What the resident knows of the disc. */
#define CD_DISC_MAGIC UINT32_C(0x3144434d)
#define CD_DISC_TRACKS 99
struct cd_disc_config {
    uint32_t magic;
    uint32_t scratch, scratch_capacity;
    /* pv2_subq_find's address (own chunk, placed only for a disc with overrides) */
    uintptr_t subq_find;
    /* From here on it tells of the disc: a change of the disc replaces it (struct pv2_disc_record). */
    uint32_t count, lead_out, data_sectors;
    uint8_t region[4];
    /* Subchannel Q overrides (LibCrypt, the image's Q table): first and last
     * overridden LBA; a GetlocP inside that range asks the device
     * (GET_SUBQ_AT). */
    uint32_t subq_first, subq_last;
    /* Last: the launcher leaves out what the disc does not have (pv2_payload_tracks). */
    uint32_t track_lba[CD_DISC_TRACKS];
};

/* Streams (v2_stream.c). The addresses of functions are of those in chunks of their own; 0: not placed. */
#define CD_STREAM_MAGIC UINT32_C(0x5354524d)
struct cd_stream_config {
    uint32_t magic;
    uintptr_t buffer;
    uint32_t capacity;
    uint32_t read_mode;    /* what CdRead adds to the mode it is asked for: CdlModeSize1, or nothing (launcher) */
    uintptr_t ready_slot;   /* the ready callback: ours, or the program's CD_cbready if it sets that itself (launcher: image_facts.h) */
    /* the game's kept stream library (launcher, from detection): installed
     * as data / ready callbacks by CdRead2_95 (v2_stream.c) */
    uintptr_t st_data_ready, st_interrupt;
    uintptr_t ds_reading;   /* libds: the word that is 1 while a DsRead runs, else a word never 1 (launcher) */
    uintptr_t overlay_check;   /* cd_overlay_check, 0: no room, and the program has the movie player itself */
    uintptr_t audio;   /* cd_stream_audio, 0: a disc without audio tracks */
    uintptr_t mdec;   /* cd_stream_mdec, 0: no room */
    uintptr_t sound;   /* cd_stream_sound, 0: no room, or a drive without Sound Map (emulators) */
    uint32_t music;    /* 2: sound is cd_stream_music, 0: it is not, so audio tracks are silent */
    uintptr_t skip;    /* cd_stream_skip, 0: no room */
    uint16_t sector_lines[2];   /* lines in 53.3 ms, in 1/16, with 60 and with 50 pictures a second: the console's video clock (launcher) */
    uintptr_t pace;    /* cd_stream_pace (with mdec), 0: the program has Sony's movie player */
};

/* The VBlank interrupt (v2_irq.S). `next` is the resident's: the handler that was there. own: ranges of kernel RAM
 * that the resident lies in, where a VBlank interrupted it and not the BIOS. acknowledge: the kernel's flag for root
 * counter 0 (kernel_ram.c counter_flag). */
#define PV2_IRQ_OWN 4
struct pv2_irq { uint32_t stack_top, next; struct { uint32_t start, end; } own[PV2_IRQ_OWN]; uint32_t *acknowledge; };

/* Callbacks that go on in another thread (mmce_pipe.c). The launcher sets `tick` only. */
struct pv2_threads { void (*tick)(uint32_t); uint32_t *next, *runs; uint32_t rounds, *kept; };

#if __SIZEOF_POINTER__ == 4
_Static_assert(offsetof(struct pv2_irq, next) == PV2_IRQ_NEXT && offsetof(struct pv2_irq, acknowledge) == PV2_IRQ_ACKNOWLEDGE, "v2_irq.S");
#endif
#endif
#endif
