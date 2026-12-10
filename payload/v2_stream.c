/* Fork of the Crash 2 proof of concept's sdk_stream.c (image-backed libcd streaming: CdlReadN /
 * CdlReadS, CdReady, CdGetSector, ready/data callbacks), unchanged except:
 *   - cd_stream_busy() tells the VSync idle hook (mmce_pipe.c) that a stream
 *     has work (the PoC keeps that state private).
 * Ticks come from the PoC VBlank worker (packet_worker.c, BIOS IRQ variant)
 * and from the idle hook. Sectors are read from the raw image (stride 2352)
 * so 2340/2328-byte modes return real headers. */
#include "pv2_stub.h"
#include "sdk_stream.h"
#include "hooks.h"
#include "mmce_transport.h"
#include <limits.h>

extern volatile uint32_t read_remaining;
extern volatile int read_pumping;
extern void worker_invoke_callback(cd_stream_callback_t, int, uint8_t *);
extern int cd_disc_location(int lba, uint8_t result[8]);
extern int cd_disc_id(uint8_t result[8]);

volatile struct cd_stream_config cd_stream_config = {0x5354524d, 0, 0, 0, 0, 0, 0};
static cd_stream_callback_t sync_callback, ready_callback;
static cd_stream_data_callback_t data_callback;
static int data_pending;
static volatile unsigned active, pumping, dispatching;
static unsigned offset, available, consumed, sector_bytes = 2048;
static int next_lba, delivered_lba, stream_error, ready_event;
static uint8_t reply[8];
static int pending_event;
static int held;   /* completed sector, ready event not yet announced */
/* Setmode bit 6 (XA-ADPCM): the drive sends real-time audio sectors (submode
 * Audio | Real-time) to the SPU and does not report them as data, like
 * DuckStation. No audio path here: such sectors are skipped (silent). In the
 * 2048/2328-byte modes the subheader is read first (raw image only). */
static uint8_t xa_enable, sub_read, sub_bytes[4];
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
volatile uint32_t pv2_dbg_ready_fired, pv2_dbg_get_words, pv2_dbg_unannounced, pv2_dbg_get_refused, pv2_dbg_last_cb, pv2_dbg_last_ev, pv2_dbg_st_site;
#define PV2_COLD __attribute__((noinline, minsize))
#include "st_dma_match.h"

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdReady, cd_ready)
PV2_STUB(CdGetSector, cd_get_sector)
PV2_STUB(CdGetSector2, cd_get_sector2)
/* over the v2_sdk.c state wrappers: these drive the stream callbacks */
PV2_STUB_PRIO(CdReadyCallback, cd_ready_callback, 1)
PV2_STUB_PRIO(CdDataCallback, cd_data_callback, 1)
PV2_STUB(dma_execute, pv2_dma_execute)
int pv2_dma_execute(int channel, void *madr, int unused, int words, uint32_t chcr, int sync, int extra);
/* 1995-era CdRead2 (learned object SYS_95): it drives the CD controller
 * through CD_cw itself, so unlike the SDK 3.3+ CdRead2 (CdControl only, kept
 * in place) it is replaced. Same steps: Setmode; with the stream bit (0x100)
 * the stream library's data_ready_callback becomes the data callback and
 * StCdInterrupt the ready callback; then ReadS. 1 on success, 0 on failure. */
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

static cd_stream_callback_t *slot(uintptr_t address, cd_stream_callback_t *fallback) {
    return address ? (cd_stream_callback_t *)address : fallback;
}
static cd_stream_callback_t get_sync(void) {
    return *slot(cd_stream_config.sync_slot, &sync_callback);
}
static cd_stream_callback_t get_ready(void) {
    return *slot(cd_stream_config.ready_slot, &ready_callback);
}
cd_stream_callback_t cd_sync_callback(cd_stream_callback_t callback) {
    cd_stream_callback_t *p = slot(cd_stream_config.sync_slot, &sync_callback);
    cd_stream_callback_t old = *p; *p = callback; return old;
}
cd_stream_callback_t cd_ready_callback(cd_stream_callback_t callback) {
    cd_stream_callback_t *p = slot(cd_stream_config.ready_slot, &ready_callback);
    cd_stream_callback_t old = *p; *p = callback; return old;
}
cd_stream_data_callback_t cd_data_callback(cd_stream_data_callback_t callback) {
    cd_stream_data_callback_t old = data_callback; data_callback = callback; return old;
}
static void copy_reply(uint8_t *to, const uint8_t *from) {
    if (to) for (unsigned i = 0; i < 8; ++i) to[i] = from[i];
}
static void make_status(uint8_t *result, int error) {
    for (unsigned i = 0; i < 8; ++i) result[i] = 0;
    result[0] = error ? 3 : (active ? 0x22 : 2);
}
static void queue_reply(const uint8_t *result, int event) {
    /* Without a registered Sync callback there is no notification to retain.
       The caller still receives the command result directly. */
    if (get_sync()) { copy_reply(reply, result); pending_event = event; }
}
void cd_stream_stop(void) {
    if (active || offset) crash_mmce_cancel_read();
    active = 0;
    offset = available = consumed = 0; ready_event = 0; held = 0; sub_read = 0;
}
void cd_stream_reset(void) {
    cd_stream_stop(); pending_event = stream_error = 0;
    next_lba = delivered_lba = 0; sector_bytes = 2048; xa_enable = 0; sub_read = 0;
    cd_sync_callback(0); cd_ready_callback(0);
    data_callback = 0; data_pending = 0;
}
void cd_stream_set_location(int lba) {
    cd_stream_stop(); next_lba = delivered_lba = lba;
}
int cd_stream_location(void) { return active ? delivered_lba : next_lba; }

