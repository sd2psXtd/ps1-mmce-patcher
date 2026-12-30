/* Streams: CdlReadN / CdlReadS, CdReady, CdGetSector, the ready and data callbacks, the sound of the disc and films.
 * docs/DESIGN.md, Streams, has the reasons. From the Crash 2 proof of concept's sdk_stream.c.
 *
 * Called from the VBlank tick and the idle poll (mmce_pipe.c). Sectors come from the raw image (stride 2352), so the
 * modes with 2340 and 2328 bytes have real headers. */
#include "pv2_stub.h"
#include "sdk_stream.h"
#include "hooks.h"
#include "mmce_transport.h"
#include <limits.h>

extern void worker_invoke_callback(cd_stream_callback_t, int, uint8_t *);
void pv2_sdk_deliver(void (*invoke)(void (*)(int, uint8_t *), int, uint8_t *));   /* v2_sdk.c */
#include "disc_services.h"

/* The state in one block, behind one register the compiler cannot see through: else it builds the address of every
 * variable again, and the resident is short of room. */
struct stream {
    cd_stream_callback_t ready_callback;
    cd_stream_data_callback_t data_callback;
    int data_pending;
    volatile unsigned active, pumping, dispatching;
    unsigned offset, available, consumed, sector_bytes;
    int next_lba, delivered_lba;   /* delivered: the last sector read, data or audio */
    int stream_error, ready_event;
    int held;              /* completed sector, ready event not yet announced */
    /* Pace of a ring player (below): the sectors the drive would have delivered by
     * now, in 1/4800 s: a VBlank adds 80 (PAL 96), a sector takes `cost`. */
    int credit;
    int audio_lba, audio_gap;   /* the last XA audio sector; how far behind the one before it */
    unsigned vblank_seq, fired_seq, held_vblanks;
    uint32_t st_checked, st_site, st_jump;   /* cd_overlay_check */
    /* Setmode bit 6 (XA-ADPCM): the drive plays real-time audio sectors (submode Audio | Real-time) and does not
     * report them as data. cd_stream_sound plays them, or they are skipped. In the modes with 2048 and 2328 bytes the
     * headers are read too then (raw image only). */
    uint8_t xa_enable;
    uint8_t cost;          /* of a sector: 64, at double speed 32 */
    /* Not 0: sectors at the drive's rate (fire_held). RING: a movie, the lines it gets
     * on top (mmce_pipe.c irq_work); bit 0: the ready callback took data itself. */
    uint8_t ring;
    uint8_t asked;         /* CdReady had nothing to tell: the program is done with the last sector */
    /* cd_stream_stop clears these four at once */
    uint8_t sound;         /* the sector at next_lba is sound that plays: the rest of it comes too (1), and waits for its turn (2) */
    uint8_t sounds;        /* the last sound played: the next one is expected whole */
    uint8_t told;          /* the event of report[], 0: none */
    uint8_t taken;         /* what cd_stream_told tells */
    unsigned taken_seq;    /* vblank_seq when the program last looked at a sector */
    unsigned read_seq;     /* ... at the last sector read, or the start of the stream */
    uint32_t film;         /* the last sector of a film that was taken: what it is, and the number of its frame, as a sum; */
    unsigned film_seq;     /* and when */
    uint16_t vblank_line;  /* root counter 1 at the last tick */
    uint16_t clocked;      /* it counts lines: so many are believed at once, else 0 */
    unsigned clock;        /* the time of the last tick, in lines */
    int vblank_count;      /* and the program's own count of VBlanks */
    /* CD audio (cd_playing): from next_lba on since play_seq; its track; the ten sectors of the last report. */
    unsigned play_seq;
    uint8_t play_track, play_part;
    uint8_t report[8];
    uint8_t got;           /* vblank_seq when the program last took data of a sector */
    uint8_t header;        /* a sector was read since the position was set: GetlocL has something to tell */
    uint8_t left;          /* so many sectors in a row, told to the program in a stream with sound, it did not touch */
};
#ifndef RING
#define RING 38u
#endif
_Static_assert((RING & 5u) == 4u, "cd_stream_vblank and irq_work know a film by bit 2, a load through the ready callback by bit 0");
#define HOLD_VBLANKS 60u
#define LEFT_ALONE 6u   /* then the others are not held for it either: data between music that nobody wants (Trick'n Snowboarder: half
                         * of the time went by, and the music had gaps) */
enum { MOST = 256 };   /* credit */
#define FLAGGED 9u      /* four rounds of 0.76 ms, and the tick goes on */
/* mmce_pipe.c: libetc's count of VBlanks, once seen; does root counter 1 count the lines? */
extern const volatile int *idle_vcount;
extern unsigned pv2_line_clock(void);
static struct stream stream_state = {.sector_bytes = 2048, .cost = 64, .fired_seq = ~0u};
volatile struct cd_stream_config cd_stream_config = {.magic = CD_STREAM_MAGIC, .read_mode = 0x20, .ready_slot = (uintptr_t)&stream_state.ready_callback,
    .sector_lines = {13427, 13334}};
#define DISC_FD (*(const volatile uint8_t *)&mmce_config.fd)   /* the low byte of the word: no mask */
#define STREAM struct stream *s = &stream_state; __asm__("" : "+r"(s))
#define KEEP(v) __asm__("" : "+r"(v))   /* one register, one test: the compiler would rather make copies of the paths */
#define VBLANKS ((*(volatile uint32_t *)0xbf801814u & (1u << 20)) ? 50 : 60)
/* debug counters (PV2_DEBUG_MORE status line): ready events fired, CdGetSector
 * words served, sectors completed without a ready callback */
#ifdef PV2_DEBUG_MORE
#define DBG(x) x
#else
#define DBG(x)
#endif
#ifdef PV2_DBG_FIRE   /* diagnostic: [0] fired at a VBlank << 16 | refused there; [1] busy there << 16 | fired elsewhere */
volatile uint32_t pv2_dbg_fire[2];
#define FIRE_DBG(x) x
#else
#define FIRE_DBG(x)
#endif
#ifdef PV2_DBG_MOVIE   /* movie frames; VBlanks with: a sector held for the MDEC, its input at work; lines in steps; given up; buffers */
volatile uint16_t pv2_dbg_movie[10];   /* 8: VBlanks with a sector that the ring did not take, 9: with all the credit there is */
volatile uint32_t pv2_dbg_lap[4];   /* two transfers with something in common: from, to; address, to */
#define MOVIE_DBG(...) __VA_ARGS__
#else
#define MOVIE_DBG(...)
#endif
volatile struct pv2_dbg_stream pv2_dbg_stream;
#ifdef __clang__
#define PV2_COLD __attribute__((noinline, minsize))
#else   /* tests on this computer */
#define PV2_COLD __attribute__((noinline))
#endif
#include "st_dma_match.h"

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdReady, cd_ready)
PV2_STUB(CdGetSector, cd_get_sector)
PV2_STUB(CdGetSector2, cd_get_sector2)
/* over the v2_sdk.c state wrappers: these drive the stream callbacks */
PV2_STUB_PRIO(CdReadyCallback, cd_ready_callback, 1)
PV2_STUB_PRIO(CdDataCallback, cd_data_callback, 1)
PV2_STUB_PRIO(CdReadBreak, cd_read_break, 1)
PV2_STUB(dma_execute, pv2_dma_execute)
int pv2_dma_execute(int channel, void *madr, int unused, int words, uint32_t chcr, int sync, int extra);
/* CdRead2 of 1995 (learned object SYS_95) drives the CD controller through CD_cw itself, so it is replaced; later
 * ones use CdControl and stay. Same steps: Setmode; with the stream bit (0x100) the stream library's
 * data_ready_callback becomes the data callback and StCdInterrupt the ready callback; then ReadS. 1: done, 0: failed. */
PV2_STUB(CdRead2_95, pv2_cd_read2)
int cd_control(uint8_t cmd, const uint8_t *param, uint8_t *result);
int pv2_cd_read2(long read_mode) {
    uint8_t param[4] = {(uint8_t)read_mode, 0, 0, 0};
    if (!cd_control(0x0e, param, 0)) return 0;
    if (read_mode & 0x100) {
        if (!cd_stream_config.st_data_ready || !cd_stream_config.st_interrupt) return 0;
        cd_data_callback((cd_stream_data_callback_t)cd_stream_config.st_data_ready);
        cd_ready_callback((cd_stream_callback_t)cd_stream_config.st_interrupt);
    }
    return cd_control(0x1b, 0, 0) ? 1 : 0;
}

