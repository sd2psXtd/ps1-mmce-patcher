/* MMCE Game Patcher libcd state/compat hooks layered over the unchanged PoC payload.
 *
 * The PoC's cd_init / cd_control / cd_control_f / cd_control_b are compiled
 * under the names poc_* (payload/build.py renames them), so every command the
 * game issues passes through these wrappers. They record the state that
 * CdMode / CdLastCom / CdLastPos report and deliver CdSyncCallback.
 *
 * Callbacks run in the caller's context (the game's foreground thread, game
 * GP intact: this payload is built -G0 and never touches $gp). Real libcd
 * delivers them from the CD interrupt shortly after the command; here every
 * command completes synchronously, so the callback runs before CdControl*
 * returns. CdReadyCallback / CdDataCallback are stored but never invoked:
 * streaming reads (CdlReadN/ReadS) are rejected by the PoC backend and fail
 * visibly, and CdGetSector stays unhooked (refused at launch if reachable).
 */
#include "pv2_stub.h"
#include "pv2_event.h"
#include <stdint.h>
#include "libcd/hooks.h"
#ifdef MMCE_STREAM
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

static uint8_t last_command, mode;
static uint8_t last_position[4] __attribute__((aligned(4)));
pv2_cd_callback pv2_sync_callback;   /* in the place of the program's own CD_cbsync, if it sets that itself (launcher) */
#define sync_callback pv2_sync_callback
static pv2_cd_callback ready_callback;
static void (*data_callback)(void);
static volatile int in_callback;

#ifdef PV2_DEBUG
volatile uint32_t pv2_cmd_log[4], pv2_cmd_count;   /* cmd | param0 << 8 | accepted << 16 */
#endif
enum { POSITION = 1 << 3 | 1 << 6 | 3 << 0x15 | 1 << 0x1b };   /* commands that take one: Play, reads, seeks */
static void record(uint8_t cmd, const uint8_t *param, int accepted) {
#ifdef PV2_DEBUG
    pv2_cmd_log[pv2_cmd_count++ & 3u] = cmd | (param ? (uint32_t)param[0] << 8 : 0xff00u) | ((uint32_t)!!accepted << 16);
#endif
    last_command = cmd;
    if (!accepted || !param) return;
    if (cmd == 0x0e) mode = param[0];                       /* CdlSetmode */
    /* A position with any other command goes ahead of it as a Setloc of its own (O.D.T. seeks, and goes on from CdLastPos). */
    if ((unsigned)(POSITION | 1 << 2) >> (cmd & 31u) & 1u)
        __builtin_memcpy(last_position, param, 4);
}

/* A command issued from inside the sync callback (Legend of Legaia chains
 * Setloc -> Setmode -> read from it) completes after that callback returns,
 * as libcd's next CD interrupt would: one queued completion, delivered in
 * a bounded loop. */
static int nested_status;
static uint8_t nested_result[8];
/* CdControlF does not wait: libcd reports its completion from the next CD
 * interrupt, after CdControlF returned. A game that arms its state machine
 * only after the call (Spyro: Setloc, then wait for the callback) never sees
 * a completion delivered inside the call. Such completions are queued and
 * delivered by pv2_sdk_deliver: from the VBlank tick, the VSync idle hook,
 * or before the game's next command at the latest. */