int cd_stream_control(uint8_t command, const uint8_t *p, uint8_t *result) {
    uint8_t response[8];
    int event = 3, error = 0;
    switch (command) {
    case 0x0e:
        if (!p || ((p[0] & 0x30) && mmce_config.stride != 2352)) error = 1;
        else {
            /* A drive keeps reading through Setmode; the new mode applies
             * from the sector it reads next. Lilo & Stitch switches to XA
             * with the filter (0xc8) in the middle of its ReadS stream and
             * then waits for its ring buffer: stopping here stalled it. The
             * partial sector is read again in the new size. */
            int was = active;
            cd_stream_stop();
            sector_bytes = p[0] & 0x20 ? 2340 : (p[0] & 0x10 ? 2328 : 2048);
            xa_enable = p[0] & 0x40;
            if (was && cd_stream_config.capacity >= sector_bytes) { stream_error = 0; active = 1; }
        }
        break;
    case 6: case 0x1b:
        if (p) {
            int lba = cd_pos_to_lba(p);
            if (lba < 0) { error = 1; break; }
            cd_stream_set_location(lba);
        }
        if (cd_stream_config.magic != 0x5354524d || !cd_stream_config.buffer ||
            cd_stream_config.capacity < sector_bytes || next_lba < 0 ||
            mmce_config.magic != 0x45434d4d || mmce_config.slot > 1 ||
            mmce_config.fd > 255 ||
            !((mmce_config.stride == 2352 && (mmce_config.user_offset == 16 || mmce_config.user_offset == 24)) ||
              (mmce_config.stride == 2048 && !mmce_config.user_offset && sector_bytes == 2048))) error = 1;
        else { stream_error = 0; available = consumed = offset = 0; active = 1; }
        break;
    case 8: case 9:
        cd_stream_stop(); event = 2; break;
    case 0x11:
        if (!cd_disc_location(active ? delivered_lba : next_lba, response)) error = 1;
        else { copy_reply(result, response); queue_reply(response, 3); return 1; }
        break;
    case 0x10:
        if (!available) error = 1;
        else if (sector_bytes == 2340) {
            const uint8_t *data = (const uint8_t *)cd_stream_config.buffer;
            copy_reply(result, data); queue_reply(data, 3); return 1;
        } else {
            make_status(response, 1); error = 1;
        }
        break;
    case 0x1a:
        if (!cd_disc_id(response)) error = 1;
        else { copy_reply(result, response); queue_reply(response, 2); return 1; }
        break;
    default: return -1;
    }
    make_status(response, error); copy_reply(result, response);
    queue_reply(response, error ? 5 : event); return !error;
}

/* Ready events with a registered callback are paced like a drive feeding a
 * game that polls between sectors: a completed sector is announced from a
 * VBlank tick, at most one per VBlank, and the next sector is not read
 * before that. The game's foreground then runs between two events (NHL
 * 2000 consumes a sector in its main loop and drops the read if another
 * sector event arrives first). Without the VBlank worker, or after three
 * VBlanks whose guards blocked it, the event is announced where it is. */
struct pv2_irq { uint32_t stack_top, next, own[8]; };   /* mmce_pipe.c */
extern volatile struct pv2_irq pv2_irq;
extern volatile unsigned mmce_irq_active;
static unsigned vblank_seq, fired_seq = ~0u, held_vblanks;
/* A ready callback the launcher never saw (StCdInterrupt in an overlay the
 * game loaded itself) may call its own copy of dma_execute, which waits for
 * the CD data FIFO. Before the first call of each new callback, its calls are
 * scanned for dma_execute (signature, st_dma_match.h); a match gets
 * "j pv2_dma_execute; nop". The patch lands before that copy ever runs (the
 * game flushed the i-cache after loading the overlay), so no flush is needed.
 * A reloaded overlay (jump overwritten) is scanned again. */