static __attribute__((noinline)) cd_stream_callback_t get_ready(void) { return *(cd_stream_callback_t *)cd_stream_config.ready_slot; }   /* five users */
__attribute__((noinline)) cd_stream_callback_t cd_ready_callback(cd_stream_callback_t callback) {
    STREAM;
    cd_stream_callback_t *p = (cd_stream_callback_t *)cd_stream_config.ready_slot;
    cd_stream_callback_t old = *p;
    s->ready_callback = old;   /* for CdReadBreak if the program has its own variable; else overwritten here: */
    *p = callback;
    if (callback != old) s->ring = 0;   /* one that takes data may set itself again each time (Need for Speed III) */
    return old;
}
/* CdReadBreak: every version ends in a CdlPause, which cancels the read here; no read callback follows. After a film
 * the library puts back the callbacks that CdRead found: libds needs its ready callback again (Grudge Warriors). */
int cd_control_f(uint8_t command, const uint8_t *parameter);
int cd_read_break(void) {
    cd_stream_callback_t *p = (cd_stream_callback_t *)cd_stream_config.ready_slot;
    cd_stream_callback_t kept = stream_state.ready_callback; KEEP(kept);
    if (*p) *p = kept;   /* 0: the program took it out itself. Our own variable: no change */
    return cd_control_f(9u, 0);
}
cd_stream_data_callback_t cd_data_callback(cd_stream_data_callback_t callback) {
    STREAM;
    cd_stream_data_callback_t old = s->data_callback; s->data_callback = callback; return old;
}
/* Where the head is; a playing one goes on by 75 sectors a second (VBlanks: 60 or 50). */
static int head(void) {
    STREAM;
    if (s->active) return s->delivered_lba;
    const unsigned time = CD_PLAYING ? s->vblank_seq - s->play_seq : 0u;
    return s->next_lba + (int)(time + (time >> (VBLANKS == 50 ? 1 : 2)));
}
void cd_stream_play(int track) { if (cd_stream_config.audio) ((void (*)(int))cd_stream_config.audio)(track); }
void cd_stream_stop(void) {
    STREAM;
    if (!s->active) s->next_lba = head();
    else if (s->available - s->consumed >= 2048u) s->next_lba = s->delivered_lba;   /* read, but the program has nothing of it yet */
    cd_playing = 0;
    if (s->active | s->offset) crash_mmce_cancel_read();
    s->active = 0;
    s->offset = s->available = s->consumed = 0; s->ready_event = 0; s->held = 0; s->sound = s->sounds = s->told = s->taken = 0;
    s->left = 0;
}
#ifndef CD_PUT   /* the test has a model of the controller */
#define CD_PUT(reg, value) (cd[reg] = (uint8_t)(value))
#define CD_GET(reg) cd[reg]
/* a byte of sound at a CPU cycle whose lowest bit is `parity`: mult takes 6 cycles for 0 and 9 for 0x800 */
#define CD_PUT_AT(parity, value) __asm__ volatile(".set push\n\t.set noreorder\n\tlw $t9,0x1054-0x1800(%0)\n\tnop\n\tsrl $t9,$t9,11\n\t" \
    "xor $t9,$t9,%1\n\tandi $t9,$t9,1\n\tsll $t9,$t9,11\n\tmult $t9,$t9\n\tmflo $t9\n\tsb %2,1(%0)\n\t.set pop" \
    :: "r"(cd), "r"(parity), "r"(value) : "$25", "hi", "lo", "memory")
#endif
/* Every way into the program's code. The two routines of Sony's movie library, StCdInterrupt and the one after its DMA, leave the
 * controller at a data sector, or at nothing, and what it has of sound stops at the end of the sector that plays: it goes on here. */
static __attribute__((noinline)) void call_program(cd_stream_callback_t callback, int event, uint8_t *result) {
    STREAM;
    s->dispatching = 1;
    worker_invoke_callback(callback, event, result);
    s->dispatching = 0;
    volatile uint8_t *cd = (volatile uint8_t *)(uintptr_t)0xbf801800; __asm__("" : "+r"(cd));
    CD_PUT(0, 0); CD_PUT(3, 0x20);
}
/* The data callback comes when the ready callback has returned, or before the program's next instruction, as a
 * drive's transfer ends at once; never within a read started since (Croc). It may fetch the rest of its sector, which
 * ends in the same way (Army Men 3D). */
static void data_done(void) {
    STREAM;
    while (s->data_pending && !s->dispatching) {
        s->data_pending = 0;
        /* a zero-argument DMA callback ignores its additional argument registers */
        if (s->data_callback) call_program((cd_stream_callback_t)s->data_callback, 0, 0);
    }
}
/* For a file search, which takes the buffer. The program gets the rest of a sector it began first (in its data
 * callback); one it has not heard of is read again. */
int cd_stream_suspend(void) {
    STREAM;
    data_done();
    const int was = s->active;
    cd_stream_stop();
    s->header = 1;   /* the drive reads the directory: Tactics Ogre asks for GetlocL after its first search until it gets an answer */
    return was ? s->next_lba : -1;
}
void cd_stream_resume(int lba) { STREAM; s->next_lba = lba; s->active = 1; s->taken_seq = s->vblank_seq; }
void cd_stream_reset(void) {
    STREAM;
    cd_stream_stop(); s->stream_error = 0;
    s->sector_bytes = 2340;   /* CdlInit sets mode 0x20 (psx-spx): This Is Football 2 sets none after its CdInit. The position stays, as on the drive */
    s->xa_enable = 0;
    /* A drive takes longer than this 0.24 s from CdInit to its first sector. Until then Novastorm uses what its boot program has in the
     * buffer that it reads to. */
    s->credit = -1152;
    if (cd_stream_config.sound) ((int (*)(unsigned))cd_stream_config.sound)(0);
    cd_ready_callback(0);
    s->data_callback = 0; s->data_pending = 0;
}
void cd_stream_set_location(int lba) {
    STREAM;
    const int read = lba >> 31;   /* ~lba: a CdRead or a SeekL has come there, and GetlocL tells it (Star Ixiom asks until it does) */
    lba ^= read;
    /* A drive that reads goes on when it is told the place that it goes to: Army Men 3D's callback begins to read there, in
     * the end of a read that its Setloc waits for, and the Setloc comes after that. */
    if (!s->active || s->next_lba != lba || s->available) cd_stream_stop();
    s->next_lba = s->delivered_lba = lba;
    s->header = (uint8_t)-read;
}
int cd_stream_location(void) { STREAM; return s->active ? s->delivered_lba : s->next_lba; }

extern int (*volatile pv2_burst_base)(unsigned, uint8_t, uint32_t, void *, uint32_t, int);   /* mmce_pipe.c */
int cd_stream_control(uint8_t command, const uint8_t *p, uint8_t *result) {
    STREAM;
    uint8_t response[8] __attribute__((aligned(4)));
    enum { ACK = 3, COMPLETE = 2, ERROR = 5 };
    int event = ACK;
    data_done();
    switch (command) {
    case 0x0e:
        if (!p || ((p[0] & 0x30) && mmce_config.stride != 2352)) event = ERROR;
        else {
            /* A drive keeps reading through Setmode; the new mode counts from the next sector on (Lilo & Stitch
             * changes it in a running stream). A sector that is there in part is read again in the new size. */
            int was = s->active;
            if (!cd_playing) cd_stream_stop();
            unsigned new = p[0], bytes = 2048; KEEP(new);
            if (new & 0x10) { bytes = 2328; KEEP(bytes); }
            if (new & 0x20) { bytes = 2340; KEEP(bytes); }
            s->sector_bytes = bytes;
            s->xa_enable = new & 0x40;
            s->cost = (uint8_t)(64u >> (new >> 7));
            if (was && cd_stream_config.capacity >= s->sector_bytes) { s->stream_error = 0; s->active = 1; }
        }
        break;
    case 6: case 0x1b:
        if (p) {
            int lba = cd_pos_to_lba(p);
            if (lba < 0) { event = ERROR; break; }
            cd_stream_set_location(lba);
        } else if (!s->active) cd_stream_stop();   /* a drive that reads goes on, and loses no sector (Strider sends this for each) */
        /* The launcher has checked the image's layout and set the buffer (Setmode: what fits the layout). */
        if (cd_stream_config.capacity < s->sector_bytes || s->next_lba < 0) event = ERROR;
        else {
            s->stream_error = 0; s->active = 1; s->read_seq = s->vblank_seq;
            unsigned taken = s->vblank_seq;
            if (s->xa_enable) { taken -= HOLD_VBLANKS; KEEP(taken); }   /* sound: nobody asks for sectors */
            s->taken_seq = taken;
        }
        break;
    case 8: case 9: {
        /* The controller keeps the sector it has: a program may pause first and then take it (Legend of Mana, a file's last one). */
        const unsigned available = s->available, consumed = s->consumed;
        s->header |= s->active;   /* and a drive that was sent there has got there before it pauses */
        cd_stream_stop();
        s->available = available; s->consumed = consumed;
        event = COMPLETE; break;
    }
    case 0x11:
        if (!cd_disc_location(head(), response)) event = ERROR; else goto reply;
        break;
    /* GetlocL: header and subheader of the last sector the drive read, whatever the sector size, for audio too: games
     * watch it for the end of a clip (Syphon Filter 3). It is there after a Pause and after a SeekL as well. */
    case 0x10:
        if (!s->header) event = ERROR;
        else {
            cd_lba_to_pos(s->delivered_lba, response);
            response[3] = 2;   /* mode */
            *(uint32_t *)(void *)&response[4] = s->sector_bytes == 2340 || s->xa_enable ? ((const uint32_t *)cd_stream_config.buffer)[1] : 0;
            goto reply;
        }
        break;
    case 0x15:
        s->header = 1;
        return -1;
    case 0x1a:
        if (!cd_disc_id(response)) event = ERROR; else { event = COMPLETE; goto reply; }
        break;
    default: return -1;
    }
    cd_make_status(response, event == ERROR);
reply:
    cd_copy_reply(result, response); return event != ERROR;
}

