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

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdInit, cd_init)
PV2_STUB(CdControl, cd_control)
PV2_STUB(CdControlF, cd_control_f)
PV2_STUB(CdControlB, cd_control_b)
#ifndef PV2_NO_SILENT_CDDA
PV2_STUB(CdPlay, pv2_cd_play)
#endif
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
int poc_cd_control_f(uint8_t cmd, const uint8_t *param);
int poc_cd_control_b(uint8_t cmd, const uint8_t *param, uint8_t *result);
int poc_cd_init(void);
uint8_t cd_command_status(void);

static uint8_t last_command, mode;
static uint8_t last_position[4];
static pv2_cd_callback sync_callback, ready_callback;
static void (*data_callback)(void);
static volatile int in_callback;

#ifdef PV2_DEBUG
volatile uint32_t pv2_cmd_log[4], pv2_cmd_count;   /* cmd | param0 << 8 | accepted << 16 */
#endif
static void record(uint8_t cmd, const uint8_t *param, int accepted) {
#ifdef PV2_DEBUG
    pv2_cmd_log[pv2_cmd_count++ & 3u] = cmd | (param ? (uint32_t)param[0] << 8 : 0xff00u) | ((uint32_t)!!accepted << 16);
#endif
    last_command = cmd;
    if (!accepted || !param) return;
    if (cmd == 0x0e) mode = param[0];                       /* CdlSetmode */
    if (cmd == 0x02)                                         /* CdlSetloc */
        for (unsigned i = 0; i < 3; ++i) last_position[i] = param[i];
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
void pv2_sdk_deliver(pv2_invoke_fn invoke) {
    if (nested_status && !in_callback) run_queued(invoke);
}
void pv2_sdk_queue_complete(int status) {
#ifdef PV2_DEBUG
    ++pv2_dbg_queued;
#endif
    if (!sync_callback) return;
    for (unsigned i = 0; i < 8; ++i) nested_result[i] = 0;
    nested_result[0] = cd_command_status();
    nested_status = status;
}
/* The queued completion carries the command's whole result (GetTN, GetTD,
 * GetlocL/P, GetID ...), as the drive's interrupt delivers it to the sync
 * callback: Gran Turismo 2 issues GetTD by CdControlF and sizes its reads
 * from the result its callback receives (it read 0 and never finished). */
static void complete_deferred(int accepted, const uint8_t *result) {
    if (!sync_callback) return;
    for (unsigned i = 0; i < 8; ++i) nested_result[i] = result ? result[i] : 0;
    if (!result) nested_result[0] = cd_command_status();
    nested_status = accepted ? 2 : 5;
}
static void complete(int accepted, uint8_t *result) {
    uint8_t local[8];
    pv2_cd_callback cb = sync_callback;
    if (!cb) return;
    if (!result) {
        for (unsigned i = 0; i < 8; ++i) local[i] = 0;
        local[0] = cd_command_status();
        result = local;
    }
    int status = accepted ? 2 /* CdlComplete */ : 5 /* CdlDiskError */;
    if (in_callback) {
        for (unsigned i = 0; i < 8; ++i) nested_result[i] = result[i];
        nested_status = status;
        return;
    }
    in_callback = 1;
    cb(status, result);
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
    for (unsigned i = 0; i < 4; ++i) last_position[i] = 0;
    return poc_cd_init();
}

/* Silent CD-DA: the image has no audio path, so audio commands succeed
 * without sound (status "playing" while Play is active) instead of failing,
 * and CdPlay keeps its track list and index. Positions do not advance yet. */
static uint8_t audio_playing;
static int audio_command(uint8_t cmd, uint8_t *result) {
    switch (cmd) {
    case 0x03: case 0x04: case 0x05: audio_playing = 1; break;   /* Play, Forward, Backward */
    case 0x08: case 0x09: audio_playing = 0; return 0;            /* Stop/Pause: also the backend's */
    case 0x0b: case 0x0c: case 0x0d: break;                       /* Mute, Demute, Setfilter */
    default: return 0;
    }
    if (result) { for (unsigned i = 0; i < 8; ++i) result[i] = 0; result[0] = audio_playing ? 0x82 : 0x02; }
    return 1;
}
static int play_index = -1;
int pv2_cd_play(int play_mode, const int *tracks, int offset) {
    if (play_mode == 3) return play_index;
    if (play_mode == 0) { audio_playing = 0; play_index = -1; return play_index; }
    int count = 0;
    while (tracks && count < 99 && tracks[count]) ++count;
    if (!count) { play_index = -1; return -1; }
    play_index = offset >= 0 && offset < count ? offset : 0;
    mode = 0x05; last_command = 0x03; audio_playing = 1;
    return play_index;
}
static int audio_wrapped(uint8_t cmd, const uint8_t *param, uint8_t *result) {
#ifdef PV2_NO_SILENT_CDDA   /* diagnostic build: audio commands fail as before */
    (void)cmd; (void)param; (void)result; (void)audio_command;
    return 0;
#endif
    uint8_t local[8];
    if (!audio_command(cmd, result ? result : local)) return 0;
    record(cmd, param, 1);
    complete(1, result ? result : local);
    return 1;
}

int cd_control(uint8_t cmd, const uint8_t *param, uint8_t *result) {
    pv2_sdk_deliver(0);
    if (audio_wrapped(cmd, param, result)) return 1;
    int ok = poc_cd_control(cmd, param, result);
    record(cmd, param, ok);
    complete(ok, result);
    return ok;
}
int cd_control_f(uint8_t cmd, const uint8_t *param) {
    uint8_t result[8];
    pv2_sdk_deliver(0);
    for (unsigned i = 0; i < 8; ++i) result[i] = 0;
    if (audio_wrapped(cmd, param, result)) return 1;
    int ok = poc_cd_control(cmd, param, result);
    record(cmd, param, ok);
    if (in_callback) complete(ok, result); else complete_deferred(ok, result);
    return ok;
}
int cd_control_b(uint8_t cmd, const uint8_t *param, uint8_t *result) {
    pv2_sdk_deliver(0);
    if (audio_wrapped(cmd, param, result)) return 1;
    int ok = poc_cd_control_b(cmd, param, result);
    record(cmd, param, ok);
    complete(ok, result);
    return ok;
}

int pv2_cd_mode(void) { return mode; }
int pv2_cd_last_com(void) { return last_command; }
uint8_t *pv2_cd_last_pos(void) { return last_position; }
void pv2_cd_flush(void) { }
int pv2_cd_reset(int how) {
    (void)how;
    cd_init();
    last_command = 0; mode = 0;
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