static uint32_t st_checked, st_site, st_jump;
PV2_COLD static void st_overlay_check(uint32_t callback) {
    if (st_site && *(volatile uint32_t *)(uintptr_t)st_site != st_jump) st_checked = st_site = 0;
    if (callback == st_checked) return;
    st_checked = callback;
    if (callback < 0x00200000u) callback |= 0x80000000u;   /* KUSEG-linked game */
    uint32_t t = pv2_st_dma_find((const uint8_t *)(uintptr_t)0x80000000u, 0x80000000u, callback, 1024u,
                                 0x80010000u, 0x80200000u);
    if (!t) return;
    st_jump = 0x08000000u | (((uint32_t)(uintptr_t)pv2_dma_execute >> 2) & 0x03ffffffu);
    *(volatile uint32_t *)(uintptr_t)(t + 4u) = 0;
    *(volatile uint32_t *)(uintptr_t)t = st_jump;
    st_site = t;
    DBG(pv2_dbg_st_site = t;)
}
static void fire_held(int from_vblank) {
    if (!held) return;
#ifdef PV2_NO_PACE   /* diagnostic: announce where completed (old behaviour) */
    (void)held_vblanks;
#else
    if (!from_vblank && pv2_irq.next && held_vblanks < 3u) return;
#endif
    if (from_vblank && fired_seq == vblank_seq) return;
    FIRE_DBG(if (!from_vblank) ++pv2_dbg_fire[1];)
    held = 0; held_vblanks = 0; fired_seq = vblank_seq;
    cd_stream_callback_t callback = get_ready();
    if (callback) st_overlay_check((uint32_t)(uintptr_t)callback);
    if (callback) {
        uint8_t result[8]; make_status(result, stream_error); dispatching = 1;
        DBG(++pv2_dbg_ready_fired;)
        DBG(if (stream_error) pv2_dbg_get_refused += 0x100u;   /* debug: error events (bits 8..) */)
        worker_invoke_callback(callback, stream_error ? 5 : 1, result); dispatching = 0;
    }
}
void cd_stream_tick(unsigned budget) {
    if (pumping || dispatching || read_pumping || read_remaining) return;
    if (data_pending) {
        data_pending = 0;
        if (data_callback) {
            dispatching = 1;
            /* The o32 assembly trampoline restores guest GP; a zero-argument
               DMA callback ignores its additional argument registers. */
            worker_invoke_callback((cd_stream_callback_t)data_callback, 0, 0);
            dispatching = 0;
        }
    }
    /* Snapshot the callback before invoking guest code; it may submit another
       command. Its response stays queued until the next controller tick. */
    if (pending_event) {
        int event = pending_event; pending_event = 0;
        cd_stream_callback_t callback = get_sync();
        if (callback) {
            uint8_t result[8]; copy_reply(result, reply); dispatching = 1;
            worker_invoke_callback(callback, event, result); dispatching = 0;
        }
    }
    if (held) { fire_held(0); return; }      /* the ring sector is still unannounced */
    if (!active || !budget || read_remaining) return;
    pumping = 1;
    if (xa_enable && sector_bytes != 2340 && !offset && !sub_read && mmce_config.stride == 2352) {
        /* subheader file, channel, submode, coding at raw offset 16 */
        int got = -1;
        if ((uint32_t)next_lba <= (UINT32_MAX - 16u) / 2352u)
            got = crash_mmce_read_step(mmce_config.slot, (uint8_t)mmce_config.fd,
                                       (uint32_t)next_lba * 2352u + 16u, sub_bytes, 4, 0);
        if (got == CRASH_MMCE_PENDING || got == CRASH_MMCE_BUSY || (got >= 0 && got < 4)) { pumping = 0; return; }
        if (got != 4) {
            stream_error = 1; active = 0; offset = 0; ready_event = 5; crash_mmce_cancel_read();
            pumping = 0; return;
        }
        sub_read = 1;
        if ((sub_bytes[2] & 0x44u) == 0x44u) { sub_read = 0; ++next_lba; pumping = 0; return; }   /* audio */
        pumping = 0; return;
    }
    unsigned length = sector_bytes - offset;
    if (length > budget) length = budget;
    if (length > 2048) length = 2048; /* Staged transport request limit. */
    unsigned skip = sector_bytes == 2340 ? 12 : (sector_bytes == 2328 ? 24 : mmce_config.user_offset);
    int received = -1;
    if (mmce_config.stride && (uint32_t)next_lba <= (UINT32_MAX - skip - offset) / mmce_config.stride)
        received = crash_mmce_read_step(mmce_config.slot, (uint8_t)mmce_config.fd,
            (uint32_t)next_lba * mmce_config.stride + skip + offset,
            (uint8_t *)cd_stream_config.buffer + offset, length, 0);
    if (received == CRASH_MMCE_PENDING || received == CRASH_MMCE_BUSY) { pumping = 0; return; }
    if (received < 0 || (unsigned)received > length) {
        DBG(pv2_dbg_last_cb = (uint32_t)received;)   /* debug: failing step result */
        DBG(pv2_dbg_last_ev = (uint32_t)sector_bytes | ((uint32_t)mmce_config.stride << 16);)
        stream_error = 1; active = 0; offset = 0; ready_event = 5; crash_mmce_cancel_read();
    } else {
        offset += (unsigned)received;
        if (offset != sector_bytes) { pumping = 0; return; }
        sub_read = 0;
        if (xa_enable && sector_bytes == 2340 &&
            (((const uint8_t *)cd_stream_config.buffer)[6] & 0x44u) == 0x44u) {
            offset = 0; ++next_lba; pumping = 0; return;   /* XA audio sector: to the SPU, not data */
        }
        offset = consumed = 0; available = sector_bytes; ready_event = 1;
        delivered_lba = next_lba++;
    }
    pumping = 0;
    if (!get_ready()) { DBG(++pv2_dbg_unannounced;) return; }
    held = 1;
    fire_held(0);
}
/* Called first thing in every VBlank interrupt tick; may_fire = the tick's
 * bus guards allow guest code that may issue CD commands. */