/* When a ready callback hears of a sector (docs/DESIGN.md, Streams). One that only notes it: from a VBlank tick, and
 * the next sector is not read before that, so the main program runs between two (NHL 2000). Without the tick, or
 * after three VBlanks whose guards refused, it is told at once.
 *
 * One that takes the data itself: as fast as the card gives sectors, up to the drive's rate (credit; three a VBlank
 * at double speed). A film (libcd's StCdInterrupt) also gets more of every VBlank. */
extern volatile struct pv2_irq pv2_irq;
/* A ready callback the launcher never saw (a film player in an overlay) may call its own copy of dma_execute, which
 * waits for the drive's data for ever. So before the first call of a new callback its calls are searched for one
 * (st_dma_match.h), which then gets "j pv2_dma_execute; nop". That copy never ran since the program flushed the
 * cache, so no flush is needed. An overlay loaded again is searched again. */
PV2_COLD void cd_overlay_check(uint32_t callback) {
    STREAM;
    if (s->st_site && *(volatile uint32_t *)(uintptr_t)s->st_site != s->st_jump) s->st_checked = s->st_site = 0;
    if (callback == s->st_checked) return;
    s->st_checked = callback;
    const uint32_t t = pv2_st_dma_of(callback);
    if (!t) return;
    s->st_jump = 0x08000000u | (((uint32_t)(uintptr_t)pv2_dma_execute >> 2) & 0x03ffffffu);
    *(volatile uint32_t *)(uintptr_t)(t + 4u) = 0;
    *(volatile uint32_t *)(uintptr_t)t = s->st_jump;
    s->st_site = t;
}
/* What the drive has told last: its event, and the result or the report that came with it. */
static int tell(uint8_t *result) {
    STREAM;
    cd_make_status(result, s->stream_error);
    if (!s->told) return s->stream_error ? 5 : 1;
    cd_copy_reply(result, s->report);
    return s->told;
}
/* CD audio from this track on (0: from here), or below 0: another VBlank of it. cd_stream_music plays it, if it can.
 * Programs go by what the drive tells: its position every ten sectors in report mode (Setmode bit 2; Rascal), the end
 * of the track (bit 1) or of the disc. CdPlay's list goes on there. A track with data tells nothing (Pandemonium). */
extern const int *pv2_play_list;   /* v2_sdk.c */
extern int pv2_play_next(void), pv2_cd_mode(void);
PV2_COLD void cd_stream_audio(int track) {
    STREAM;
    if (track < 0) {
        uint8_t at[8];
        const int lba = head(), on = cd_disc_location(lba, at), list = pv2_play_list != 0, mode = list ? 2 : pv2_cd_mode();
        const uint8_t part = at[7] >> 4;
        if (on && !s->play_track) { s->play_track = at[0]; s->play_part = part; return; }
        if (on && (at[0] == s->play_track || !(mode & 2))) {
            if (!(mode & 4) || part == s->play_part || lba < (int)cd_disc_config.data_sectors) return;
            s->play_part = part;
            s->told = 1; s->report[0] = 0x82; s->report[1] = at[0]; s->report[2] = at[1];
            for (unsigned i = 0; i < 3; ++i) s->report[3 + i] = at[(part & 1 ? 2 : 5) + i];
            if (part & 1) s->report[4] |= 0x80;   /* the time in the track, else on the disc */
        } else {
            track = list ? pv2_play_next() : 0;
            if (track) goto play;
            cd_stream_stop();
            if (!on) s->next_lba = (int)cd_disc_config.lead_out - 1;
            if (list) return;
            s->told = 4; cd_copy_reply(s->report, (const uint8_t[8]){2});
        }
        s->ready_event = s->told; s->held = get_ready() != 0;
        return;
    }
play:
    cd_stream_stop();
    if (track && (unsigned)track <= cd_disc_config.count) s->next_lba = (int)cd_disc_config.track_lba[track - 1];
    s->play_seq = s->vblank_seq; s->play_track = 0; cd_playing = CD_AUDIO;
    s->sound = cd_stream_config.music;
}
/* A ready callback may wait for the end of the transfer to sound RAM that the last one started. From a drive its
 * interrupt is served between two sectors; in a step (pv2_in_step) interrupts are masked, and it waits in vain (Soul
 * Reaver). So the sector is kept until that interrupt was served. Not served here: a handler may switch threads
 * (Metal Gear Solid). */
extern volatile uint8_t pv2_in_step;   /* mmce_pipe.c */
/* DICR: channel 4's flag; or it still runs (no DMA beside a piece, burst_rx.S) */
#define SOUND_TRANSFER ((*(volatile uint32_t *)0xbf8010f4u & 1u << 28) | (*(volatile uint32_t *)0xbf8010c8u & 1u << 24))
/* The last sector of a frame waits until the frame before it went through the MDEC, for a film player with one buffer
 * (Syphon Filter 2; docs/DESIGN.md, Films with a player of their own). Done means: DMA channel 0 was seen at work, or
 * its address is another, and it is idle. Bit 0 of the address marks an old one; the DMA ignores it.
 *
 * A player with two buffers must not wait. It has them if three transfers ended farther from the one before than the
 * longest is, and none shared anything with it. The channel may move a block between the two reads of its registers:
 * an end 0x80 bytes off is the same transfer. At most MDEC_WAIT VBlanks; all of them till a transfer was made.
 *
 * held: 0 the look at every VBlank, 1 the sector that is due, 2 from CdReady (a player in 24 bits takes the sector
 * itself, in the interrupt after the MDEC's output). Returns 1 if the sector waits. PV2_NEED_MDEC: not in a program
 * that is short of room. */
enum { MDEC_WAIT = 12, MDEC_BLOCK = 0x80 };
static struct {
    uint32_t from, to, at;   /* the last transfer; the address since the last frame went out, 0: it moved */
    uint32_t longest;        /* transfer of this film, as far as seen */
    int apart, gave;         /* transfers in a row that show two buffers; waited in vain */
    int lba;                 /* the sector that went out last: the player may refuse it, then it comes again */
} mdec_state;
/* The drive's pace, for a program with a film player of its own (PV2_NEED_PACE): 1 if the frame has to wait. Such a
 * player waits for the MDEC's output only a short time (Votoms Gaiden), so its ring must not hold a frame that no
 * drive would have brought yet, counted from the first one. While the MDEC works, late frames come at the drive's
 * rate too, less an eighth. since: sectors from the last frame's end. */
