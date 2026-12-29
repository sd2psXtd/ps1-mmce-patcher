/* CD commands and what the library remembers of them, around the functions of the proof of concept (payload/libcd).
 * Those are compiled as poc_cd_init, poc_cd_control ... (payload/build.py renames them), so every command comes
 * through here. This keeps the state that CdMode, CdLastCom and CdLastPos report, and delivers the sync callback.
 *
 * A command is over at once, so its callback runs in the caller's context before CdControl returns, not from an
 * interrupt. $gp is the program's: the payload is built with -G0 and never touches it. Ready and data callbacks:
 * v2_stream.c; the variant without streams stores them only. */
#include "pv2_stub.h"
#include "pv2_event.h"
#include <stdint.h>
#include "libcd/hooks.h"
#ifdef MMCE_STREAM
#include "libcd/sdk_stream.h"
void cd_stream_play(int track);                                /* v2_stream.c */
#endif

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdInit, cd_init)
PV2_STUB(CdControl, cd_control)
PV2_STUB(CdControlF, cd_control_f)
PV2_STUB(CdControlB, cd_control_b)
PV2_STUB(CdPlay, pv2_cd_play)
PV2_STUB(CdMode, pv2_cd_mode)
PV2_STUB(CdLastCom, pv2_cd_last_com)
PV2_STUB(CdLastPos, pv2_cd_last_pos)
PV2_STUB(CdFlush, pv2_cd_flush)
PV2_STUB(CdReset, pv2_cd_reset)
PV2_STUB(CdSyncCallback, pv2_cd_sync_callback)
PV2_STUB(CdReadyCallback, pv2_cd_ready_callback)
PV2_STUB(CdDataCallback, pv2_cd_data_callback)
PV2_STUB(CdComstr, pv2_cd_comstr)
PV2_STUB(CdIntstr, pv2_cd_intstr)

typedef void (*pv2_cd_callback)(int, uint8_t *);

int poc_cd_control(uint8_t cmd, const uint8_t *param, uint8_t *result);
int poc_cd_init(void);
uint8_t cd_command_status(void);
void cd_make_status(uint8_t *to, int error);
void cd_copy_reply(uint8_t *to, const uint8_t *from);

/* What these hooks keep: together, so that one address serves all of it (the resident is tight). */
struct pv2_sdk {
    pv2_cd_callback *sync_at;   /* CdSyncCallback's variable: `sync`, or the program's own CD_cbsync, if it sets that itself (launcher) */
    pv2_cd_callback sync;
    uint8_t position[4];
    uint8_t reply[8];        /* of the completion that waits to be told */
    int status;              /* its status, 0: none */
    uint8_t command, mode;   /* the last one; of the drive */
    volatile uint8_t in_callback;
    uint8_t callback_since;  /* a callback set while a completion waits to be told */
    uint8_t flushed, said_busy;
} pv2_sdk = {.sync_at = &pv2_sdk.sync};
#define SDK struct pv2_sdk *s = &pv2_sdk; __asm__("" : "+r"(s))
#define sync_callback (*s->sync_at)
static pv2_cd_callback ready_callback;
static void (*data_callback)(void);

#ifdef PV2_DEBUG
volatile uint32_t pv2_cmd_log[4], pv2_cmd_count;   /* cmd | param0 << 8 | accepted << 16 */
#endif
enum { POSITION = 1 << 3 | 1 << 6 | 3 << 0x15 | 1 << 0x1b };   /* commands that take one: Play, reads, seeks */
static void record(uint8_t cmd, const uint8_t *param, int accepted) {
    SDK;
#ifdef PV2_DEBUG
    pv2_cmd_log[pv2_cmd_count++ & 3u] = cmd | (param ? (uint32_t)param[0] << 8 : 0xff00u) | ((uint32_t)!!accepted << 16);
#endif
    s->command = cmd;
    if (!accepted || !param) return;
    if (cmd == 0x0e) s->mode = param[0];                       /* CdlSetmode */
    /* A position with any other command goes ahead of it as a Setloc of its own (O.D.T. seeks, and goes on from CdLastPos). */
    if ((unsigned)(POSITION | 1 << 2) >> (cmd & 31u) & 1u)
        __builtin_memcpy(s->position, param, 4);
}