typedef void (*pv2_invoke_fn)(pv2_cd_callback, int, uint8_t *);
#ifdef PV2_DEBUG
volatile uint32_t pv2_dbg_delivered, pv2_dbg_queued;
uint32_t pv2_dbg_sync_cb(void) { return (uint32_t)(uintptr_t)sync_callback; }
#endif
static void run_queued(pv2_invoke_fn invoke) {
    uint8_t local[8];
    pv2_cd_callback cb;
    in_callback = 1;
    for (unsigned n = 0; nested_status && n < 64u && (cb = sync_callback); ++n) {
        for (unsigned i = 0; i < 8; ++i) local[i] = nested_result[i];
        int status = nested_status; nested_status = 0;
#ifdef PV2_DEBUG
        ++pv2_dbg_delivered;
#endif
        if (invoke) invoke(cb, status, local); else cb(status, local);
    }
    nested_status = 0;
    in_callback = 0;
}
/* CD_flush drops what the drive reported and nobody took. */
void pv2_sdk_forget(void) { nested_status = 0; }
void pv2_sdk_deliver(pv2_invoke_fn invoke) {
    if (nested_status && !in_callback) run_queued(invoke);
}
void pv2_sdk_queue_complete(int status) {
#ifdef PV2_DEBUG
    ++pv2_dbg_queued;
#endif
    for (unsigned i = 0; i < 8; ++i) nested_result[i] = 0;
    nested_result[0] = cd_command_status();
    nested_status = status;
    last_command = 9;   /* CdlPause, which CdLastCom tells the sync callback */
}
/* The queued completion carries the command's whole result (GetTN, GetTD,
 * GetlocL/P, GetID ...), as the drive's interrupt delivers it to the sync
 * callback: Gran Turismo 2 issues GetTD by CdControlF and sizes its reads
 * from the result its callback receives (it read 0 and never finished).
 * Queued without a callback too: Parasite Eve II sets its callback right
 * after the command. Whoever is registered at the delivery gets it. */
static void complete_deferred(int accepted, const uint8_t *result) {
    cd_copy_reply(nested_result, result);
    nested_status = accepted ? 2 : 5;
}
static void complete(int accepted, uint8_t *result) {
    pv2_cd_callback cb = sync_callback;
    if (!cb) return;
    in_callback = 1;
    cb(accepted ? 2 /* CdlComplete */ : 5 /* CdlDiskError */, result);
    in_callback = 0;
    if (nested_status) run_queued(0);
}

/* libetc ResetCallback of this image (written by the launcher, found as the
 * first call in libcd's CD_initintr / CD_init). The original CdInit calls it
 * before installing the CD interrupt: it sets up libetc's interrupt
 * dispatcher and enables interrupts. A game whose first libetc
 * initialisation is CdInit (no ResetGraph before) otherwise runs with
 * interrupts off: no VBlank, no VSync. Repeated calls are harmless (games
 * call it from ResetGraph and CdInit). */
volatile uint32_t pv2_reset_callback;
/* libcd's default sync callback (def_cbsync, installed by CdInit) is not a
 * no-op: it posts DeliverEvent(HwCdRom 0xf0000003, EvSpCOMP 0x20). Games that
 * wait for command completion with WaitEvent depend on it (Wipeout: CdlSeekL
 * by CdControlF, then WaitEvent). The original lies in replaced libcd code,
 * so the payload posts the event itself (BIOS B0:07). The default read
 * callback is emulated in the stream variant (libcd/hooks.c); the default ready
 * callback (EvSpDR 0x40) is not: a registered ready callback changes how the
 * stream variant paces sectors. */
static void default_sync(int status, uint8_t *result) {
    (void)status; (void)result;
    pv2_deliver_event(0xf0000003u, 0x20u);
}
/* Stream variant only (libcd/hooks.c): CdReadCallback's default, libcd's
 * def_cbread = DeliverEvent(HwCdRom, EvSpDR 0x40) at CdRead completion. */