static struct { unsigned when, due; } pace_state;   /* the time (stream_state.clock) when that went out, and when a drive would have brought it */
PV2_COLD int cd_stream_pace(unsigned since, uint32_t works, uint32_t frame) {
    STREAM;
    __typeof__(pace_state) *m = &pace_state; __asm__("" : "+r"(m));
    const unsigned time = since * s->cost * 13u >> 2, lines = (uint16_t)(*(volatile uint16_t *)0xbf801110u - s->vblank_line);
    unsigned now = s->clock;
    if (lines < s->clocked) { now += lines; KEEP(now); }
    unsigned due = m->due + time;
    if (since >= 64u || frame == 1u) due = now;
    else if ((int)(now - due) < 0 || (works && now - m->when < time - (time >> 3))) return 1;
    m->when = now; m->due = due;
    return 0;
}
PV2_COLD int cd_stream_mdec(int held) {
    STREAM;
    __typeof__(mdec_state) *m = &mdec_state; __asm__("" : "+r"(m));
    volatile uint32_t *dma = (volatile uint32_t *)0xbf801080u;   /* address, blocks of 32 words, control */
    const uint32_t at = dma[0], busy = dma[2] & 1u << 24, to = busy ? at + (dma[1] >> 9) : at & ~1u;
    MOVIE_DBG(if (!held) { if (busy) ++pv2_dbg_movie[2]; if (s->held) ++pv2_dbg_movie[1]; pv2_dbg_movie[5] = (uint16_t)((m->apart & 0xff) | (m->gave << 15) | (m->at & 1u) << 12); })
    const uint32_t from = busy ? at : to - MDEC_BLOCK;   /* one that is through left its end in the register */
    uint32_t off = to - m->to;
    if ((int32_t)off < 0) off = 0u - off;
    if (busy && to - at > m->longest) m->longest = to - at;
    if (off > MDEC_BLOCK) {                              /* another one */
        if (from + MDEC_BLOCK < m->to && m->from + MDEC_BLOCK < to) {
            MOVIE_DBG(if (!pv2_dbg_lap[0]) { pv2_dbg_lap[1] = m->to; pv2_dbg_lap[2] = from; pv2_dbg_lap[3] = to; pv2_dbg_lap[0] = m->from; })
            m->apart = 0;
        } else if (off > m->longest && m->longest) ++m->apart;   /* one never seen at work may have any length (The Hoobs: one buffer) */
        m->from = from; m->to = to;
    } else if (from < m->from) m->from = from;
    if (busy) m->at = 0;
    else if (at != m->at) m->gave = 0;
    if (!held || (held == 2 && (!s->held || s->ring <= 1u))) return 0;
    const uint32_t *header = (const uint32_t *)cd_stream_config.buffer + (s->available == 2048u ? 0 : 3);
    const uint32_t part = header[1];                             /* of the frame, and how many */
    if (header[0] != 0x80010160u || (part >> 16) - (part & 0xffffu) != 1u || m->lba == s->delivered_lba) return 0;
    if (header[2] == 1u) m->apart = m->gave = 0, m->at = m->longest = 0;   /* the first frame of a film */
    /* A player that begins with a later frame (StSetStream) refuses the ones before it: nothing goes to the MDEC, and while
     * their last sectors waited for it the sound came late and that frame was left out (Phix) */
    if (s->ring > 1u && part & 0xffffu && s->film != header[0] + header[2]) return 0;
    const uint32_t works = busy | (dma[6] & 1u << 24);   /* the output too: it is through a little later */
    if (m->apart < 3 && !m->gave && (works || at == m->at)) {
        if (s->vblank_seq - s->read_seq < MDEC_WAIT) return 1;
        m->gave = 1;
        MOVIE_DBG(++pv2_dbg_movie[4];)
    }
    if (cd_stream_config.pace && ((int (*)(unsigned, uint32_t, uint32_t))cd_stream_config.pace)((unsigned)(s->delivered_lba - m->lba), works, header[2])) return 1;
    MOVIE_DBG(++pv2_dbg_movie[0];)
    if (!busy) m->at = dma[0] = at | 1u;
    m->lba = s->delivered_lba;
    return 0;
}
static inline int mdec_look(int held) { return cd_stream_config.mdec && ((int (*)(int))cd_stream_config.mdec)(held); }
/* The sound of the disc (XA-ADPCM), played by the drive's own controller: its Sound Map takes sound sectors from the
 * CPU, and the program's volumes hold. Only the real console has it (the launcher looks). docs/DESIGN.md, The sound
 * of the disc, has what was measured.
 *
 * It has three buffers of one sector. BFWRDY (HINTSTS bit 4) tells of a free one; after the third sector only when
 * the one that plays is over. Some sectors are lost without a sign, all of them if the last byte comes in the wrong
 * one of two CPU cycles. The lowest bit of the serial port's baud timer (SIO_STAT bit 11) tells the cycles apart, the
 * first try which is right. So a third sector is `open` until its time has come: then it was taken, or it is lost.
 * cd_stream_skip can read it again; without that only two are used, and the sector stays in the stream's buffer while
 * it is open. Two also if a movie library in an overlay still reaches the controller.
 *
 * The stream's sector is sound, and `have` bytes of it are there; 0: CdInit, 1: only a look. Returns 0: done with it,
 * played or not to be played; else (stream.sound too) 1: the rest is wanted, 2: it is there and waits for its turn. */