/* A command sent from the sync callback (Legend of Legaia) is over after that callback returns, as at libcd's next
 * interrupt: one completion waits, delivered in a bounded loop. */
/* CdControlF does not wait: libcd reports its completion from the next interrupt. A program may arm its state machine
 * only after the call (Spyro), so the completion is kept, and pv2_sdk_deliver reports it: from the VBlank tick, the
 * idle poll, or at the latest before the next command. */
typedef void (*pv2_invoke_fn)(pv2_cd_callback, int, uint8_t *);
#ifdef PV2_DEBUG
volatile uint32_t pv2_dbg_delivered, pv2_dbg_queued;
uint32_t pv2_dbg_sync_cb(void) { SDK; return (uint32_t)(uintptr_t)sync_callback; }
#endif
static void run_queued(pv2_invoke_fn invoke) {
    SDK;
    uint8_t local[8];
    pv2_cd_callback cb;
    s->in_callback = 1;
    for (unsigned n = 0; s->status && n < 64u && (cb = sync_callback); ++n) {
        for (unsigned i = 0; i < 8; ++i) local[i] = s->reply[i];
        int status = s->status; s->status = 0;
#ifdef PV2_DEBUG
        ++pv2_dbg_delivered;
#endif
        if (invoke) invoke(cb, status, local); else cb(status, local);
    }
    s->status = 0;
    s->in_callback = 0;
}
/* CD_flush drops what the drive reported and nobody took. That can only be while interrupts are off; else a report
 * was taken before or is still to come, so it stays (Resident Evil 2). But a command after the flush drops it, as in
 * the drive (Street Skater). */
void pv2_sdk_forget(void) {
    SDK;
    uint32_t status;
    __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(status));
    if (!(status & 1u)) s->status = 0;
    s->flushed = 1;
}
void pv2_sdk_deliver(pv2_invoke_fn invoke) {
    SDK;
    if (s->status && !s->in_callback) run_queued(invoke);
}
void pv2_sdk_queue_complete(int status) {
    SDK;
#ifdef PV2_DEBUG
    ++pv2_dbg_queued;
#endif
    for (unsigned i = 0; i < 8; ++i) s->reply[i] = 0;
    s->reply[0] = cd_command_status();
    s->status = status;
    s->command = 9;   /* CdlPause, which CdLastCom tells the sync callback */
}
/* The kept completion has the command's whole result, as the drive's interrupt gives it to the callback (Gran Turismo
 * 2 takes the length of its reads from GetTD's). Kept without a callback too: it may be set right after the command
 * (Parasite Eve II). */
static void complete_deferred(int accepted, const uint8_t *result) {
    SDK;
    cd_copy_reply(s->reply, result);
    s->status = accepted ? 2 : 5;
    s->callback_since = s->flushed = s->said_busy = 0;
}
static void complete(int accepted, uint8_t *result) {
    SDK;
    pv2_cd_callback cb = sync_callback;
    if (!cb) return;
    s->in_callback = 1;
    cb(accepted ? 2 /* CdlComplete */ : 5 /* CdlDiskError */, result);
    s->in_callback = 0;
    if (s->status) run_queued(0);
}

/* libetc's ResetCallback in this program, from the launcher. The original CdInit calls it first: it sets up the
 * interrupt dispatcher and turns interrupts on. A program whose first libetc call is CdInit would otherwise run
 * without VBlanks. Calling it again does no harm. */
volatile uint32_t pv2_reset_callback;
/* libcd's default sync callback (def_cbsync, set by CdInit) posts DeliverEvent(HwCdRom 0xf0000003, EvSpCOMP 0x20),
 * and some programs wait for it with WaitEvent (Wipeout). It lies in replaced code, so the event is posted here. The
 * default read callback: libcd/hooks.c, stream variant. The default ready callback (EvSpDR 0x40) is not imitated, as
 * a ready callback changes the pace of a stream. */