void cd_stream_vblank(int may_fire) {
    ++vblank_seq;
    FIRE_DBG(if (held) { if (dispatching || pumping) pv2_dbg_fire[1] += 0x10000u; else if (may_fire) pv2_dbg_fire[0] += 0x10000u; else ++pv2_dbg_fire[0]; })
    if (held && !dispatching && !pumping) { if (may_fire) fire_held(1); else ++held_vblanks; }
}
int cd_ready(int mode, uint8_t *result) {
    if (held) held_vblanks = 3u;   /* a blocking/polling reader takes it now */
    if (!mode) while (active && !ready_event) cd_stream_tick(2340);
    uint8_t response[8]; make_status(response, stream_error); copy_reply(result, response);
    int event = ready_event; ready_event = 0; return event;
}
int cd_get_sector(void *destination, int words) {
    if (!destination || words < 0 || (unsigned)words > (available - consumed) / 4) { DBG(++pv2_dbg_get_refused;) return 0; }
    /* Word copy, like the CD DMA it replaces: the DMA ignores the address's
     * low two bits, and the stream buffer and `consumed` are word-aligned. */
    uint32_t *to = (uint32_t *)((uintptr_t)destination & ~(uintptr_t)3);
    const uint32_t *from = (const uint32_t *)((const uint8_t *)cd_stream_config.buffer + consumed);
    for (unsigned i = 0; i < (unsigned)words; ++i) to[i] = from[i];
    consumed += (unsigned)words * 4;
    DBG(pv2_dbg_get_words += (unsigned)words;)
    if (data_callback) data_pending = 1;
    return 1;
}
int cd_get_sector2(void *destination, int words) { return cd_get_sector(destination, words); }
int cd_stream_busy(void) { return active || data_pending || pending_event; }
int cd_stream_reading(void) { return active != 0; }
/* libcd's internal dma_execute(channel, madr, ., words, chcr, sync, .): the
 * kept streaming library (StCdInterrupt) moves each sector from the CD into
 * its ring with channel 3 transfers (header 8 words, then the rest). Served
 * from the current stream sector like CdGetSector; the data callback (CD DMA
 * completion in libcd) runs on the next tick, before the next sector. */
int pv2_dma_execute(int channel, void *madr, int unused, int words, uint32_t chcr, int sync, int extra) {
    (void)unused; (void)chcr; (void)extra;
    if (channel != 3 || words <= 0) return 0;
    /* The sixth argument enables the DMA3 completion interrupt (libcd sets
     * channel 3's DICR enable bit only when it is 1): only then does the
     * data callback (StCdInterrupt's data_ready_callback, which marks the
     * ring slot complete) run. The 8-word header read passes 0; raising the
     * callback there marked a rejected header's slot as filled, so the ring
     * stayed "full" and the movie decoder ran on an unassembled frame (NFS
     * III: decoder output wrapped past the end of RAM). */
    int pending = data_pending;
    /* In the whole-sector mode (2340 bytes) StCdInterrupt reads the 12 bytes
     * of header and subheader byte by byte from the CD data register before
     * its DMA (the data FIFO hands out the sector in order); only the 2048
     * user bytes go through DMA. Without a drive those register reads
     * consume nothing here, so the first DMA of a sector starts after them
     * (Tony Hawk's Pro Skater 2: every sector's 8-word STR header check failed
     * on the header bytes). */
    if (sector_bytes == 2340 && consumed == 0) consumed = 12;
    if (!cd_get_sector(madr, words)) return -1;
    if (sync != 1) data_pending = pending;
    return 0;
}