static struct {
    uint8_t queued, ahead, tries, parity;          /* sectors taken, and OPEN or HERE; one may be read again; how often one may be lost in a row, PROVEN after one that was taken */
    uint32_t end, until, length;                   /* of the one that plays, not too early; then the open one is lost; what a sector takes */
    int lba, gap, at, back, over, step;            /* cd_stream_skip: the last sound sector, and how far behind the one before it; the sector looked at, and what for; where the pictures go on; */
    unsigned frame;                                /* the end of this frame, all of which was read */
} sound_state;
#ifdef PV2_DBG_SOUND   /* sectors played; not taken; started new; waited; other channels, and 256 for a frame left out */
volatile uint16_t pv2_dbg_sound[5];
#define SOUND_DBG(x) x
#else
#define SOUND_DBG(x)
#endif
#if PV2_DBG_SOUND + 0 > 1   /* -DPV2_DBG_SOUND=2: 500 bytes more */
volatile uint16_t pv2_dbg_sound_log[48]; volatile uint8_t pv2_dbg_sound_at;
/* Per sector written, in ms: since the last one, from the room for it to the first look; from there on; sectors there before it, playing, lost in a row */
static struct { uint32_t last, room, look; } sound_dbg;
static uint32_t dbg_now(void) { STREAM; const unsigned since = (uint16_t)(*(volatile uint16_t *)0xbf801110u - s->vblank_line); return s->vblank_seq * 1052u + (since > 330u ? 0u : since * 4u); }
#define DBG_MS(x, most) ((int)(x) < 0 ? 0u : (x) >> 6 > (most) ? (most) : (x) >> 6)
#define SOUND_LOG(x) x
#else
#define SOUND_LOG(x)
#endif
#ifndef CHANNELS
#define CHANNELS ((volatile uint32_t *)(uintptr_t)(cd + 0x10f0 - 0x1800))   /* DPCR, from the controller's registers: the test has its own */
#define CD_DELAY (*(volatile uint32_t *)(uintptr_t)(cd + 0x1018 - 0x1800))
#define SERIAL_CONTROL (*(volatile uint16_t *)(uintptr_t)(cd + 0x105a - 0x1800))
#define SERIAL_BAUD (*(volatile uint16_t *)(uintptr_t)(cd + 0x105e - 0x1800))
#endif
extern int pv2_drv_init_volume(void);   /* v2_driver.c */
PV2_COLD int cd_stream_sound(unsigned have) {
    enum { PROVEN = 10 };
    enum { OPEN = 4, HERE = 8 };                   /* one more sector is open: it may be read again; it is still in the buffer */
    enum { BUSY = 4, READY = 0x10, CLEAR = 0x38, SOUND_MAP = 0x20, WRITE = 0x40 };
    if (!have) {   /* libcd's CdInit sets the volumes too */
        static const uint8_t volumes[4] = {0x80, 0, 0x80, 0};
        cd_state.command_result[10] = 0;
        pv2_drv_init_volume();
        return cd_mix(volumes);
    }
    STREAM;
    const uint8_t *const sector = (const uint8_t *)cd_stream_config.buffer;
    if (have > 1u) {
        const uint8_t *setting = &cd_state.command_result[8];   /* Setfilter: file, channel; Mute */
        const unsigned step = s->sound;
        s->sound = s->sounds = 0;
        if ((pv2_cd_mode() & 8 && (sector[4] != setting[0] || sector[5] != setting[1])) || setting[2]) { SOUND_DBG(++pv2_dbg_sound[4];) return 0; }
        s->sounds = 1;
        if (have < 2340u) return s->sound = 1;
        s->sound = 2;
        if (step < 2u) return 2;   /* a step of its own: the time of the reads is measured (step_sample) */
    }
    __typeof__(sound_state) *p = &sound_state; __asm__("" : "+r"(p));
    volatile uint8_t *cd = (volatile uint8_t *)(uintptr_t)0xbf801800; __asm__("" : "+r"(cd));
    const uint8_t bank = CD_GET(0);
    CD_PUT(0, 1);
    const unsigned busy = CD_GET(0) & BUSY, ready = CD_GET(3) & busy << 2;   /* READY; it comes also when the last one is over */
    /* The time in 1/16 lines (cd_stream_vblank). It must not be behind when an end is seen and catch up later: a
     * sector that was taken would seem lost, and would be written again as the fourth, which spoils the controller's
     * count (Vagrant Story). */
    unsigned length = cd_stream_config.sector_lines[*(volatile uint32_t *)0xbf801814u >> 20 & 1u];   /* of one: a little more than it takes */
    const unsigned since = (uint16_t)(*(volatile uint16_t *)0xbf801110u - s->vblank_line);
    unsigned now = s->clock;
    if (since < s->clocked) { now += since; KEEP(now); }
    now *= 16u;
    unsigned queued = p->queued, open = queued & (OPEN | HERE), third = p->ahead;   /* all three buffers */
    KEEP(third);
    queued &= 3u;
    unsigned seen = now;
    if (queued && (int)(now - p->end) >= 0) {
        /* A film's VBlank may pass without a tick, and this look comes 27 ms late. The next end must not be thought as much later, or a lost
         * sector is noticed when nothing is left to play (NFS III: a gap every 10 s). 2000: as below. */
        if (now - p->end > 2000u) { seen = p->end + 2000u; KEEP(seen); }
        --queued; p->end += p->length;
    }
    if (open) {
        const unsigned was = open;
        if (!ready && busy && (int)(now - p->until) < 0) goto out;
        open = 0;
        if (ready) {
            queued = 2; p->end = seen + p->length; p->tries = PROVEN;
            SOUND_LOG(sound_dbg.room = dbg_now();)
            if (was == HERE) goto done;
        } else {   /* lost: one in ten in a busy game (a DMA comes between), so the cycle that was right before gets three tries more */
            SOUND_DBG(++pv2_dbg_sound[1];)
            unsigned tries = p->tries;
            if (!tries) { tries = 7; KEEP(tries); }         /* which cycle is right is not known yet */
            p->tries = (uint8_t)--tries;
            if (tries < 7u) p->parity ^= 1u;
            if (tries) {                                    /* 0: it is not as thought, without this one */
                if (was == HERE) goto again;
                p->lba -= p->gap;                           /* from there again */
            }
            s->sound = 0;
            goto out;
        }
    }
again:
    if (!busy) queued = 0;
    KEEP(queued);
    if (have > 1u && queued < 2u + third) {
        if (!busy) {   /* nothing plays: begin again */
            CD_PUT(3, CLEAR);
            CD_PUT(0, 0); CD_PUT(3, 0); CD_PUT(3, SOUND_MAP);
            for (unsigned i = 0; i < 64u; ++i) (void)CD_GET(0);
            /* CD_PUT_AT's clock: a program with a cable for two consoles has set that port for itself (Wipeout's menu: every other sector
             * was lost). Not while it sends or receives. */
            if (!(SERIAL_CONTROL & 5u) && SERIAL_BAUD != 0x88u) SERIAL_BAUD = 0x88;
            SOUND_DBG(++pv2_dbg_sound[2];)
        }
        /* More with one channel or the lower rate, less with 8 bits */
        const unsigned coding = sector[7];
        length = length << (~coding & 1u) << (coding >> 2 & 1u) >> (coding >> 4 & 1u);
        p->length = length;
        /* The controller loses bytes, without a sign, if a sector comes in 0.41 ms: that is the bus as the BIOS sets
         * it, 0x20843. This value takes 0.55 to 0.68. Sony's movie library changes between the two, so it is set
         * before each sector. */
        CD_DELAY = 0x20943;
        CD_PUT(0, 2); CD_PUT(1, coding);        /* each buffer keeps its own format */
        CD_PUT(0, 1); CD_PUT(3, READY);
        CD_PUT(0, 0); CD_PUT(3, SOUND_MAP | WRITE);
        CD_PUT(0, 1);
        const uint32_t *from = (const uint32_t *)(const void *)(sector + 12), *end = from + 575;
        for (; from != end; ++from) {
            const uint32_t w = *from;
            CD_PUT(1, w); CD_PUT(1, w >> 8); CD_PUT(1, w >> 16); CD_PUT(1, w >> 24);
        }
        uint32_t w = *from;
        /* A transfer of the MDEC's between the look at the cycle and the byte would move the byte. */
        volatile uint32_t *const channels = CHANNELS;
        const uint32_t running = *channels;
        *channels = 0;
        for (unsigned i = 0; i < 4u; ++i, w >>= 8) CD_PUT_AT(p->parity, w);   /* the last one counts; the others bring this into the cache */
        *channels = running;
        (void)CD_GET(0);
        SOUND_LOG(if (pv2_dbg_sound_at < 48u) {
            const uint32_t t = dbg_now();
            pv2_dbg_sound_log[pv2_dbg_sound_at++] = (uint16_t)(DBG_MS(t - sound_dbg.last, 255u) << 8 | DBG_MS(sound_dbg.look - sound_dbg.room, 255u));
            pv2_dbg_sound_log[pv2_dbg_sound_at++] = (uint16_t)(DBG_MS(t - sound_dbg.look, 63u) << 10 | queued << 8 | (busy != 0) << 4 | (p->tries & 15u));
            sound_dbg.last = sound_dbg.room = t;
        })
        /* 8 ms after the end of the one before, if that has not come yet: then there is room, and it was lost. A VBlank more if only
         * those tell the time (Assault Rigs has the counter for itself). */
        unsigned until = p->end + 2000u;
        if (!s->clocked) { until += length >> 2; KEEP(until); }
        if (queued != 2u) { until -= length; KEEP(until); }
        p->until = until;
        if (CD_GET(3) & READY) {
            if (queued != 1u) p->end = now + length;
            if (queued < 2u) ++queued;
            p->tries = PROVEN;
        } else {
            open = OPEN;
            if (!third) { open = HERE; goto out; }
        }
done:
        SOUND_DBG(++pv2_dbg_sound[0];)
        p->gap = s->next_lba - p->lba; p->lba = s->next_lba;
        s->sound = 0;
        /* Sound sets the pace; the credit of the VBlanks only must not be less. A film's pictures keep to what is
         * heard: they are due 17 sectors before their time, or 11 with two buffers, as far as the sound may be ahead. */
        int more = 8;
        if (s->ring > 1u) {
            /* it begins at until - 2000 + length */
            more = ((int)(s->clock * 16u - p->until - p->length) + 2000 + (11 * 32 << 8) / 5) * 5 >> 8;
            more += (int)third * 192;
            if (p->step) more += (s->next_lba - p->back) * 32;       /* it was read ahead of them */
            more = (more - s->credit) >> 1;
        }
        KEEP(more);
        s->credit += more;
    }
out:
    p->queued = (uint8_t)(queued | open);
    CD_PUT(0, 0); CD_PUT(3, SOUND_MAP);   /* it must not stay at WRITE, or the next sector is not taken */
    CD_PUT(0, bank);
    SOUND_DBG(if (s->sound) ++pv2_dbg_sound[3];)
    return s->sound;
}
/* In front of cd_stream_sound on a disc with audio tracks. While one plays (cd_playing; no stream then, stream.sound
 * is always 2) every step comes here. The card makes sound sectors of the track, four of the disc's in each
 * (ps1-mmce-burst.md, Sound of audio tracks), and cd_stream_sound plays them. */