static void default_sync(int status, uint8_t *result) {
    (void)status; (void)result;
    pv2_deliver_event(0xf0000003u, 0x20u);
}
/* Stream variant only (libcd/hooks.c): CdReadCallback's default, libcd's
 * def_cbread = DeliverEvent(HwCdRom, EvSpDR 0x40) at CdRead completion. */
#ifdef MMCE_STREAM
typedef void (*pv2_read_cb)(int, uint8_t *);
pv2_read_cb cd_read_callback(pv2_read_cb callback);
void pv2_default_read(int status, uint8_t *result);
#endif
/* CdInit installs libcd's default callbacks and clears state. */
#ifdef MMCE_STREAM
uint32_t pv2_main_stack;   /* v2_idle.S */
#endif
/* Programs that keep one address in $s7 all the time (Novastorm: 0x1f800000, and its CD callback stops if that is not so;
 * Mortal Kombat 4). With the library, callbacks get the registers which ResetCallback was called with. */
uint32_t pv2_main_s7;      /* packet_worker.S */
int cd_init(void) {
    SDK;
#ifdef MMCE_STREAM
    uint32_t stack;
    __asm__ volatile("move %0,$sp" : "=r"(stack));
    /* A program whose stack is the scratchpad (Micro Maniacs, TOCA World Touring Cars): ~0, no stack is near that */
    pv2_main_stack = stack | (uint32_t)((int32_t)(stack << 3) >> 31);
#endif
    __asm__ volatile("move %0,$s7" : "=r"(pv2_main_s7));
    void (*const reset)(void) = (void (*)(void))(uintptr_t)pv2_reset_callback;
    if (reset) reset();
#ifdef MMCE_STREAM
    cd_read_callback(pv2_default_read);
#endif
    sync_callback = default_sync;
    ready_callback = 0;
    data_callback = 0;
    s->command = s->mode = 0;
    __builtin_memset(s->position, 0, 4);
    const int done = poc_cd_init();
    /* libcd's CdInit goes deep and leaves mostly zeros below the caller's stack. A movie player
     * reads a local variable there that it never set (X-Men vs. Street Fighter): zeros here too. */
    __asm__ volatile(".set push\n\t.set noreorder\n\taddiu $t0,$sp,-256\n1:\taddiu $t0,$t0,4\n\tbne $t0,$sp,1b\n\tsw $zero,-4($t0)\n\t.set pop" ::: "$8", "memory");
    return done;
}

/* CdPlay's list: libcd goes to the next track when the drive has come to the end of one (cd_stream_audio). */
const int *pv2_play_list;
static uint8_t play_again;
static int play_index = -1;
int pv2_play_next(void) {   /* 0: that was all */
    int track = pv2_play_list[++play_index];
    if (!track && play_again) track = pv2_play_list[play_index = 0];
    if (!track) { pv2_play_list = 0; play_index = -1; }
    return track;
}
int pv2_cd_play(int play_mode, const int *tracks, int offset) {
    SDK;
    if (play_mode == 3) return play_index;
    pv2_play_list = 0; cd_playing = 0; play_index = -1;
    if (play_mode == 0) return play_index;
    int count = 0;
    while (tracks && count < 99 && tracks[count]) ++count;
    if (!count) return -1;
    play_index = offset >= 0 && offset < count ? offset : 0;
    play_again = play_mode == 2; pv2_play_list = tracks;
    s->mode = 0x05; s->command = 0x03;
#ifdef MMCE_STREAM
    cd_stream_play(tracks[play_index]);
#endif
    cd_playing = CD_AUDIO;
    return play_index;
}

/* libcd waits for the command before, whose completion is reported then. Not if this one has a position: libcd sends
 * Setloc first, with no callback set. Else the end of a Pause is taken for that of the CdlSeekL after it (Blast
 * Radius). */
int cd_sync(int mode, uint8_t *result);
enum { SLOW = 7 << 8 | 3 << 0x15 };   /* Stop, Pause, Init, seeks */
#ifdef MMCE_STREAM
/* A command for which nobody waited (CdControlF, or one that takes a while), and nobody has been told yet that it is done?
 * Speed Racer asks for the status at every VBlank, and starts its music if the drive is free right after that: never, then.
 * Once; and the completion is still to come then: World Cup 98 sets its callback for it when it hears that the drive is busy. */