#ifdef MMCE_PACKET_WORKER
typedef void (*pv2_read_cb)(int, uint8_t *);
pv2_read_cb cd_read_callback(pv2_read_cb callback);
void pv2_default_read(int status, uint8_t *result);
#endif
/* CdInit installs libcd's default callbacks and clears state. */
int cd_init(void) {
    if (pv2_reset_callback) ((void (*)(void))(uintptr_t)pv2_reset_callback)();
#ifdef MMCE_PACKET_WORKER
    cd_read_callback(pv2_default_read);
#endif
    sync_callback = default_sync;
    ready_callback = 0;
    data_callback = 0;
    last_command = mode = 0;
    __builtin_memset(last_position, 0, 4);
    const int done = poc_cd_init();
    /* libcd's CdInit goes deep and leaves mostly zeros below the caller's stack. A movie player
     * reads a local variable there that it never set (X-Men vs. Street Fighter): zeros here too. */
    __asm__ volatile(".set push\n\t.set noreorder\n\taddiu $t0,$sp,-256\n1:\tsw $zero,0($t0)\n\taddiu $t0,$t0,4\n\tbne $t0,$sp,1b\n\tnop\n\t.set pop" ::: "$8", "memory");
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
    if (play_mode == 3) return play_index;
    pv2_play_list = 0; cd_playing = 0; play_index = -1;
    if (play_mode == 0) return play_index;
    int count = 0;
    while (tracks && count < 99 && tracks[count]) ++count;
    if (!count) return -1;
    play_index = offset >= 0 && offset < count ? offset : 0;
    play_again = play_mode == 2; pv2_play_list = tracks;
    mode = 0x05; last_command = 0x03;
#ifdef MMCE_STREAM
    cd_stream_play(tracks[play_index]);
#endif
    cd_playing = CD_AUDIO;
    return play_index;
}

/* libcd waits for the command before, whose completion is reported then. Not so if this one has a position: libcd sends
 * Setloc first, with no callback set. That matters after a command that takes the drive a while: Blast Radius
 * pauses in its ready callback and seeks at once, and took the end of the Pause for that of its CdlSeekL. */
int cd_sync(int mode, uint8_t *result);
enum { SLOW = 7 << 8 | 3 << 0x15 };   /* Stop, Pause, Init, seeks */
static __attribute__((noinline)) int issue(uint8_t cmd, const uint8_t *param, uint8_t *result) {
    if (param && (unsigned)POSITION >> (cmd & 31u) & (unsigned)SLOW >> (last_command & 31u) & 1u) nested_status = 0;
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
    uint8_t own[8];                         /* every command fills it */
    if (!result) result = own;
    int ok = issue(cmd, param, result);
    if (ok && how == WAIT) ok = cd_sync(0, result) == 2;
#ifdef MMCE_PACKET_WORKER   /* else nobody delivers it to a program that waits */
    if (how == CONTROL) how = (unsigned)SLOW >> (cmd & 31u) & 1u ? FORGET : CONTROL;
#endif
    if (how == FORGET || in_callback) complete_deferred(ok, result); else complete(ok, result);
    return ok;
}
int cd_control(uint8_t cmd, const uint8_t *param, uint8_t *result) { return control(cmd, param, result, CONTROL); }
int cd_control_b(uint8_t cmd, const uint8_t *param, uint8_t *result) { return control(cmd, param, result, WAIT); }
int cd_control_f(uint8_t cmd, const uint8_t *param) { return control(cmd, param, 0, FORGET); }

int pv2_cd_mode(void) { return mode; }
/* libcd's CdRead sets the drive's mode, with whole sectors (0x20) whatever the program asks for, unless it is that already.
 * CdMode tells, and the drive stays that way: Tobal 2 finds its own speed bit there after a CdSearchFile, else it
 * waits for three pictures, which it does not count yet. */
int pv2_read_mode(unsigned value) {
    value |= 0x20u;
    if (value == mode) return 0;
    mode = (uint8_t)value;
    return poc_cd_control(0x0e, &mode, 0);
}
int pv2_cd_last_com(void) { return last_command; }
uint8_t *pv2_cd_last_pos(void) { return last_position; }
void pv2_cd_flush(void) { }
int pv2_cd_reset(int how) {
    (void)how;
    cd_init();
    return 1;
}
pv2_cd_callback pv2_cd_sync_callback(pv2_cd_callback cb) {
    pv2_cd_callback old = sync_callback; sync_callback = cb; return old;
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