enum { SOUND_WINDOW = 0x60000, AHEAD = 12 };
static int music_next;
PV2_COLD int cd_stream_music(unsigned have, unsigned budget) {
    STREAM;
    if (s->active || !s->sound) return cd_stream_sound(have);
    const int at = head(), lead = music_next * 4 - at;
    if (!CD_PLAYING || at < (int)cd_disc_config.data_sectors) return 1;   /* the lid is open; a track with data is silent */
    uint8_t *const sector = (uint8_t *)cd_stream_config.buffer;
    if (have < 2340u) {
        if (!have) {
            if (lead < 0 || lead > 32) music_next = at >> 2;     /* the start, or it stood still for a while */
            else if (lead > AHEAD) return 1;                     /* not played (Mute): it goes with the time */
        }
        const unsigned rest = 2340u - have;
        if (budget < 412u) budget = 412;
        const unsigned length = budget < rest ? budget - budget % 412u : rest;
        const int received = crash_mmce_read_step(mmce_config.slot, DISC_FD,
            (uint32_t)(SOUND_WINDOW + music_next) * 2352u + 12u + have, sector + have, length, 0);
        if (received == CRASH_MMCE_PENDING || received == CRASH_MMCE_BUSY) return 1;
        if (received < 0 || (unsigned)received > length) { crash_mmce_cancel_read(); s->offset = 0; ++music_next; }
        else s->offset += (unsigned)received;
        return 1;
    }
    sector[4] = cd_state.command_result[8]; sector[5] = cd_state.command_result[9];   /* the filter is for XA only */
    if (cd_stream_sound(have)) return 1;
    s->sound = 2; s->offset = 0;
    ++music_next;
    /* What is heard tells the time: a VBlank may pass without a tick, and counts for a little less than it takes. */
    if (s->sounds && sound_state.queued && lead > 4) { s->next_lba = at + lead - 4; s->play_seq = s->vblank_seq; }
    return 1;
}
/* Films whose player is slower than their sound (Wipeout; docs/DESIGN.md, Films the CPU is too slow for). From a
 * drive the sound goes on, and pictures without a place in the ring are lost. So the two go their own ways: a sound
 * sector whose turn has come is read ahead of the pictures in front of it, which do not see it again. When the
 * pictures are late, a whole frame is left out before anything of it was read, or more. Never the last one, which the
 * program may wait for: the next one must be where it is expected, else the sound waits for the pictures.
 *
 * Called first in every step. 1: that was the step, 0: next_lba is the sector to read. */
enum { HEAD = 412, LOOK_SOUND = 1, READ_SOUND, LOOK_FRAME, LOOK_NEXT };
PV2_COLD int cd_stream_skip(void) {
    STREAM;
    __typeof__(sound_state) *p = &sound_state; __asm__("" : "+r"(p));
    uint32_t *header = (uint32_t *)cd_stream_config.buffer + 3;
    int gap = p->gap, lba = s->next_lba, step = p->step;
    p->step = p->ahead = 0;
    if (!s->sounds) p->gap = 0;   /* another film: the last sound was somewhere else, and its first frames would all seem late (Beast Wars Transmetals) */
    if (s->ring <= 1u || !s->sounds || (unsigned)(gap - 2) > 62u ||
        (uintptr_t)s->data_callback != cd_stream_config.st_data_ready) return 0;   /* the launcher took the controller from this one */
    KEEP(gap);
    p->ahead = 1;
    if (step == READ_SOUND) {
        if (lba == p->at) { p->step = step; return 0; }
        if (lba == p->at + 1) lba = p->back;
        step = 0;
    }
    if (!step || lba != p->back) {                   /* or the program looks elsewhere */
        if (s->offset) return 0;
        cd_stream_sound(1);
        int queued = p->queued; const int since = p->lba - lba;
        KEEP(queued);
        int held = s->held;
        if (held) {
            if (!s->ready_event) return 0;   /* the program has it already (cd_ready): not a second time */
            --lba;
        }
        else {
            if ((unsigned)since < 128u && since % gap == 0) ++lba;
            if (s->delivered_lba == s->next_lba - 1 && header[0] == 0x80010160u && ((uint16_t *)header)[3] - ((uint16_t *)header)[2] == 1 &&
                s->film == header[0] + header[2]) {   /* and the program took it: it may wait for its first one */
                p->over = lba; p->frame = header[2];
            }
            s->next_lba = lba;
        }
        KEEP(held);
        p->at = p->lba + gap; step = LOOK_SOUND;
        if (queued > 1 || (unsigned)(p->at - lba + 16) >= 64u) {
            if (held || lba != p->over || since <= 16) return 0;
            p->at = lba; step = LOOK_FRAME;
        }
        s->held = s->ready_event = 0;                /* it is read again */
        SOUND_LOG(if (step == LOOK_SOUND) sound_dbg.look = dbg_now();)
        s->next_lba = p->back = lba; s->delivered_lba = lba - 1;
    }
    const int received = crash_mmce_read_step(mmce_config.slot, DISC_FD, (uint32_t)p->at * mmce_config.stride + 12u,
                                              header - 3, HEAD, 0);
    if (received == CRASH_MMCE_PENDING || received == CRASH_MMCE_BUSY) goto go_on;
    if (received != HEAD) { crash_mmce_cancel_read(); goto lost; }
    if (step == LOOK_SOUND) {
        if (!(((const uint8_t *)header)[-6] & 4u) || !cd_stream_sound(HEAD)) goto lost;
        s->next_lba = p->at; s->offset = HEAD;
        step = READ_SOUND;
        goto go_on;
    }
    p->over = 0;
    int at = p->at, count = 1;
    const int played = p->lba;
    if (header[0]) {
        header[0] = 0;                          /* a frame of one sector would be the end of a frame that was read */
        if ((header[1] & 0xffffu) || header[2] != p->frame + 1u) return 1;   /* not the first sector of the frame that comes next */
        if (step == LOOK_NEXT) {
            p->over = s->next_lba = at; s->delivered_lba = at - 1;   /* and the next one, if that was not enough */
            SOUND_DBG(pv2_dbg_sound[4] += 256;)
            return 1;
        }
        ++p->frame; step = LOOK_NEXT;
        count = (int)(header[1] >> 16);
    } else if (at > played) return 1;            /* an empty sector: some films fill a frame's place with them (Need for Speed III) */
    do {
        do ++at; while ((at - played) % gap == 0);
        --count;
        KEEP(count);
    } while (count > 0);
    p->at = at;
    goto go_on;
lost:
    p->gap = 0;                                 /* the next sound that comes with the pictures tells */
    return 1;
go_on:
    p->step = step;
    return 1;
}
static void fire_held(int from_vblank) {
    STREAM;
    /* First of all: a VBlank between here and the callback would tell the program of this sector itself, or read the next one over it
     * (cd_overlay_check takes 5 ms, and a wait loop with CdReady says `asked`: Men in Black - Crashdown lost a file's first sector). */
    s->dispatching = 1;
    if (!s->held || mdec_look(1)) goto out;
    if (!from_vblank && s->ring == 1u && pv2_in_step && SOUND_TRANSFER) goto out;
#ifdef PV2_NO_PACE   /* diagnostic: announce where completed (old behaviour) */
    (void)s->held_vblanks;
#else
    if (!from_vblank && pv2_irq.next && s->held_vblanks < 3u && !s->ring && s->left < LEFT_ALONE) {
        /* Maybe the callback only sets a flag, and the program takes the sector itself (Electronic Arts' loader): not before it
         * had the time to clear the flag, else it waits for ever. So 6.4 ms after the last one, as from a drive, or at the next VBlank. */
        s->taken = FLAGGED;
        goto out;
    }
#endif
    FIRE_DBG(if (!from_vblank) ++pv2_dbg_fire[1];)
    s->held = 0; s->held_vblanks = 0;
    s->fired_seq = s->vblank_seq + !from_vblank;            /* the program has at least a whole VBlank to take it */
    cd_stream_callback_t callback = get_ready();
    if (callback) {
        if (cd_stream_config.overlay_check) ((void (*)(uint32_t))cd_stream_config.overlay_check)((uint32_t)(uintptr_t)callback);
        s->ring &= 0xfeu;
        uint8_t result[8]; const int event = tell(result);
        DBG(++pv2_dbg_stream.ready_fired;)
        DBG(if (s->stream_error) pv2_dbg_stream.get_refused += 0x100u;   /* debug: error events (bits 8..) */)
        call_program(callback, event, result);
        s->taken = s->ring <= 1u;
        /* StCdInterrupt without a free place in its ring leaves without a look at the sector, or after one at a
         * frame's header. A drive goes on, and the frame is lost, maybe the last one, for which the program waits
         * (Mortal Kombat Trilogy). Here the card waits. Not for ever: a program may let a stream run without reading
         * it. */
        if (s->ring > 1u) {
            const unsigned start = (s->available & 4u) * 3u;   /* 12 with the headers of the sector */
            const uint32_t *header = (const uint32_t *)(const void *)((const uint8_t *)cd_stream_config.buffer + start);
            const uint32_t film = header[0] + header[2];
            const int used = (int)(s->consumed - start);
            const unsigned now = s->vblank_seq;
            if (used > 32) { s->film = film; s->film_seq = now; }
            else if ((used <= 0 || film == s->film + 1u) && s->active && now - s->film_seq < HOLD_VBLANKS) {
                s->consumed = start; s->held = s->ready_event = 1;
            }
        }
        data_done();
    }
out:
    s->dispatching = 0;
}
void cd_stream_tick(unsigned budget) {
    STREAM;
    if (s->pumping || s->dispatching || read_pumping || read_remaining) return;
    data_done();
    int (*const skip)(void) = (int (*)(void))cd_stream_config.skip;
    if (skip && skip()) return;
    if (s->held) { fire_held(0); return; }      /* the ring sector is still unannounced */
    s->pumping = 1;
    int audio = 1;
    /* A movie, and sound (it sets the pace; a program may wait for its end, or follow it with a picture). */
    const int paced = s->ring | s->xa_enable;
    if (s->sound > 1u) goto play;
    if (!s->active || !budget || read_remaining) goto out;
    /* A sector the foreground takes, told by its callback or by CdReady, stands until it has the data or asks for the
     * next: the card may read several before the program runs again. Not for ever (a stream nobody reads). */
    if (!s->ring && !s->offset && s->available && s->consumed < 2048u && !s->asked && s->left < LEFT_ALONE &&
        (get_ready() ? (int)(s->fired_seq - s->vblank_seq) >= 0 : s->vblank_seq - s->taken_seq < HOLD_VBLANKS)) goto out;
    if (pv2_irq.next && !s->offset && s->credit < (paced ? s->cost : get_ready() ? 0 : -1152)) goto out;
    unsigned bytes = s->sector_bytes, header = 0, at = mmce_config.user_offset;   /* 2048, 2328 (from the subheader on), 2340 */
    KEEP(header);
#define RAW (bytes & 4u)   /* from the header on: 2340, or 2060, without the last 280 bytes, which only correct errors */
    if (!RAW && s->xa_enable && mmce_config.stride == 2352) { header = 12; KEEP(header); bytes += 12; }   /* XA without the headers: they tell what it is */
    else if (RAW && pv2_burst_base && s->ring > 1u && s->consumed == 2060u) { bytes = 2060; KEEP(bytes); }   /* a movie player that left them of the last sector (libcd's StCdInterrupt always does) */
    const int again = RAW && s->next_lba - s->audio_lba == s->audio_gap;   /* audio again? Every eighth sector of a movie, or all of them (Spyro's scenes) */
    if (s->sound || (again && s->sounds)) bytes = 2340;
    KEEP(bytes);
    unsigned rest = bytes - s->offset;
    if (again && !s->offset && !s->sounds) { rest = 412; KEEP(rest); }   /* the first piece is enough */
    unsigned length = budget < rest ? budget : rest;
    if (RAW) { at = 12; KEEP(at); }
    if (RAW && pv2_burst_base) {   /* one request, or whole pieces of it (mmce_pipe.c BURST_RAW_PIECE) */
        if (length < 412) { length = 412; KEEP(length); }
        if (length < rest) length -= length % 412; else length = rest;
    } else if (length > 2048) { length = 2048; KEEP(length); }   /* staged transport request limit */
    at += s->offset;
    /* No overflow: a position is at most 99:59:74, and the card reads nothing behind the end of the disc. */
    const int received = crash_mmce_read_step(mmce_config.slot, DISC_FD,
                                              (uint32_t)s->next_lba * mmce_config.stride + at,
                                              (uint8_t *)cd_stream_config.buffer + s->offset, length, 0);
    if (received == CRASH_MMCE_PENDING || received == CRASH_MMCE_BUSY) goto out;
    if ((unsigned)received > length) {     /* below zero too */
        DBG(pv2_dbg_stream.last_cb = (uint32_t)received;)   /* debug: failing step result */
        DBG(pv2_dbg_stream.last_ev = (uint32_t)s->sector_bytes | ((uint32_t)mmce_config.stride << 16);)
        s->offset = 0; crash_mmce_cancel_read();
        /* A drive tries for a while too, and by then a program that has all it wanted has paused: the next
         * sector may be of a file that nobody may read (World Cup 98: the boot program behind another file). */
        if (s->vblank_seq - s->read_seq < HOLD_VBLANKS) goto out;
        s->stream_error = 1; s->active = 0; s->ready_event = 5;
    } else {
        /* XA audio sector: to the SPU, not data. Its first piece tells. */
        audio = s->xa_enable && RAW && !(~((const uint8_t *)cd_stream_config.buffer)[6] & 0x44u);
        KEEP(audio);
        s->offset += (unsigned)received;
        if (s->offset != bytes && !audio) goto out;
        if (audio && cd_stream_config.sound) {
play:
            if (((int (*)(unsigned, unsigned))cd_stream_config.sound)(s->offset, budget)) goto out;
        }
        if (paced) s->credit -= s->cost;
        s->offset = 0; s->delivered_lba = s->next_lba++; s->read_seq = s->vblank_seq; s->header = 1;
        if (audio) {
            int gap = s->delivered_lba - s->audio_lba; KEEP(gap);
            s->audio_lba = s->delivered_lba;
            /* Nothing but sound since the start: music. Our next sector comes when this one has been played, and all up to there
             * are of other pieces (channels). Two of ours tell: a film may begin with its sound (Casper), in two languages (Invasion). */
            if (s->sounds && !s->available) {
                const int every = (int)((sound_state.length + 64u) / 52u / s->cost);   /* rounded: 13303, 13334 or 13427 are eight at double speed */
                if (sound_state.gap == every) { gap = every; s->next_lba = s->audio_lba + every; }
            }
            s->audio_gap = gap;
            goto out;
        }
        if (s->available && s->xa_enable && s->consumed <= 12u && s->left < LEFT_ALONE) ++s->left;
        s->consumed = header; s->available = bytes; s->ready_event = 1; s->asked = 0;
    }
    s->pumping = 0;
    if (!get_ready()) { DBG(++pv2_dbg_stream.unannounced;) return; }
    s->held = 1;
    fire_held(0);
    return;
out:
    s->pumping = 0;
}
/* Called first in every VBlank tick. may_fire: the bus is free for a callback that sends CD commands.
 *
 * Returns 1 if the program waits for a whole file: libds reads one sector by sector (DsRead), and only that wait
 * wants all speed. (Without libds that word is never 1.) 4: the screen is interlaced. 0x80: only sound; 0x82: it
 * needs a step now, as the last sector is over two VBlanks old. A program that waits in VSync only shortly gives too
 * few steps (X-Men vs. Street Fighter). */