int pv2_sdk_busy(void) {
    SDK;
    if (s->status != 2 || s->in_callback || s->said_busy) return 0;
    return s->said_busy = 1;
}
#endif
static __attribute__((noinline)) int issue(uint8_t cmd, const uint8_t *param, uint8_t *result) {
    SDK;
    if (param && (unsigned)POSITION >> (cmd & 31u) & ((unsigned)SLOW >> (s->command & 31u) | s->callback_since) & 1u) s->status = 0;
    if (s->flushed) s->status = 0;
    pv2_sdk_deliver(0);
    const int ok = poc_cd_control(cmd, param, result);
    record(cmd, param, ok);
    return ok;
}
/* CdControl returns when the drive has understood; what takes it a while is reported when it is done, to a callback that
 * the program may set, or a flag that it may clear, only after the call (Tilt! seeks). CdControlB waits for that, CdControlF
 * for nothing. */
enum { CONTROL, WAIT, FORGET };
static __attribute__((noinline)) int control(uint8_t cmd, const uint8_t *param, uint8_t *result, unsigned how) {
    SDK;
    uint8_t own[8];                         /* every command fills it */
    if (!result) result = own;
#ifdef MMCE_STREAM
    if (how == FORGET && !s->in_callback) cd_stream_late();
#endif
    int ok = issue(cmd, param, result);
    if (ok && how == WAIT) ok = cd_sync(0, result) == 2;
#ifdef MMCE_STREAM   /* else nobody delivers it to a program that waits */
    if (how == CONTROL) how = (unsigned)SLOW >> (cmd & 31u) & 1u ? FORGET : CONTROL;
#endif
    if (how == FORGET || s->in_callback) complete_deferred(ok, result); else complete(ok, result);
    return ok;
}
int cd_control(uint8_t cmd, const uint8_t *param, uint8_t *result) { return control(cmd, param, result, CONTROL); }
int cd_control_b(uint8_t cmd, const uint8_t *param, uint8_t *result) { return control(cmd, param, result, WAIT); }
int cd_control_f(uint8_t cmd, const uint8_t *param) { return control(cmd, param, 0, FORGET); }

int pv2_cd_mode(void) { return pv2_sdk.mode; }
/* libcd's CdRead sets the drive's mode, with whole sectors (0x20) whatever the program asks for, unless it is that
 * already. Early libraries add nothing (image_facts.c, plain_read_mode). The drive stays that way, and CdMode tells
 * (Tobal 2). */
int pv2_read_mode(unsigned value) {
    SDK;
#ifdef MMCE_STREAM
    value |= cd_stream_config.read_mode;
#else
    value |= 0x20u;
#endif
    if (value == s->mode) return 0;
    s->mode = (uint8_t)value;
    return poc_cd_control(0x0e, &s->mode, 0);
}
int pv2_cd_last_com(void) { return pv2_sdk.command; }
uint8_t *pv2_cd_last_pos(void) { return pv2_sdk.position; }
void pv2_cd_flush(void) { }
int pv2_cd_reset(int how) {
    (void)how;
    cd_init();
    return 1;
}
pv2_cd_callback pv2_cd_sync_callback(pv2_cd_callback cb) {
    SDK;
    pv2_cd_callback old = sync_callback; sync_callback = cb;
    s->callback_since |= cb != old;
    return old;
}
pv2_cd_callback pv2_cd_ready_callback(pv2_cd_callback cb) {
    pv2_cd_callback old = ready_callback; ready_callback = cb; return old;
}
/* CdDataCallback: completion of CdGetSector DMA. Stored only; CdGetSector
 * itself is not hooked, so any game reaching it is refused at launch. */
void (*pv2_cd_data_callback(void (*cb)(void)))(void) {
    void (*old)(void) = data_callback; data_callback = cb; return old;
}
/* Debug name helpers: the originals return pointers into a string table. */
static char empty_name[1];
char *pv2_cd_comstr(uint8_t com) { (void)com; return empty_name; }
char *pv2_cd_intstr(uint8_t intr) { (void)intr; return empty_name; }