int cd_stream_vblank(int may_fire) {
    STREAM;
    s->taken = 0;                                                /* the program had time since then */
    (void)mdec_look(0);
    /* What a slow moment may hold back: eight sectors for a movie or sound, else four. (Spyro's scenes have time for the
     * card in every other VBlank only: 90 sectors a second of 150.) */
    int most = 130;
    if (s->ring > 1u || s->xa_enable) { most = MOST; KEEP(most); }   /* a VBlank has the time of up to three, two at single speed */
    /* libetc serves a VBlank that comes during another interrupt itself, without a tick: every sixth in Wipeout. The
     * program's own count tells, if it is known (cd_idle_poll), else root counter 1. A film is held back if its
     * player cannot follow. */
    unsigned line = *(volatile uint16_t *)0xbf801110u; KEEP(line);
    unsigned lines = (uint16_t)(line - s->vblank_line), passed = (lines + 40u) >> 8;   /* right up to three of 314 lines, or seven of 263 */
    const unsigned clocked = pv2_line_clock() << 12;   /* more than the controller's three sectors: after that long it is empty, whatever the time is */
    s->clocked = (uint16_t)clocked;
    if (!clocked) { passed = 1; KEEP(passed); }
    if (idle_vcount) {
        const int count = *idle_vcount;
        passed = (unsigned)(count - s->vblank_count);
        s->vblank_count = count + !passed;                       /* 0: libetc counts this one later, and the next one before us */
        /* -1: it has not counted the last one yet. This is the same VBlank again, the program's handlers served another interrupt first
         * (Dance Dance Revolution: up to six times. The clock ran too fast, and sound was written again and again.) */
        if (passed == ~0u) { s->vblank_count = count + 1; if (lines < clocked >> 4) goto same; }
    }
    if (passed - 1u > 4u) { passed = 1; KEEP(passed); }          /* or the count was set, or is new */
    s->vblank_line = (uint16_t)line;
    s->vblank_seq += passed;
    const unsigned credit = passed * (80u + (*(volatile uint32_t *)0xbf801814u >> 16 & 16u));
    s->credit += (int)credit;
    /* The lines tell the time, however late this comes; but a program may set the counter to 0, with every picture (Wipeout) or every
     * VBlank: then they are few, and the counter is low, or it went back (set once from its last 4096, it seems to go on). */
    line = (line - 1024u) >> 25; KEEP(line);                     /* 127 if it is low, else 0 */
    if (lines - line >= clocked) { unsigned lines_128 = 421; KEEP(lines_128); lines = credit * lines_128 / 128u; }   /* of 263 and 315 */
    s->clock += lines;
same:
    if (s->credit > most) s->credit = most;
    MOVIE_DBG(if (s->held) ++pv2_dbg_movie[8]; if (s->credit >= most) ++pv2_dbg_movie[9];)
    const int loading = s->active && *(volatile uint32_t *)cd_stream_config.ds_reading == 1u;
    if (loading) s->credit = MOST;        /* as fast as the card */
    FIRE_DBG(if (s->held) { if (s->dispatching || s->pumping) pv2_dbg_fire[1] += 0x10000u; else if (may_fire) pv2_dbg_fire[0] += 0x10000u; else ++pv2_dbg_fire[0]; })
    if (CD_PLAYING && !s->dispatching) cd_stream_play(-1);
    if (s->held && !s->dispatching && !s->pumping) { if (may_fire) fire_held(1); else ++s->held_vblanks; }
    if (s->sounds && !(s->ring & 4u)) return s->vblank_seq - s->read_seq > 2u ? 0x82 : 0x80;
    /* The numbers: irq_work makes the rounds of quiet time of them. 4: an interlaced screen, or a film (RING). */
    return loading | (int)((*(volatile uint32_t *)0xbf801814u >> 20 | s->ring) & 4u);
}
#ifndef IN_INTERRUPT
static inline uint32_t status_register(void) { uint32_t sr; __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(sr)); return sr; }
#define IN_INTERRUPT (!(status_register() & 1u))
#endif
int cd_ready(int mode, uint8_t *result) {
    STREAM;
    /* An interrupt would have told the end of the last command by now (Sword of Camelot, libds: a Pause ended with the next
     * command, and stopped the read that the program began in answer to it). */
    if (!IN_INTERRUPT) pv2_sdk_deliver(0);
    if (mdec_look(2)) goto not_yet;      /* StCdInterrupt leaves then; the sector comes again */
    if (s->held) s->held_vblanks = 3u;   /* a blocking/polling reader takes it now */
    if (!s->ready_event) {
        s->asked = 1;
        /* While the MDEC puts out a film in 24 bits, StCdInterrupt only notes that a sector is there (StCdIntrFlag),
         * and the program calls it from the next interrupt, unseen by us. The next sector may be there in part by
         * then, or sound that was read ahead: only an error stops it (Breath of Fire III). */
        if (s->ring > 1u && IN_INTERRUPT) {
not_yet:
            if (result) *result = 4;   /* a disc error, also in the reply: the older library looks only there (Wipeout) */
            return 5;
        }
    }
    s->taken_seq = s->vblank_seq;   /* only looked at without a ring */
    if (!mode) while ((s->active || (cd_playing && cd_stream_config.audio)) && !s->ready_event) { s->credit = MOST; cd_stream_tick(2340); }
    tell(result);
    int event = s->ready_event; s->ready_event = 0; s->told = 0; return event;
}
#ifndef COPYING   /* the test lets an interrupt come here */
#define COPYING
#endif
int cd_get_sector(void *destination, int words) {
    STREAM;
    /* As much as the sector has left: the DMA goes on with filler bytes, and its count 0 is 0x10000. Games ask for the
     * bytes of a file's last sector as words, 0 if it is full (Ape Escape). */
    unsigned left = (s->available - s->consumed) / 4, count = (unsigned)words & 0xffffu;
    if (!destination) return 0;
    DBG(if (!left) ++pv2_dbg_stream.get_refused;)   /* a transfer from the empty controller ends too: programs try again until it "works" */
    if (count - 1u < left) { left = count; KEEP(left); }
    int one = 1; KEEP(one);
    DBG(pv2_dbg_stream.get_words += left;)
    /* Word copy, like the CD DMA it replaces: the DMA ignores the address's
     * low two bits, and the stream buffer and `consumed` are word-aligned. */
    uint32_t *to = (uint32_t *)((uintptr_t)destination & ~(uintptr_t)3);
    const uint32_t *from = (const uint32_t *)((const uint8_t *)cd_stream_config.buffer + s->consumed);
    const int pumping = s->pumping;
    s->pumping = one;                                        /* a VBlank may come: no step puts the next sector here meanwhile */
    s->consumed += left * 4; s->taken_seq = s->vblank_seq;
    for (; left >= 4u; left -= 4u, to += 4, from += 4) {   /* a movie copies 300 KB a second */
        COPYING
        uint32_t w0 = from[0], w1 = from[1], w2 = from[2], w3 = from[3];
        to[0] = w0; to[1] = w1; to[2] = w2; to[3] = w3;
    }
    while (left--) *to++ = *from++;
    __asm__("" ::: "memory");
    s->pumping = pumping;
    s->ring |= (uint8_t)s->dispatching;
    s->got = (uint8_t)s->vblank_seq; s->left = 0;
    if (s->data_callback) s->data_pending = one;
    return one;
}
int cd_get_sector2(void *destination, int words) { return cd_get_sector(destination, words); }
int cd_stream_busy(void) { STREAM; return (int)s->active | s->data_pending | s->sound; }
void cd_stream_no_movie(void) { stream_state.ring = 0; }
/* Lines of a busy program's VBlank on top of IRQ_BACKGROUND_LINES. 1: it loads through its ready callback. More: a
 * film, also one with a player of its own, known by the end of the MDEC's output interrupts (DICR, channel 1; Final
 * Fantasy VIII), or by sound that comes with data the program takes while the stream is four sectors behind (Star
 * Gladiator). */
unsigned cd_stream_extra_lines(void) {
    STREAM;
    unsigned lines = s->ring | (*(volatile uint32_t *)0xbf8010f4u >> 12 & 32u);
    if (s->xa_enable && s->credit > 128 && (uint8_t)(s->vblank_seq - s->got) < 8u) lines |= 32u;
    return lines;
}
/* Rounds of quiet time (irq_quiet) that the program needs now: 1 (irq_quiet makes two of it) after it was told of a
 * sector, to use it; 4 before it is told. */
unsigned cd_stream_told(void) {
    STREAM;
    const unsigned taken = s->taken;
    s->taken = 0; s->held_vblanks += taken & 8u;
    return taken;
}
/* A read that the program only started (CdControlF): its main loop sees that at its next look, once a picture, and
 * the first sector must come after that, as from a drive (Beast Wars: Transmetals). */
void cd_stream_late(void) { STREAM; if (!s->active) s->credit = -160; }   /* two VBlanks, or nearly; a drive that reads already goes on */
unsigned cd_stream_vblanks(void) { return stream_state.vblank_seq; }
int cd_stream_reading(void) { STREAM; return s->active != 0; }
#ifdef __mips__
CD_STATUS_FUNCTION(&stream_state.active)
#endif
/* libcd's dma_execute(channel, madr, ., words, chcr, sync, .): the streaming library, which stays, moves each sector
 * into its ring with channel 3, 8 words of header and then the rest. Served from the stream's sector like
 * CdGetSector. The data callback runs on the next tick, before the next sector. */
int pv2_dma_execute(int channel, void *madr, int unused, int words, uint32_t chcr, int sync, int extra) {
    STREAM;
    (void)channel; (void)unused; (void)chcr; (void)extra;   /* every program calls it for channel 3 only, and none looks at the result */
    /* In the whole-sector mode (2340 bytes) StCdInterrupt reads the first 12 bytes from the CD data register before
     * its DMA. Without a drive that consumes nothing here, so the first DMA starts behind them (Tony Hawk's Pro
     * Skater 2). What it makes of them: launcher/patch.c, movie_library. */
    if (s->sector_bytes == 2340 && s->consumed == 0) s->consumed = 12;
    cd_get_sector(madr, words);
    s->ring = RING;   /* only StCdInterrupt moves sectors this way */
    /* The sixth argument turns on the interrupt at the end: only then does the data callback run, which marks the
     * place in the ring as filled. The header's read passes 0. Raised there, it marked the place of a rejected header
     * (Need for Speed III). The callback of the sector before has run by then (data_done). */
    s->data_pending = sync;
    return 0;
}
