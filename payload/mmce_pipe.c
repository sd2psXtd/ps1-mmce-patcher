/* SPDX-License-Identifier: MIT
 *
 * MMCE Game Patcher resident MMCE read transport: pipeline-with-ACK only.
 *
 * A specialised copy of exactly the path the resident hooks use, derived from
 *   PoC transport/mmce_transport.c   (SIO ownership, pipelined block)
 *   PoC transport/read_at.c          (pending request)
 *   PoC vendor mmce_fs.c (MFS1 framing, read-at step,
 *                                                abort step; FIXED_BLOCK_BUS)
 * Removed: per-byte-ACK and no-ACK payload modes, the serial receive
 * fallback, buffered/sink read framing, timing statistics, the packet worker
 * variant and every non-read MFS1 command. Fixed protocol fields (headers,
 * positions, footers) still check ACK per byte, exactly as before; payload
 * bytes use the RX-paced two-byte pipeline with block-end ACK settling.
 *
 * Interface (mmce_transport.h): crash_mmce_read_step,
 * crash_mmce_prefetch, crash_mmce_cancel_read, mmce_baud, mmce_ack.
 */
#include "pv2_stub.h"
#include "mmce_transport.h"
#include "mmce/mmce_fs.h"
#include "hooks.h"
#include "burst_rate.h"
#include "starter.h"

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdRead, cd_read)
PV2_STUB(CdReadSync, cd_read_sync)

/* State of one cooperative exact read (read_at_step): each step returns 1 at
 * a storage BUSY boundary, 0 only for an exact completed read, or an error.
 * No SIO selection survives a return. asked 1: the device has the request, 2: and sent all of it. */
typedef struct {
    uint8_t *data;
    uint32_t offset, requested, total;
    uint16_t sequence, idle_polls;
    uint8_t handle, asked, prepare_only;
} mmce_fs_read_state_t;

#define R8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define R16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define DATA R8(0xbf801040)
#define STAT R32(0xbf801044)
#define MODE R16(0xbf801048)
#define CTRL R16(0xbf80104a)
#define BAUD R16(0xbf80104e)
#define ISTAT R32(0xbf801070)

enum { FS_READ_FILE = 0x03, FS_WRITE_FILE = 0x04, FS_SEEK_FILE = 0x05, FS_POLL = 0x0d, FS_ABORT = 0x0e, FS_READ_AT = 0x14,
       STREAM_BLOCK_READY = 0x01, STREAM_COMPLETE = 0x02, STREAM_ZEROS = 0xac, STATUS_BUSY = 0xf0 };

/* baud: calibrated by the launcher, raised by read_result. ack: always
 * SIO_BLOCK_ACK_LAST, the only payload mode there is here. */
/* Per-boot values written by the launcher (for modules into the pack, at every
 * start): calibrated baud, payload ACK policy, pack handle. */
/* burst: for pv2_burst_step: handle of the mounted disc (bits 0-3), trouble at
 * the burst rate in use (4-13), number of that rate (14 and up). */
/* ladder: the rates (burst_rate.h). */
/* The launcher does not know the last two (read_result, burst_count); here
 * they take less code than on their own. */
struct pv2_session { uint32_t baud, ack, pack_fd, burst; uint16_t ladder[BURST_LADDER]; uint32_t failures, good; };
volatile struct pv2_session pv2_session = {0x88, SIO_BLOCK_ACK_LAST, 0xff, 0, {0}, 0, 0};
#define mmce_baud pv2_session.baud
#define mmce_ack pv2_session.ack
/* Read path, written by the launcher at install time: pv2_file_step for a
 * byte-addressed image file, pv2_sector_step for a mounted disc
 * (ps1-mmce-disc.md; fd = disc handle, offsets lba * 2048 + n). Only the
 * selected path is installed. */
typedef int (*pv2_read_step_t)(unsigned, uint8_t, uint32_t, void *, uint32_t, int);
pv2_read_step_t volatile mmce_read_impl;
/* With a module pack, mmce_read_impl = pv2_redirect_step and this holds the
 * path for every non-redirected read. */
pv2_read_step_t volatile pv2_base_impl;
/* With pv2_burst_step installed as the read path: the path it falls back to. */
pv2_read_step_t volatile pv2_burst_base;

/* ---- SIO ownership (mmce_transport.c) ----
 * Stream variant: the PoC VBlank worker (packet_worker.c) also transfers
 * from the interrupt. A transaction never
 * waits for the bus (cooperative: BUSY at once), in the interrupt or not. */
#ifdef MMCE_PACKET_WORKER
volatile uint8_t pv2_in_step;   /* interrupts are masked, by us (v2_stream.c fire_held) */
extern volatile uint32_t pv2_quiet, pv2_irq_busy;   /* v2_irq.S */
#define QUIET_CYCLES 25800u                         /* 0.76 ms of root counter 0 (irq_quiet, v2_irq.S) */
#define T0_MODE R16(0xbf801104)
#define T0_TARGET R16(0xbf801108)
/* packet_worker.c reads the calibrated baud as a variable (its tick budget):
 * the first field of pv2_session under a second name. */
extern volatile uint32_t pv2_worker_baud __attribute__((alias("pv2_session")));
#endif
static uint32_t saved_status;
static uint16_t saved_mode, saved_baud, saved_ctrl;
static volatile unsigned owned;
static int cooperative;

static void wait_us(uint32_t us) {
    while (us) {
        uint32_t part = us > 1000 ? 1000 : us;
        uint32_t loops = part * 12;
        __asm__ volatile(".set push\n\t.set noreorder\n1:\n\taddiu %0,%0,-1\n\tbnez %0,1b\n\tnop\n\t.set pop"
                         : "+r"(loops) :: "memory");
        us -= part;
    }
}
static int wait_status(uint32_t mask, uint32_t expected) {
    for (unsigned i = 0; i < 100000; ++i) if ((STAT & mask) == expected) return 0;
    return -1;
}
static uint32_t lock_cpu(void) {
    uint32_t saved, masked;
    __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(saved));
    masked = saved & ~1u;
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(masked) : "memory");
    return saved;
}
static void unlock_cpu(uint32_t saved) {
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(saved) : "memory");
}
/* Selection timing: at least SEL_IDLE_US between two selections of ours, whatever comes before the first.
 * The card needs a few us (it starts its state machines over in the SEL interrupt). */
#ifndef SEL_IDLE_US
#define SEL_IDLE_US 100
#define SEL_SETUP_US 15
#define DESEL_US 15
#endif
static int select_slot(unsigned slot) {
    if (slot > 1 || owned) return -1;
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        uint32_t status = lock_cpu();
        uint16_t control = CTRL;
        /* Selected, or its interrupt is awaited. One that nobody awaits stays set after the BIOS has read a memory card: a game that
         * looks for cards all the time got no sector any more (Star Ocean 2). */
        if ((control & 2) || (ISTAT & R16(0xbf801074) & 0x80)) {
            unlock_cpu(status);
            if (cooperative || !(status & 1) || attempt == 31) return CRASH_MMCE_BUSY;
            wait_us(100);
            continue;
        }
        saved_status = status; saved_mode = MODE; saved_baud = BAUD; saved_ctrl = control; owned = 1;
        CTRL = 0x40; MODE = 0x0d; BAUD = 0x88; CTRL = 0;
        wait_us(SEL_IDLE_US); CTRL = (uint16_t)(0x1003 | (slot ? 0x2000 : 0)); wait_us(SEL_SETUP_US);
        return 0;
    }
    return -1;
}
static int xfer(uint8_t tx, uint8_t *rx, int ack) {
    if (wait_status(0x80, 0)) return -3;
    CTRL |= 0x10;
    if (wait_status(1, 1)) return -1;
    DATA = tx;
    if (wait_status(2, 2)) return -2;
    *rx = DATA;
    if (STAT & 8) return -5;
    if (ack && (wait_status(0x200, 0x200) || wait_status(0x80, 0))) return -3;
    if (BAUD == 0x88) wait_us(3);
    return 0;
}
/* Releases of the bus by an MMCE transaction: the IRQ tick's pad quiet time
 * applies only when one of its steps actually selected the card. */
static uint32_t bus_releases __attribute__((unused));   /* read only by the IRQ tick (stream build) */
static void deselect(void) {
    if (!owned) return;
    CTRL = 0; wait_us(DESEL_US);
    ++bus_releases;
    ISTAT = ~UINT32_C(0x80); CTRL = 0x10;
    MODE = saved_mode; BAUD = saved_baud; CTRL = (uint16_t)(saved_ctrl & ~0x50u);
    uint32_t status = saved_status; owned = 0;
    unlock_cpu(status);
}
#if defined(PV2_DEBUG) || (defined(PV2_DBG_MOVIE) || defined(PV2_DBG_SOUND)) && defined(MMCE_STREAM)
/* Test builds only: one line of text to the sd2psx USB serial (MMCE command
 * 0x26 in the patched firmware: reserved, length, bytes). */
static int debug_line(const char *text) {
    uint8_t r;
    unsigned n = 0;
    while (text[n] && n < 60u) ++n;
    if (select_slot(mmce_config.slot)) return -1;
    int e = xfer(0x81, &r, 1) || xfer(0x26, &r, 1) || xfer(0, &r, 1) || xfer((uint8_t)n, &r, 1);
    for (unsigned i = 0; !e && i < n; ++i) e = xfer((uint8_t)text[i], &r, i + 1u < n);
    deselect();
    return e ? -1 : 0;
}
static char *debug_hex(char *p, const char *tag, uint32_t v) {
    while (*tag) *p++ = *tag++;
    for (int s = 28; s >= 0; s -= 4) { unsigned d = (v >> s) & 15u; *p++ = (char)(d < 10 ? '0' + d : 'a' + d - 10); }
    *p++ = ' ';
    return p;
}
#endif
#ifdef PV2_DEBUG_MORE
/* transport profile (HBlank T1 only): payload bytes/lines, transactions/lines */
volatile uint32_t pv2_prof_pb, pv2_prof_pl, pv2_prof_tc, pv2_prof_tl;
static uint16_t prof_t0;
#define PROF_T1 (*(volatile uint16_t *)0xbf801110)
#define PROF_OK() ((*(volatile uint16_t *)0xbf801114) & 0x100)
#endif
/* RX-paced two-byte pipeline. ACK pulses can merge, so the last one is not
 * looked for but given time to end. */
static int receive_pipelined_(uint8_t *dst, uint32_t length);
static int __attribute__((unused)) receive_pipelined(uint8_t *dst, uint32_t length) {
#ifdef PV2_DEBUG_MORE
    uint16_t t = PROF_T1;
    int e = receive_pipelined_(dst, length);
    uint16_t d = (uint16_t)(PROF_T1 - t);
    if (!e && length >= 256u && d < 2000u && PROF_OK()) { pv2_prof_pb += length; pv2_prof_pl += d; }
    return e;
#else
    return receive_pipelined_(dst, length);
#endif
}
static int receive_pipelined_(uint8_t *dst, uint32_t length) {
    uint32_t sent = 0, done = 0;
    CTRL |= 0x10;
    if (length) { if (wait_status(1, 1)) return -1; DATA = 0; sent = 1; }
#ifdef PV2_RX_EAGER
    /* Test option: the next byte is queued as soon as the TX buffer is free
     * (the previous byte has started), at most two bytes ahead of RX. The
     * queued byte then waits only for the device's /ACK, not for this loop. */
    for (unsigned spins = 0; done < length;) {
        uint32_t state = STAT;
        if (state & 8) return -5;
        if ((state & 1) && sent < length && sent - done < 2u) { DATA = 0; ++sent; }
        if (state & 2) { dst[done++] = DATA; spins = 0; }
        else if (++spins > 100000u) return -2;
    }
#else
    while (done < length) {
        if (wait_status(2, 2)) return -2;
        uint32_t state = STAT;
        if (state & 8) return -5;
        if (sent < length && (state & 1)) { DATA = 0; ++sent; }
        dst[done++] = DATA;
        if (sent < length && sent == done) { if (wait_status(1, 1)) return -1; DATA = 0; ++sent; }
    }
#endif
    wait_us(8);
    return 0;
}

#ifdef PV2_NOACK_PAYLOAD
/* Test option: payload without /ACK (sd2psx PS1_MMCE_FS_NOACK_PAYLOAD_REQUEST,
 * 0xA6). One byte at a time, each written after the previous one arrived: a
 * byte queued during a transfer is only started by an /ACK (DuckStation
 * timing model). Needs a core that completes bytes without /ACK. */
#define PV2_ACK_REQUEST 0xa6
static int receive_payload(uint8_t *dst, uint32_t length) {
    CTRL |= 0x10;
    for (uint32_t i = 0; i < length; ++i) {
        if (wait_status(1, 1)) return -1;
        DATA = 0;
        if (wait_status(2, 2)) return -2;
        if (STAT & 8) return -5;
        dst[i] = DATA;
    }
    return 0;
}
#else
#define PV2_ACK_REQUEST 0xa5
/* The device ACKs the last byte only when it knows what follows the block: up
 * to 1 ms later if the SD card is slow. So that byte waits for its own ACK; the
 * pipeline's fixed pause read 0xFF for "available" then, and as the retry
 * dropped what the device had read ahead, often again and again. */
static int receive_payload(uint8_t *dst, uint32_t length) {
    int error = receive_pipelined(dst, length - 1u);
    return error ? error : xfer(0, dst + length - 1u, 1);
}
#endif

/* ---- MFS1 framing (mmce_fs.c) ---- */
static int active;
static void close_transaction(void) {
#ifdef PV2_DEBUG_MORE
    if (active) { uint16_t d = (uint16_t)(PROF_T1 - prof_t0); if (d < 2000u && PROF_OK()) { ++pv2_prof_tc; pv2_prof_tl += d; } }
#endif
    if (active) deselect();
    active = 0;
}
/* Header at the session's rate: the device queues each header response before
 * it ACKs, so any rate works for it. A failed one is a failed read: read_result
 * asks again, in the end at 0x88. */
static int begin_transaction(unsigned slot, uint8_t command) {
    uint8_t response;
    uint16_t baud = (uint16_t)mmce_baud;
    active = 0;
#ifdef PV2_DEBUG_MORE
    prof_t0 = PROF_T1;
#endif
    int selected = select_slot(slot);
    if (selected) return selected == MMCE_FS_BUSY ? selected : MMCE_FS_TRANSPORT;
    active = 1;
    BAUD = baud;   /* nothing clocked yet in this selection */
    if (xfer(0x81, &response, 1) || xfer(0x28, &response, 1) || xfer(command, &response, 1) || response != 0x5a) goto transport;
    /* Reserved header byte: 0xA5 asks the
     * device (sd2psx, PS1_MMCE_FS_FAST_ACK_REQUEST) for its short ACK delay
     * (0.8 us instead of 3.2 us) for the rest of this selection. Only at
     * reloads <= 0x20, where the last bit ends < 0.5 us after its rising
     * edge, so the ACK still follows the byte. Older firmware ignores it. */
    int e = xfer(baud <= 0x20u ? PV2_ACK_REQUEST : 0, &response, 1);
    /* Unknown subcommand: the device answers 0xFF here and ends the
     * selection, so this byte gets no ACK (reported as REPLY, not transport). */
    if (e == -3 && response == 0xff) goto reply;
    if (e) goto transport;
    if (response != 0x00) goto reply;
    return MMCE_FS_OK;
transport:
    close_transaction(); return MMCE_FS_TRANSPORT;
reply:
    close_transaction(); return MMCE_FS_REPLY;
}
/* The selection terminator (0xFF, the card's last response) is not clocked.
 * It is the only byte the card never ACKs, and the MiSTer core's SNAC port
 * completes an unACKed memory-card byte only after its late-ACK window
 * (60000 cycles, ~1.8 ms, ~28 scanlines): on MiSTer it was ~3/4 of every
 * transaction (an empty POLL took 37 lines). The device queues the
 * terminator as its final action, after all command state is committed, and
 * the ACK of the previous byte (checked by the caller) means it is queued;
 * deselecting resets the device's port state (PIO restart, TX FIFO drained).
 * Every field before it is still checked. PV2_READ_TERMINATOR restores the
 * old behaviour (A/B diagnostics). */
static int finish_transaction(void) {
#ifdef PV2_READ_TERMINATOR
    uint8_t response;
    int error = xfer(0, &response, 0);
    close_transaction();
    if (error) return MMCE_FS_TRANSPORT;
    return response == 0xff ? MMCE_FS_OK : MMCE_FS_REPLY;
#else
    close_transaction();
    return MMCE_FS_OK;
#endif
}
static int send_zeroed(uint8_t value) {
    uint8_t response;
    if (xfer(value, &response, 1)) return MMCE_FS_TRANSPORT;
    return response == 0 ? MMCE_FS_OK : MMCE_FS_REPLY;
}
static int send_u16(uint16_t v) { int e = send_zeroed((uint8_t)(v >> 8)); return e ? e : send_zeroed((uint8_t)v); }
static int send_u32(uint32_t v) {
    int e = MMCE_FS_OK;
    for (unsigned shift = 24; !e && shift <= 24; shift -= 8) e = send_zeroed((uint8_t)(v >> shift));
    return e;
}
static int receive_byte(uint8_t *v) { return xfer(0, v, 1) ? MMCE_FS_TRANSPORT : MMCE_FS_OK; }
/* Fixed fields: ACK checked on every byte. */
static int receive_fixed(uint8_t *dst, uint32_t length) {
    for (uint32_t i = 0; i < length; ++i) if (xfer(0, dst + i, 1)) return MMCE_FS_TRANSPORT;
    return MMCE_FS_OK;
}
static uint16_t be16(const uint8_t *b) { return (uint16_t)(((uint16_t)b[0] << 8) | b[1]); }
static uint32_t be32(const uint8_t *b) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

#ifdef MMCE_DISC_SERVICES
#include "disc_services.h"
/* GET_SUBQ_AT (ps1-mmce-disc.md): the device answers in this selection from
 * its mounted table, even between a staged read's BUSY and POLL, with the
 * result and the 8 GetlocP bytes; asked only between the first and the last
 * overridden LBA (a GetlocP poll elsewhere costs no transaction). Only OK replaces the computed position;
 * anything else (NOT_FOUND, a busy bus, a device without the command) leaves
 * it, as on a disc without overrides. */
void pv2_subq_find(int lba, uint8_t out[8]) {
    uint8_t r[9];   /* a transfer error must not leave a half-written position */
    if ((uint32_t)lba < cd_disc_config.subq_first || (uint32_t)lba > cd_disc_config.subq_last ||
        begin_transaction(mmce_config.slot, 0x17)) return;
    int e = send_zeroed((uint8_t)mmce_config.fd) || send_u32((uint32_t)lba) || receive_fixed(r, sizeof r);
    close_transaction();
    if (!e && r[0] == MMCE_FS_RESULT_OK) for (unsigned i = 0; i < 8; ++i) out[i] = r[1 + i];
}
#endif

static int abort_step(unsigned slot) {
    uint8_t response;
    int selected = select_slot(slot);
    if (selected) return selected == MMCE_FS_BUSY ? selected : MMCE_FS_TRANSPORT;
    active = 1;
    if (xfer(0x81, &response, 1) || xfer(0x28, &response, 1) || xfer(FS_ABORT, &response, 1)) {
        close_transaction(); return MMCE_FS_TRANSPORT;
    }
    if (response != 0x5a) { close_transaction(); return MMCE_FS_REPLY; }
    if (xfer(0, &response, 0)) { close_transaction(); return MMCE_FS_TRANSPORT; }
    if (response == 0xff) { close_transaction(); return MMCE_FS_OK; }
    if (response != STATUS_BUSY) { close_transaction(); return MMCE_FS_REPLY; }
    /* BUSY above was read without ACK: clock the terminator here (rare path) */
    int error = xfer(0, &response, 0);
    close_transaction();
    if (error) return MMCE_FS_TRANSPORT;
    return response == 0xff ? 1 : MMCE_FS_REPLY;
}

/* One poll-delivered transfer: drain ready blocks or finish the footer. */
/* Drain bound of the current step (request bytes; 0 = none): pv2_file_step. */
static uint32_t rx_stop;
#ifdef PV2_DEBUG
/* The first and the last failed step of a file read: error, phase, last status
 * and result byte; bytes received; offset. Then failures so far, and the last
 * block header (or 0xaa0000.. available, 0xbb0000.. status) that was wrong. */
static uint32_t dbg_fail[8];
static uint8_t dbg_status, dbg_result;
#define DBG_REPLY(s, r) (dbg_status = (s), dbg_result = (r))
#define DBG_FRAME(what, sequence) (dbg_fail[7] = (what), dbg_result = (uint8_t)(sequence))
#else
#define DBG_REPLY(s, r) ((void)0)
#define DBG_FRAME(what, sequence) ((void)0)
#endif
static int receive_read_transfer(uint8_t status, mmce_fs_read_state_t *s, int *done, uint8_t *result) {
    while (status == STREAM_BLOCK_READY) {
        uint8_t header[4], available;
        uint32_t remaining = s->requested - s->total;
        uint16_t expected = remaining > MMCE_FS_BLOCK_SIZE ? MMCE_FS_BLOCK_SIZE : (uint16_t)remaining;
        int error = receive_fixed(header, 4);
        if (error) return error;
        uint16_t length = be16(header + 2);
        if (be16(header) != s->sequence || !length || length > expected) { DBG_FRAME(be32(header), s->sequence); return MMCE_FS_REPLY; }
        if (receive_payload(s->data + s->total, length)) return MMCE_FS_TRANSPORT;
        error = receive_byte(&available);
        if (error) return error;
        if (available > 1U || (length < expected && available)) { DBG_FRAME(0xaa000000u | available, s->sequence); return MMCE_FS_REPLY; }
        s->total += length;
        ++s->sequence;
        /* Budget reached with more blocks ready: stop here. The device
         * committed this block before sending "available" and queued the
         * next block's status (the ACK just checked); deselecting leaves that
         * block unsent, and the next POLL resumes with it (same sequence). */
        if (available && rx_stop && s->total >= rx_stop) { close_transaction(); return MMCE_FS_OK; }
        if (!available) {
            error = finish_transaction();
            *done = !error && s->total == s->requested;
            if (*done) *result = MMCE_FS_RESULT_OK;
            return error;
        }
        error = receive_byte(&status);
        if (error) return error;
        if (status != STREAM_BLOCK_READY && status != STREAM_COMPLETE) { DBG_FRAME(0xbb000000u | status, s->sequence); return MMCE_FS_REPLY; }
    }
    if (status != STREAM_COMPLETE) {
        *result = status;
        int error = finish_transaction();
        return error ? error : MMCE_FS_REPLY;
    }
    uint8_t body[5];
    int error = receive_fixed(body, 5);
    if (error) close_transaction(); else error = finish_transaction();
    if (error) return error;
    *result = body[0];
    DBG_REPLY(status, body[0]);
    if (be32(body + 1) != s->total) return MMCE_FS_REPLY;
    *done = 1;
    return MMCE_FS_OK;
}

/* Cooperative exact READ_AT (sd2psx 0x14): one positionless transaction; the
 * device serves it from its read-ahead ring, so a hit streams in the same
 * transaction. Required: firmware without it answers the header with 0xFF and
 * the read fails (no fallback). */
static int read_at_step(unsigned slot, mmce_fs_read_state_t *s) {
    for (;;) {
        /* A prefetch must not deliver: with a hit it deselects before the first
         * block; the device commits a block only after sending it whole, so the
         * next POLL starts with this block. */
        if (s->asked && s->prepare_only) return 1;
        uint8_t first = 0, result = MMCE_FS_RESULT_INTERNAL;
        int error = begin_transaction(slot, s->asked ? FS_POLL : FS_READ_AT);
        if (error) return error;
        error = send_zeroed(s->asked ? 0 : s->handle);
        if (!s->asked) {
            uint32_t blocks = (s->requested + MMCE_FS_BLOCK_SIZE - 1U) / MMCE_FS_BLOCK_SIZE;
            if (!error) error = send_u32(s->offset);
            if (!error) error = send_u32(blocks << 16 | (s->requested - (blocks - 1U) * MMCE_FS_BLOCK_SIZE));
        }
        if (!error) error = receive_byte(&first);
        DBG_REPLY(first, 0);
        if (error) { close_transaction(); return error; }
        if (first == STATUS_BUSY) {
            error = finish_transaction();
            if (error) return error;
            if (!s->asked) { s->asked = 1; continue; }
            if (++s->idle_polls >= MMCE_FS_POLL_LIMIT) return MMCE_FS_REPLY;
            return 1;
        }
        s->idle_polls = 0; s->asked = 1;
        if (s->prepare_only) { close_transaction(); return 1; }
        int done = 0;
        error = receive_read_transfer(first, s, &done, &result);
        close_transaction();
        if (error) return error;
        if (done) {
            s->asked = 2;
            return result != MMCE_FS_RESULT_OK || s->total != s->requested ? MMCE_FS_REPLY : MMCE_FS_OK;
        }
        if (rx_stop && s->total >= rx_stop) return 1;
    }
}

/* ---- pending request (read_at.c) ---- */
/* Result of a read step. A read that failed is asked for again; after every
 * fourth failure of the link in a row at a slower rate (what the launcher
 * measured can end when somebody plugs in a controller). If nothing helps, the
 * caller gets the error. */
enum { READ_FAILURES = 48 };
static __attribute__((noinline)) int read_result(int n) {
    struct pv2_session *session = (struct pv2_session *)&pv2_session;
    uint32_t failures = 0;
    int result = n;
    if (n <= 0) {
        if (n != MMCE_FS_TRANSPORT && n != MMCE_FS_REPLY) return n;
        failures = session->failures + 1u;
        if (failures < READ_FAILURES) result = CRASH_MMCE_PENDING; else failures = 0;
        if (n == MMCE_FS_TRANSPORT && !(failures & 3u) && session->baud < 0x88u) session->baud += session->baud / 4u;
    }
    session->failures = failures;
    return result;
}
static mmce_fs_read_state_t pending;
static unsigned pending_slot;
static int pending_active, abort_pending;
static unsigned abort_polls;

static int sec_active, sec_done;
void crash_mmce_cancel_read(void) {
    if (pending_active) { abort_pending = 1; abort_polls = 0; }
    pending_active = 0;
    sec_active = 0; sec_done = 0;
}
/* The ABORT a cancelled read still owes the device. 0 = nothing (left) to do;
 * CRASH_MMCE_BUSY = the device is still stopping the read (not PENDING, which
 * is 0: a read started then was cancelled by the next ABORT, for ever). */
static int finish_abort(void) {
    if (abort_pending) {
        int e = abort_step(pending_slot);
        if (e == 1) return ++abort_polls < MMCE_FS_POLL_LIMIT ? CRASH_MMCE_BUSY : MMCE_FS_REPLY;
        if (e) return e;
        abort_pending = 0;
    }
    return 0;
}
/* Partial delivery: a read of the image's user data asks the device for the
 * rest of that sector's 2048 user bytes at once (one SEEK + READ per sector
 * instead of one per call) and hands bytes to the caller as their blocks
 * arrive, at most `length` per call; each POLL drains only the blocks the
 * call asked for (rx_stop), so a step's cost follows its byte budget. Every
 * caller's destination maps linearly to image offsets and holds the whole
 * sector (CdRead: the game's sector buffer; stream: the 2352-byte buffer), so
 * bytes past `length` land where the next call asks for them. Other handles
 * (the pack) keep exact requests. */
static uint32_t pending_delivered;
int pv2_file_step(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length,
                  int prepare_only) {
    if (!length) crash_mmce_cancel_read();          /* pv2_burst_step: the link is needed */
    int aborted = finish_abort();
    if (aborted || !length) return aborted;
    if (slot > 1 || !destination || length > UINT32_MAX - offset) return MMCE_FS_ARGUMENT;
    if (length > 2048u) length = 2048u;
    if (!pending_active) {
        uint32_t request = length, stride = mmce_config.stride, user = mmce_config.user_offset;
        if (fd == (uint8_t)mmce_config.fd && (stride == 2048u || stride == 2352u) && offset >= user) {
            uint32_t within = (offset - user) % stride;
            if (within + length <= 2048u) request = 2048u - within;
        }
        pending = (mmce_fs_read_state_t){.data = destination, .offset = offset, .requested = request, .handle = fd};
        pending_slot = slot; pending_active = 1; pending_delivered = 0;
    } else if (pending_slot != slot || pending.handle != fd || pending.offset + pending_delivered != offset ||
               pending.data + pending_delivered != (uint8_t *)destination) return MMCE_FS_ARGUMENT;
    uint32_t want = pending.requested - pending_delivered;
    if (want > length) want = length;
    if (pending.total < pending_delivered + want) {
        pending.prepare_only = (uint8_t)prepare_only;
        rx_stop = pending_delivered + want;
        int e = read_at_step(slot, &pending);
        rx_stop = 0;
        if (e == CRASH_MMCE_BUSY) return e;
#ifdef PV2_DEBUG
        if (e < 0) {
            uint32_t *to = dbg_fail + (dbg_fail[6] ? 3 : 0);
            to[0] = (uint32_t)(e & 0xff) << 24 | (uint32_t)pending.asked << 16 | (uint32_t)dbg_status << 8 | dbg_result;
            to[1] = pending.total; to[2] = pending.offset; ++dbg_fail[6];
        }
#endif
        if (e < 0) { crash_mmce_cancel_read(); return e; }
    }
    if (prepare_only) return CRASH_MMCE_PENDING;   /* a prefetch never delivers (its result is not consumed) */
    uint32_t ready = pending.total - pending_delivered;
    if (!ready) return CRASH_MMCE_PENDING;
    if (ready > want) ready = want;
    pending_delivered += ready;
    if (pending_delivered == pending.requested) {
        if (pending.asked != 2) { crash_mmce_cancel_read(); return MMCE_FS_REPLY; }   /* all bytes, no footer */
        pending_active = 0;
    }
    return (int)ready;
}

/* ---- disc mode: one READ_SECTORS(lba, 1, DATA) per sector, received
 * directly into the game's 2048-byte destination of that sector ---- */
enum { FS_READ_SECTORS = 0x12 };
static uint32_t sec_lba;
static uint8_t *sec_base;
static uint32_t sec_received;
static uint16_t sec_sequence, sec_idle;

static int sector_submit(unsigned slot, uint8_t fd, uint32_t lba) {
    uint8_t first;
    int error = begin_transaction(slot, FS_READ_SECTORS);
    if (error) return error;
    error = send_zeroed(fd);
    if (!error) error = send_u32(lba);
    if (!error) error = send_u16(1);
    if (!error) error = send_zeroed(0);                     /* DATA */
    if (!error) error = receive_byte(&first);
    if (error) { close_transaction(); return error; }
    if (first != STATUS_BUSY) { close_transaction(); return MMCE_FS_REPLY; }
    return finish_transaction();
}
/* One POLL selection. 0 = progress or busy, <0 error. Drains ready blocks
 * until `stop` bytes of the sector are in (the step's budget), as the file
 * path does (rx_stop): the device commits a block before its "available"
 * byte, so deselecting there leaves the next block for the next POLL. */
static int sector_poll(unsigned slot, uint32_t stop) {
    uint8_t status = 0;
    int error = begin_transaction(slot, FS_POLL);
    if (error) return error;
    error = send_zeroed(0);
    if (!error) error = receive_byte(&status);
    if (error) { close_transaction(); return error; }
    if (status == STATUS_BUSY) {
        error = finish_transaction();
        if (!error && ++sec_idle >= MMCE_FS_POLL_LIMIT) error = MMCE_FS_REPLY;
        return error;
    }
    sec_idle = 0;
    while (status == STREAM_BLOCK_READY) {
        uint8_t header[4], available;
        error = receive_fixed(header, 4);
        if (error) break;
        uint16_t length = be16(header + 2);
        if (be16(header) != sec_sequence || !length || length > 2048u - sec_received) { error = MMCE_FS_REPLY; break; }
        if (receive_payload(sec_base + sec_received, length)) { error = MMCE_FS_TRANSPORT; break; }
        sec_received += length; ++sec_sequence;
        error = receive_byte(&available);
        if (error) break;
        if (!available) {
            error = finish_transaction();
            if (!error && sec_received == 2048u) { sec_active = 0; sec_done = 1; }
            return error;
        }
        if (sec_received >= stop) { close_transaction(); return 0; }
        error = receive_byte(&status);
        if (error) break;
    }
    /* A COMPLETE footer (or anything else) before the sector is fully
     * delivered means the device ended the stream early: failure. */
    if (!error) error = MMCE_FS_REPLY;
    close_transaction();
    return error;
}
int pv2_sector_step(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length,
                    int prepare_only) {
    uint32_t lba = offset / 2048u, within = offset % 2048u;
    uint8_t *base = (uint8_t *)destination - within;

    if (!length) crash_mmce_cancel_read();          /* pv2_burst_step: the link is needed */
    int aborted = finish_abort();
    if (aborted || !length) return aborted;
    if (slot > 1 || !destination || within + length > 2048u) return MMCE_FS_ARGUMENT;
    int same = lba == sec_lba && base == sec_base;
    /* already in: a POLL drains whole blocks, so it can run ahead of the call
     * (a prefetch never delivers: its bytes count when the reader takes them) */
    if ((sec_done || sec_active) && same && within + length <= sec_received)
        return prepare_only ? CRASH_MMCE_PENDING : (int)length;
    if (sec_active && !same) { crash_mmce_cancel_read(); return CRASH_MMCE_PENDING; }
    if (!sec_active) {
        int e = sector_submit(slot, fd, lba);
        if (e) { if (e != CRASH_MMCE_BUSY) crash_mmce_cancel_read(); return e; }
        sec_lba = lba; sec_base = base; sec_received = 0; sec_sequence = 0; sec_idle = 0;
        sec_active = 1; sec_done = 0; pending_active = 1; pending_slot = slot;
        if (prepare_only) return CRASH_MMCE_PENDING;
    }
    if (prepare_only) return CRASH_MMCE_PENDING;
    int e = sector_poll(slot, within + length);
    if (e == CRASH_MMCE_BUSY) return e;
    if (e < 0) { crash_mmce_cancel_read(); return e; }
    if (within + length <= sec_received) {
        if (sec_done) pending_active = 0;
        return (int)length;
    }
    return CRASH_MMCE_PENDING;
}

/* ---- disc mode: READ_SECTORS_BURST (sd2psx doc/ps1-mmce-burst.md) ----
 * Sectors of the mounted disc in pieces of 256 bytes (412 with the header: five
 * reach to the end of the user data, 2060), sent without an /ACK per
 * byte and checked by two sums that start from what was asked for (sector,
 * piece, format, disc). Every selection is a request of its own: no session
 * to poll, resume or abort. Each call receives exactly its own bytes, so
 * nothing is written outside the destination. More than 2048 bytes are a whole
 * RAW_NOSYNC sector (cd_stream_tick) or the user data of consecutive sectors
 * (cd_worker_pump, whole pieces): a request of its own per sector would cost a
 * quarter of the time.
 * Anything that is not made of whole pieces (the end of the sector may be
 * shorter), and what the device refuses, goes through pv2_burst_base
 * (READ_SECTORS or READ_AT, every byte acknowledged; pv2_burst_last if there is no room for that).
 *
 * The rate: what the wiring takes differs from console to console (cable,
 * card adapter, what is plugged into the controller port), so there are
 * BURST_RATES, each about a fifth slower than the one before. The launcher
 * lists those that work (burst_rate.h), the base path comes after them. From there
 * a bad piece counts 128, a busy answer 4, a good piece takes back 32; 1024 is
 * the next slower rate. So a rate stays in use while fewer than a fifth of its
 * pieces fail: about what a slower rate would cost. Every BURST_TRY good pieces
 * (100 KB) the faster rate gets one try, from the base path every four reads.
 * The rest of a sector is often zero: a fifth of a movie's pieces, half of Ape Escape's. The card then says so
 * (STREAM_ZEROS, never as its first answer: the sums of the piece before tell whose zeros they are).
 * DMA stands still during the pieces and goes on after them: it holds the CPU up at random, SCK
 * pauses then, and a tenth to a half of the pieces beside the MDEC's failed at any rate. (Pauses
 * of our own after every byte helped with the GPU's, at a quarter of the speed.) */
enum { FS_READ_SECTORS_BURST = 0x18, BURST_PIECE = 256, BURST_RAW_PIECE = 412, BURST_SEED = 0x31425344, BURST_REFUSED = 1 };
enum { BURST_ZEROS = 4 };              /* in the format: the card may tell that the rest of a sector is zero, instead of sending it */
enum { BURST_BAD = 128 << 4, BURST_BUSY = 4 << 4, BURST_GOOD = 32 << 4, BURST_TROUBLE = 1023 << 4, BURST_RATE = 14,
       BURST_TRY = 256 };
int burst_rx(uint32_t *data, uint32_t bytes, uint32_t seed, unsigned speed);
#define DPCR R32(0xbf8010f0)          /* which DMA channels may run */
#define KEEP(v) __asm__("" : "+r"(v))   /* in one register: the compiler would rather make it again */
static __attribute__((noinline)) void burst_count(uint32_t trouble) {
    struct pv2_session *session = (struct pv2_session *)&pv2_session;
    KEEP(session);
    uint32_t was = session->burst, before = was & BURST_TROUBLE, now = was + trouble;
    if ((now ^ was) >> BURST_RATE) now &= ~(uint32_t)BURST_TROUBLE;
    if (!trouble) {
        if (before) now -= before < BURST_GOOD ? before : BURST_GOOD;
        else if (was >> BURST_RATE && !(++session->good % BURST_TRY)) now -= BURST_BAD;   /* the faster rate, one failure from here */
    }
    session->burst = now;
}
#ifdef PV2_DEBUG
volatile uint32_t pv2_burst_stats[3];   /* pieces, failures, reads by the base path */
#define BURST_STAT(i) (++pv2_burst_stats[i])
#else
#define BURST_STAT(i) ((void)0)
#endif
/* The last request the device answered: sector, clock mode << 20, format << 26, disc << 28. The same again
 * up to 15 sectors further is READ_NEXT_BURST: one parameter instead of eleven bytes (0.3 ms). */
enum { FS_READ_NEXT_BURST = 0x1a, BURST_NONE = 1 << 24 };
static uint32_t burst_asked = BURST_NONE;
/* A tick's steps are sized from the average; a card that is slower this once (another place on it) would keep the CPU past
 * the next VBlank. Then the program misses one, and Hello Kitty's Cube Frenzy, whose VBlank handler waits for the other
 * field, never gets out of it again. So a request ends with the piece after this line (0: no limit). */
static volatile struct { uint16_t from, lines; } burst_end;
static __attribute__((noinline)) int burst_ends(void) {
    const uint32_t lines = burst_end.lines;
    return lines && (uint16_t)(R16(0xbf801110) - burst_end.from) > lines;
}
/* One request from the piece "what": sector, piece << 20, format << 26,
 * disc << 28 (also what the sums start from). Bytes read, 0: pending, MMCE_FS_BUSY,
 * or BURST_REFUSED: the device cannot do it. A request that fails counts as a bad piece:
 * a card that is gone ends in the base path, which reports it. */
static __attribute__((noinline)) int burst_pieces(unsigned slot, uint32_t what, uint8_t *to, uint32_t length) {
    const volatile struct pv2_session *session = &pv2_session;
    if (burst_ends()) return CRASH_MMCE_PENDING;
    KEEP(session);
    uint32_t rate = session->burst >> BURST_RATE;
    KEEP(rate);
    uint32_t way = session->ladder[rate], lead = way & BURST_MISSED, piece = what >> 26 & 1u ? BURST_RAW_PIECE : BURST_PIECE;
    lead = (lead + BURST_MISSED) >> 12 & 4u;   /* a word, if any */
    uint8_t *start = to -= lead, status;
    uint32_t key = (what & ~(15u << 20)) | (way & 0xf000u) << 8, ahead = key - burst_asked, next = ahead < 16u;
    int error = begin_transaction(slot, next ? FS_READ_NEXT_BURST : FS_READ_SECTORS_BURST);
    if (error == MMCE_FS_BUSY) return error;
    /* handle, sector, count (more than any read; it ends with the selection), format, piece size; first piece */
    if (error || (!next && (send_zeroed((uint8_t)(what >> 28)) || send_u32(what & 0xfffffu) ||
            send_u32(8u << 16 | (way & 0xf000u) | BURST_ZEROS << 8 | (what >> 26 & 3u) << 8 | piece >> 8) || send_zeroed((uint8_t)piece))) ||
            send_zeroed((uint8_t)((ahead & -next) << 4 | (what >> 20 & 15u))) || receive_byte(&status)) status = 0xff;
    burst_asked = key;
    const uint32_t channels = DPCR;
    DPCR = 0;
    while (status == STREAM_BLOCK_READY) {
        uint32_t n = length < piece ? length : piece, many = 1;
        uint32_t before = *(uint32_t *)(void *)to;
        error = burst_rx((uint32_t *)(void *)to, n + lead, BURST_SEED ^ what, way);
        if (lead) *(uint32_t *)(void *)to = before;
        if (error) { status = 0xff; break; }
        BURST_STAT(0);
        burst_count(0);
    took:
        what += many << 20;
        uint32_t next = what ^ 8u << 20;
        if (!(next & (3u << 26 | 8u << 20))) what = next + 1u;   /* DATA has eight: the next sector */
        to += n;
        if (!(length -= n)) break;
        if (burst_ends()) break;
        if (receive_byte(&status)) { status = 0xff; break; }
        if (status == STREAM_ZEROS) {   /* the rest of the sector, if raw up to its error correction */
            status = STREAM_BLOCK_READY;
            many = (piece == BURST_PIECE ? 8u : 5u) - (what >> 20 & 15u);
            n = many * piece;
            if (n > length) n = length;
            for (uint32_t *word = (uint32_t *)(void *)(to + lead), *end = word + n / 4u; word != end;) *word++ = 0;
            goto took;
        }
    }
    DPCR = channels;
    close_transaction();
    if (status > STREAM_COMPLETE) {
        if (status != STATUS_BUSY) { BURST_STAT(1); burst_asked = BURST_NONE; }
        burst_count(status == STATUS_BUSY ? BURST_BUSY : BURST_BAD);
    }
    if (to != start) return (int)(to - start);
    return status == STREAM_COMPLETE ? BURST_REFUSED : CRASH_MMCE_PENDING;
}
int pv2_burst_step(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length,
                   int prepare_only) {
    uint32_t stride = mmce_config.stride, user = mmce_config.user_offset;
    uint32_t in = offset % stride, several = length > 2048u;
    /* DATA; what follows it in the sector: FORM2; the header too: RAW_NOSYNC. The device loads a sector
     * again if the format changes, so the readers that take turns (VBlank tick, idle hook) must agree. */
    uint32_t at = in - user, format = user == 24u && !several && at + length > 2048u ? 3u : 0u;
    if (in < user || (user && (at % BURST_PIECE || at == 2048u))) { format = 1u; at = in - 12u; }
    const uint32_t piece = format ? BURST_RAW_PIECE : BURST_PIECE;
    const volatile struct pv2_session *session = &pv2_session;
    KEEP(session);
    uint32_t burst = session->burst, rate = burst >> BURST_RATE;
    KEEP(rate);
    uint32_t slow = !session->ladder[rate];
    if (!slow && !(((uintptr_t)destination & 3u) | (at % piece)) &&
        (!(length % piece) || in + length == stride)) {
        if (prepare_only) return CRASH_MMCE_PENDING;   /* the device loads the next sectors on its own */
        uint32_t what = offset / stride | at / piece << 20 | format << 26 | burst << 28;
        KEEP(what);                     /* before the calls: LO would be saved around them */
        int got = pv2_burst_base(slot, fd, 0, 0, 0, 0);   /* a read it left behind occupies the device */
        if (!got) got = burst_pieces(slot, what, destination, length);
        if (got != BURST_REFUSED) return got;
    }
    BURST_STAT(2);
    if (slow && !prepare_only) { pv2_session.good |= BURST_TRY - 4u; burst_count(0); }
    return pv2_burst_base(slot, fd, offset, destination, several ? 2048u - at : length, prepare_only);
}
/* In place of the base path (PV2_NEED_BASE not placed): bursts or nothing. The readers of a game ask for whole
 * pieces, and a card that serves bursts has been measured down to rates slower than the base path's. */
int pv2_burst_last(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length, int prepare_only) {
    (void)slot; (void)fd; (void)offset; (void)destination;
    return length && !prepare_only ? MMCE_FS_TRANSPORT : CRASH_MMCE_PENDING;
}

static volatile struct { uint32_t bytes; uint16_t at; } delivered;   /* read progress, and the line it was last made */
static int run_read(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length, int mode) {
    if (owned) return CRASH_MMCE_BUSY;
    cooperative = 1;
    pv2_read_step_t step = mmce_read_impl;
    if (!step) return -3;
    int n = read_result(step(slot, fd, offset, destination, length, mode == 2));
    cooperative = 0;
    if (n > 0) { delivered.bytes += (uint32_t)n; delivered.at = R16(0xbf801110); }
    if (mode == 1 && (n == CRASH_MMCE_PENDING || n == CRASH_MMCE_BUSY)) wait_us(100);
    return n;
}
int crash_mmce_read_step(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length,
                         int blocking) {
    return run_read(slot, fd, offset, destination, length, blocking ? 1 : 0);
}
int crash_mmce_prefetch(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length) {
    return run_read(slot, fd, offset, destination, length, 2);
}

/* ---- module redirect: patched PS-X EXE files served from a pack file ----
 * Only without a disc overlay (ps1-mmce-disc.md). The launcher patched every other EXE
 * on the disc and wrote the results into one pack file on the MMCE card. A game
 * read whose disc LBA falls inside a patched file is served from the pack
 * instead. A module that cannot be started that way (refused, or its segments
 * need a starter that is not there) fails its read instead of running unpatched. */
struct pv2_redirect_entry { uint32_t lba, count, pack_offset; };   /* pack_offset 0: refused */
struct pv2_redirect_table { uint32_t count; struct pv2_redirect_entry e[PV2_REDIRECTS]; };
volatile struct pv2_redirect_table pv2_redirect;
static int redirect_path; /* 0 base, 1 pack */

int pv2_redirect_step(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length,
                      int prepare_only) {
    uint32_t stride = mmce_config.stride, user = mmce_config.user_offset, n = pv2_redirect.count;
    /* Sector by the raw position: a raw read (2340/2328-byte modes) starts in
     * the header, before the user data. Only the 2048 user-data bytes of a
     * redirected sector come from the pack; its header, subheader and EDC are
     * the image's (unchanged), so a read is cut at the user-data boundaries
     * (callers take short reads). */
    if (stride && n <= PV2_REDIRECTS && length) {
        uint32_t lba = offset / stride, in = offset % stride, within = in - user;
        for (uint32_t i = 0; i < n; ++i) {
            const volatile struct pv2_redirect_entry *e = &pv2_redirect.e[i];
            uint32_t sector = lba - e->lba;
            if (sector >= e->count) {
                if (sector >= -8u && length > 2048u) length = 2048u - within;   /* several (pv2_burst_step) end before it */
                continue;
            }
            if (!e->pack_offset) return MMCE_FS_ARGUMENT;
            if (in < user || in - user >= 2048u) {   /* header / trailer bytes: from the image */
                uint32_t cut = in < user ? user - in : stride - in;
                if (length > cut) length = cut;
                break;
            }
            if (within + length > 2048u) length = 2048u - within;
            if (redirect_path != 1 && pending_active) { crash_mmce_cancel_read(); }
            redirect_path = 1;
            return pv2_file_step(slot, (uint8_t)pv2_session.pack_fd, e->pack_offset + sector * 2048u + within, destination,
                                 length, prepare_only);
        }
    }
    if (redirect_path != 0 && pending_active) { crash_mmce_cancel_read(); }
    redirect_path = 0;
    pv2_read_step_t base = pv2_base_impl;
    return base ? base(slot, fd, offset, destination, length, prepare_only) : MMCE_FS_ARGUMENT;
}

/* ---- BIOS LoadExec (A0h:51h) replacement for packed modules ----
 * Call sites of the game's LoadExec stub are retargeted here. The file name
 * ("cdrom:\DIR\NAME.EXE;1") is normalised and hashed like the launcher's ISO
 * walk and looked up in the pack. The module's text is read here, with the fast
 * read path, except for the sectors that would land on this resident; the module
 * starter (starter.c), read onto the stack, reads those and the module's
 * segments and starts it. If a read fails here the starter gets everything from
 * there on. Unknown names fall back to the BIOS (which fails without a disc, as
 * before). */
static uint32_t name_hash(const char *s) {
    const char *p = s;
    while (*p && *p != ':') ++p;
    if (*p) s = p + 1;
    while (*s == '\\' || *s == '/') ++s;
    uint32_t h = 2166136261u;
    for (; *s && *s != ';'; ++s) {
        uint8_t c = (uint8_t)*s;
        if (c == '/') c = '\\';
        if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32);
        h = (h ^ c) * 16777619u;
    }
    return h;
}
struct pv2_exec {
    pv2_read_step_t step;          /* how a text and the head of the pack are read: from the disc, or (pack) from the pack */
    uint32_t pack, low, high;      /* what of this resident may lie in a module's text: [low, high) */
};
volatile struct pv2_exec pv2_exec;
/* Whole reads from there, retried; nonzero: given up. */
static __attribute__((noinline)) int read_whole(uint32_t offset, uint8_t *dst, uint32_t length) {
    const uint32_t fd = pv2_exec.pack ? pv2_session.pack_fd : mmce_config.fd;
    for (uint32_t tries = 0; length;) {
        int got = read_result(pv2_exec.step(mmce_config.slot, (uint8_t)fd, offset, dst, length, 0));
        if (got > 0) { offset += (uint32_t)got; dst += got; length -= (uint32_t)got; tries = 0; continue; }
        tries += got == CRASH_MMCE_PENDING || got == CRASH_MMCE_BUSY ? 1u : 20000u;
        if (tries > 200000u) return -1;
        wait_us(20);
    }
    return 0;
}
/* The head of the pack, from PV2_PACK_WINDOW on. A card that serves patched sectors has that as the first sectors of the
 * disc, in the window without a guard (launcher/pack.c). In whole pieces: the way of the disc may be bursts and nothing else. */
static __attribute__((noinline)) int read_pack(uint32_t at, uint8_t *dst, uint32_t length) {
    uint32_t piece[BURST_PIECE / 4u], stride = mmce_config.stride;
    for (uint32_t in = at % BURST_PIECE; length; in = 0) {
        uint32_t from = at - in;
        if (!pv2_exec.pack) from += (0x80000u - PV2_PACK_WINDOW / 2048u + from / 2048u) * stride - from / 2048u * 2048u + mmce_config.user_offset;
        if (read_whole(from, (uint8_t *)piece, sizeof piece)) return -1;
        crash_mmce_cancel_read();                   /* READ_AT has asked for the rest of the sector */
        for (; in < sizeof piece && length; ++in, ++at, --length) *dst++ = ((const uint8_t *)piece)[in];
    }
    return 0;
}
/* The program of that name in the pack: its record, 0: none, or refused. Name by name, for the stack of a small loader
 * may have 700 bytes (Psygnosis' demo discs). */
static __attribute__((noinline)) uint32_t find_program(const char *name, struct pv2_module_start *start) {
    const uint32_t h = name_hash(name);
    uint32_t i = 0, word;
    crash_mmce_cancel_read();
    for (;; ++i) {
        if (i == PV2_MODULES || read_pack(PV2_PACK_NAMES + 4u * i, (uint8_t *)&word, 4)) return 0;
        if (word == h) break;
    }
    if (read_pack(PV2_PACK_NAMES + 4u * (PV2_MODULES + i), (uint8_t *)&word, 4) || !word ||
        read_pack(PV2_PACK_STARTS + i * sizeof *start, (uint8_t *)start, sizeof *start)) return 0;
    return word;
}
static int bios_a0(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    register uint32_t r4 __asm__("$4") = a0, r5 __asm__("$5") = a1, r6 __asm__("$6") = a2, r9 __asm__("$9") = fn;
    register uint32_t r2 __asm__("$2");
    __asm__ volatile("li $10,0xa0\n\tjalr $10\n\tnop" : "=r"(r2), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r9)
                     :: "$1", "$3", "$7", "$8", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "memory");
    return (int)r2;
}
/* Exception vector back to the handler it had before the resident hooked it
 * (stream variant): the module about to be copied may overwrite this
 * resident, and the module's own resident hooks the vector again. */
#ifdef MMCE_PACKET_WORKER
void pv2_irq_detach(void);
#else
static void pv2_irq_detach(void) { }
#endif
int pv2_load_program(const char *name, uint32_t stack_base, uint32_t stack_offset) {   /* from pv2_load_exec, v2_back.S */
    struct pv2_module_start r;
    uint32_t starter[PV2_STARTER_MAX / 4u];
    const uint32_t record = find_program(name, &r);
    /* the BIOS's own has no disc, and its table may lead here */
    if (!record || read_pack(PV2_PACK_STARTER, (uint8_t *)starter, sizeof starter)) return 0;
    pv2_irq_detach();
    /* [lo, hi): what is left to the starter */
    const uint32_t bytes = r.bytes, low = pv2_exec.low, high = pv2_exec.high;
    uint32_t lo = 0, hi = bytes, stride = pv2_exec.pack ? 2048u : mmce_config.stride;
    if (!(bytes & 2047u)) {
        hi = 0;
        if (low > r.to) lo = (low - r.to) & ~2047u;
        if (high > r.to) hi = (high - r.to + 2047u) & ~2047u;
        if (lo > bytes) lo = bytes;
        if (hi > bytes) hi = bytes;
        for (uint32_t at = 0; at < bytes; at += 2048u) {
            if (at - lo < hi - lo) continue;
            if (read_whole(r.text + at / 2048u * stride, (uint8_t *)(uintptr_t)(r.to + at), 2048u)) {
                hi = bytes; if (at < lo) lo = at;
                break;
            }
        }
        crash_mmce_cancel_read();
    }
    bios_a0(0x44, 0, 0, 0);                         /* FlushCache */
    register uint32_t a0 __asm__("$4") = r.text + lo / 2048u * stride, a1 __asm__("$5") = stack_base ? stack_base + stack_offset : 0,
                      a2 __asm__("$6") = r.to + lo, a3 __asm__("$7") = hi - lo, t8 __asm__("$24") = record,
                      t9 __asm__("$25") = (uint32_t)(uintptr_t)starter + PV2_STARTER_BY_NAME;
    __asm__ volatile("jalr $25\n\tnop" : "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a3), "+r"(t8), "+r"(t9)
                     :: "$1", "$2", "$3", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$31", "memory");
    return 0;
}

/* BIOS Load (A0h:42h): a program's text into RAM, its header (from pc0 on) to `header`; the game starts it with Exec,
 * as one that it read itself. A guarded one (this resident in its way) is not read.
 * An odd `header`: LoadTest (41h), the header alone (launcher/patch.c). */
int pv2_load(const char *name, uint32_t *header) {
    const uint32_t test = (uint32_t)(uintptr_t)header & 1u;
    header = (uint32_t *)((uintptr_t)header - test);
    struct pv2_module_start r;
    uint32_t at = 0, stride = mmce_config.stride;
    int ok = 0;
#ifdef MMCE_PACKET_WORKER
    pv2_irq_busy = 1;
#endif
    if (!find_program(name, &r)) goto out;
    if (pv2_exec.pack) stride = 2048u;
    else r.text -= stride << 19;                    /* not through the window without a guard (launcher/pack.c) */
    for (; !test && at < r.bytes; at += 2048u, r.text += stride)
        if (read_whole(r.text, (uint8_t *)(uintptr_t)(r.to + at), r.bytes - at < 2048u ? r.bytes - at : 2048u)) goto out;
    crash_mmce_cancel_read();
    header[0] = r.entry; header[1] = r.gp; header[2] = r.to; header[3] = r.bytes; header[4] = header[5] = 0;
    header[6] = r.bss; header[7] = r.bss_end ? r.bss_end - r.bss : 0; header[8] = r.sp; header[9] = 0;
    ok = 1;
out:
#ifdef MMCE_PACKET_WORKER
    pv2_irq_busy = 0;
#endif
    bios_a0(0x44, 0, 0, 0);                         /* FlushCache */
    return ok;
}

/* v2_back.S: the module starter onto the stack; does not come back without it. */
volatile struct pv2_starter_notes pv2_notes;
void pv2_back_load(uint8_t *starter) {
#ifdef MMCE_PACKET_WORKER
    pv2_irq_busy = 1;                               /* v2_irq.S: no VBlank work, a stream may still run */
#endif
    crash_mmce_cancel_read();
    while (read_pack(PV2_PACK_STARTER, starter, PV2_STARTER_MAX)) { }
#ifdef MMCE_PACKET_WORKER
    pv2_irq_busy = 0;
#endif
    bios_a0(0x44, 0, 0, 0);                         /* FlushCache */
}

/* ---- VSync idle pumping (v2_idle.S thunk) ----
 * The launcher hooks the Psy-Q VSync foreground wait (idle_detect.c) with
 * cd_idle_poll_thunk, which calls cd_idle_poll on every pass of the wait
 * loop while a read is pending and IRQs are on. Transfers then use the time
 * the game spends waiting for VBlank, one step (<= MMCE_READ_POLL_BYTES of
 * request; a disc-mode poll drains up to a sector) per pass, and only if the
 * step can end before the next VBlank (guard below).
 * The game's CdReadSync(1) polls only report status as long as the game
 * keeps passing through its VSync wait (observed this frame or the previous
 * one, or the read was just issued) and idle steps keep happening (at most
 * two frames without one). A game that polls for over a frame without
 * reaching its wait (loading loop), whose wait is not hooked, or that starves
 * because its waits start too late in the frame, gets transfers in its polls
 * as before. (hooks.c's own MMCE_IDLE_POLL mode is not used: its 256-byte cap
 * applies to every polled step, and each step has a fixed cost.) */
extern int poc_cd_read_sync(int mode, uint8_t *result);
extern int poc_cd_read(int count, void *destination, int mode);
#ifdef MMCE_STREAM
/* v2_stream.c: CdlReadN/ReadS streams are served here too (one sector part
 * per step, same guard); the VBlank worker covers games that never wait.
 * Stream steps are 512 bytes: at the highest reload that works on hardware
 * (0x12) that is ~45 scanlines, so steps fit the idle time of a busy frame
 * (a 2 KiB step is ~180 lines). */
#define STREAM_STEP_BYTES 512u
extern int cd_stream_busy(void);
extern unsigned cd_stream_extra_lines(void), cd_stream_told(void);
extern void cd_stream_tick(unsigned budget), cd_stream_stop(void);
extern int cd_stream_vblank(int may_fire);
#define STREAM_BUSY() cd_stream_busy()
#else
#define STREAM_BUSY() 0
#endif
const volatile int *idle_vcount;   /* libetc VSync counter, once seen (v2_stream.c too) */
/* What the hooks of CdRead / CdReadSync and the idle hook keep: together, so
 * that one address serves all of them (the resident is tight). */
static struct {
    int obs, last_step, clock_ok;   /* counter at the last pass, at the last step; T1 counts lines */
    uint32_t ticks, seen;           /* passes seen, and as of the previous CdReadSync(1) */
    int read_end;                   /* a CdRead's end is still to be reported */
    int count, anchor_count;        /* the counter at the last pass, and when T1 stood at `anchor` */
    uint16_t last, anchor, mode;    /* T1 at the last pass; its mode */
    uint8_t card_quiet;             /* so many VBlanks more without a transfer from the idle hook */
} idle_state = {.count = -1, .anchor_count = -1};
#define IDLE_STATE(i) __typeof__(idle_state) *i = &idle_state; KEEP(i)   /* one base register */

/* VBlank guard: a step may only start if it can end before the next VBlank,
 * else the game's next frame starts late (micro-stutter). Psy-Q libetc runs
 * root counter 1 free on the HBlank clock (mode 0x0507), so positions are in
 * scanlines. Anchor: whenever the VSync counter has changed, the VBlank that
 * made it anchor_count happened after our last observation (inside a wait the
 * loop exits right at VBlank, so that observation is close to it; otherwise
 * it is earlier). Position in the current frame = lines since the anchor
 * minus whole frames for the VBlanks counted since, with a frame length no
 * longer than the real one: every error makes the position later, i.e. the
 * guard stops early, never late. Step length: measured (recent maximum); the
 * first estimate comes from the SIO reload (a full sector plus headers at
 * >= 10 bit times per byte, plus selection overhead). */
#define T1_COUNT R16(0xbf801110)
#define T1_MODE R16(0xbf801114)
#define T1_TARGET R16(0xbf801118)
static inline uint32_t irq_mask(void) {
    uint32_t sr;
    __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(sr));
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr & ~1u) : "memory");
    return sr;
}
/* Set only across the instructions that turn interrupts back on after an
 * idle step. A VBlank held off by the masked step is taken right there: the
 * step is over and no payload operation is in progress, as if the game's
 * VSync wait had been interrupted. The tick treats that PC like game code
 * (with the resident in kernel RAM below 0x80010000 it otherwise refused
 * every such VBlank: Castlevania SotN streamed ~8 sectors/s on hardware,
 * each paced ready event waiting for the 3-VBlank fallback). An interrupt
 * taken anywhere else in the payload is still refused. */
static volatile uint8_t idle_restore_point;
#ifdef PV2_DBG_FIRE
volatile uint32_t pv2_dbg_mf;
#endif
static inline void idle_irq_restore(uint32_t sr) {
    idle_restore_point = 1;
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr) : "memory");
    idle_restore_point = 0;
}
/* Timer 1 usable as a scanline clock: HBlank source (1 or 3), no sync or sync
 * mode 3 (free run after the first VBlank), counting through 0xFFFF: free
 * running, or reset at a target of 0xFFFF, which wraps identically (Silent
 * Hill: mode 0x548). */
__attribute__((unused)) static int t1_hblank_clock(uint16_t mode) {
#ifdef PV2_T1_STRICT   /* diagnostic A/B: free-running mode only (old rule) */
    return (mode & 0x100) && !(mode & 0x8) && (!(mode & 1) || (mode & 6) == 6);
#else
    return !(~mode & 0x100u) && !((mode + 1u) & 6u) && (!(mode & 8u) || T1_TARGET == 0xffffu);   /* sync: 0 (none) or 7 */
#endif
}
#define GPUSTAT R32(0xbf801814)
/* No transfer may end less than PAD_QUIET_LINES (~3 ms) before a VBlank:
 * the BIOS / libpad read the controllers from the VBlank interrupt over the
 * same port-1 lines, and a controller that just saw a card transaction may
 * not answer yet (BlueRetro on a real PS1: ~25% of polls unanswered 0.2-2 ms
 * after an MMCE transfer, none after more than 2 ms; sd2psx pad statistics,
 * 2026-11-25). */
#ifndef PAD_QUIET_LINES
#define PAD_QUIET_LINES 48u
#endif
#ifndef PAD_QUIET_US
#define PAD_QUIET_US 2850u   /* the same: 1000 of wait_us are 1063 */
#endif
#ifndef IDLE_MARGIN_LINES
#define IDLE_MARGIN_LINES PAD_QUIET_LINES
#endif
/* Statistics only in builds with PV2_STATS (PV2_DEBUG sets it): the tick and
 * the idle hook are the largest chunks of the resident. magic 'PV2S' first so
 * probes can find the block in RAM (placement varies). */
#ifdef PV2_STATS
struct pv2_idle_stats { uint32_t magic, steps, skipped, unanchored, no_clock, step_max, mode, irq_spin, irq_steps; };
volatile struct pv2_idle_stats pv2_idle_stats = {0x53325650u, 0, 0, 0, 0, 0, 0, 0, 0};
#define PV2_STAT(...) __VA_ARGS__
#else
static struct { uint32_t steps; } pv2_idle_stats;
#define PV2_STAT(...)
#endif
#ifdef MMCE_STREAM
extern unsigned cd_stream_vblanks(void);   /* v2_stream.c: another number after every tick */
#define TICKS() cd_stream_vblanks()
#else
#define TICKS() 0u
#endif
typedef void (*pv2_cd_callback)(int, uint8_t *);
extern void pv2_sdk_deliver(void (*invoke)(pv2_cd_callback, int, uint8_t *));
void pv2_read_end_check(void);
/* Transfer cost model shared by the idle hook and the VBlank tick: scanlines
 * per KiB of read progress (CdRead or stream), a running average of steps
 * that moved >= 256 bytes and were not interrupted. Steps are sized to the
 * time actually free: bytes = room / cost, in whole 256-byte device blocks
 * (a POLL stops at a block boundary, see rx_stop). On MiSTer a payload byte
 * costs ~11 us at reload 0x0C (byte, the device's ACK delay, the core's
 * post-ACK wait): ~200 lines per KiB, a sector more than a frame. Fixed
 * 1 KiB / 2 KiB steps under recent-maximum guards then ran at most one step
 * per frame or none at all (NFS III's stream, Spyro YotD's 256-sector read,
 * which needs 0.68 sectors per frame). */
#define STEP_OVERHEAD_LINES 14u   /* selection and request (12-14 lines with bursts); the average covers the bytes */
#ifdef MMCE_PACKET_WORKER
/* The CdRead machinery (worker pump, completion dispatch, end check) is
 * reached from the VBlank tick and the idle hook only through these
 * pointers, which the launcher fills when those chunks are placed anyway
 * (a hooked CdRead / CdReadSync ... pulled them in). A resident without
 * CdRead (stream-only, Metal Gear Solid) then does without ~1.6 KB. */
struct pv2_read_hooks { int (*pump)(int, unsigned); void (*done)(void); void (*end)(void); };
volatile struct pv2_read_hooks pv2_read_hooks;
#define READ_HOOK(name, ...) do { __typeof__((void)0, pv2_read_hooks.name) hook = pv2_read_hooks.name; if (hook) hook(__VA_ARGS__); } while (0)
#define READ_END_CHECK() READ_HOOK(end)
#else
#define READ_END_CHECK() pv2_read_end_check()
#endif
/* A pad or card transfer is going on or begins at the next VBlank: nobody takes the bus from it (v2_idle.S). */
extern unsigned pv2_bus_taken(void);
#define bus_taken pv2_bus_taken
static uint16_t xfer_lpk = 200u * 8u;   /* in eighths: bursts take ~21 lines */
static __attribute__((noinline)) uint32_t step_bytes(uint32_t used, uint32_t limit, uint32_t most) {
    uint32_t room = limit - used;
    if ((int32_t)room <= (int32_t)STEP_OVERHEAD_LINES) return 0;
    uint32_t bytes = ((room - STEP_OVERHEAD_LINES) * 8192u / xfer_lpk) & ~255u;
    /* No step, no new measurement: an average gone wrong must not last (Soul Reaver: no sector for 16 s). */
    if (!bytes && used < 16u) xfer_lpk -= xfer_lpk / 8u;
    return bytes > most ? most : bytes;
}
/* A step from line start on; what a game callback did after the last byte is not its cost. */
static __attribute__((noinline)) void step_sample(uint32_t start, uint32_t got) {
    if (got < 256u) return;
    const uint32_t lines = (uint16_t)(delivered.at - start);
    uint32_t lpk = (lines > STEP_OVERHEAD_LINES ? lines - STEP_OVERHEAD_LINES : 1u) * 8192u / got;
    if (lpk > 4000u * 8u) lpk = 4000u * 8u;
    if (lpk < 16u * 8u) lpk = 16u * 8u;
    xfer_lpk = (uint16_t)((7u * xfer_lpk + lpk + 7u) / 8u);
}
#ifndef CARD_QUIET_FRAMES
#define CARD_QUIET_FRAMES 8u
#endif
void cd_idle_poll(int target, const volatile int *counter) {
    READ_END_CHECK();
    IDLE_STATE(i);
    pv2_sdk_deliver(0);   /* queued CdControlF / CdRead completion (v2_sdk.c) */
    uint16_t now = T1_COUNT;
    int c = *counter;
    idle_vcount = counter; i->obs = c; ++i->ticks;
    /* Memory card activity (a pad/card transfer selected, or the SIO
     * interrupt armed by the BIOS card driver), sampled on every call: the
     * idle hook then makes no transfer for CARD_QUIET_FRAMES. Steps in the
     * gaps of a card check still broke it (Silent Hill: retried for ~40 s,
     * rewriting the card's write-test frame 63); the VBlank tick, which
     * runs before the BIOS handler, did not. */
#ifndef PV2_NO_CARD_QUIET   /* diagnostic A/B */
    if (bus_taken()) i->card_quiet = CARD_QUIET_FRAMES;
#endif
    if (c != i->count) {
        if (i->card_quiet) --i->card_quiet;
        if (i->count >= 0) { i->anchor = i->last; i->anchor_count = i->count + 1; }
        i->count = c;
        /* once per frame: reading the mode register clears its reached-flags */
        i->mode = T1_MODE; PV2_STAT(pv2_idle_stats.mode = i->mode;)
    }
    i->last = now;
#ifdef PV2_T1_STRICT_IDLE   /* diagnostic A/B: old rule for the idle hook only */
    i->clock_ok = (i->mode & 0x100) && !(i->mode & 0x8) && (!(i->mode & 1) || (i->mode & 6) == 6);
#else
    i->clock_ok = t1_hblank_clock(i->mode);
#endif
    if (c >= target || read_pumping || (!read_remaining && !STREAM_BUSY())) return;
    if (!i->clock_ok) { PV2_STAT(++pv2_idle_stats.no_clock;) return; }
#ifdef MMCE_PACKET_WORKER
    if (pv2_irq_busy) return;   /* the quiet time after a tick (irq_quiet) */
#endif
    uint32_t frames = (uint32_t)(c - i->anchor_count);
    uint32_t lines = (GPUSTAT & (1u << 20)) ? 312u : 262u;   /* <= real PAL/NTSC frame */
    if (i->anchor_count < 0 || frames > 100u) { PV2_STAT(++pv2_idle_stats.unanchored;) i->anchor = (uint16_t)(now - lines); i->anchor_count = c; return; }
    int32_t elapsed = (int32_t)(uint16_t)(now - i->anchor) - (int32_t)(frames * lines);
    if (elapsed < 0) elapsed = 0;   /* cannot happen with lines <= real; be safe */
    /* Nobody counts: this program runs into the timeout of every VSync, because the VBlank handler was that of the program
     * before, and the read has just gone over it (NFL GameDay, European disc). Then there is no tick either, only this. */
    if (elapsed > (int32_t)lines + 64) { i->anchor = now; i->anchor_count = c; elapsed = 0; if (i->card_quiet) --i->card_quiet; }
    if (i->card_quiet) { PV2_STAT(++pv2_idle_stats.skipped;) return; }
    uint32_t used = (uint32_t)elapsed + IDLE_MARGIN_LINES;
    uint32_t bytes = step_bytes(used, lines, 2048u);   /* interrupts wait for the end of the step */
    if (!bytes) { PV2_STAT(++pv2_idle_stats.skipped;) return; }
    /* The step runs with interrupts masked. The BIOS card driver (StartCARD)
     * talks to the memory card from the VBlank / SIO interrupt; one taken in
     * the middle of a step drove the card bus inside an MMCE transaction
     * (Silent Hill's card check failed and retried every second, rewriting
     * the card's write-test frame 63). A VBlank during the step now waits
     * for its end (the step is sized to end before it; the VBlank tick
     * delays the BIOS handler the same way). Like the tick, a step never
     * starts inside a pad or card transfer. */
    uint32_t sr = irq_mask();
    if (bus_taken()) { idle_irq_restore(sr); PV2_STAT(++pv2_idle_stats.skipped;) return; }
    ++pv2_idle_stats.steps; i->last_step = c;
    uint32_t ticks_before = TICKS(), got0 = delivered.bytes;
#ifdef MMCE_PACKET_WORKER
#ifdef MMCE_STREAM
    pv2_in_step = 1;
    if (!read_remaining) cd_stream_tick(bytes); else
#endif
    { if (pv2_read_hooks.pump) pv2_read_hooks.pump(0, bytes); if (pv2_read_hooks.done) pv2_read_hooks.done(); }
#ifdef MMCE_STREAM
    pv2_in_step = 0;
#endif
#else
    /* A frame with room for less than a full poll still gets a 256-byte step:
     * a game that reaches its VSync wait late in every frame and never polls
     * CdReadSync made no progress at all (Killing Zone, Granstream Saga:
     * one CdRead, then nothing). */
    if (bytes < 256u) { --pv2_idle_stats.steps; PV2_STAT(++pv2_idle_stats.skipped;) idle_irq_restore(sr); return; }
    poc_cd_read_sync(bytes >= MMCE_READ_POLL_BYTES ? 1 : 0x100, 0);   /* PoC step */
#endif
    uint16_t end = T1_COUNT;
    PV2_STAT(if ((uint16_t)(end - now) > pv2_idle_stats.step_max) pv2_idle_stats.step_max = (uint16_t)(end - now);)
    /* a VBlank tick inside the step (its transfers included) is not its cost */
    if (TICKS() == ticks_before) step_sample(now, delivered.bytes - got0);
    i->last = end;
    idle_irq_restore(sr);
}
/* libcd's CdRead ends with a Pause whose completion reaches the sync
 * callback (CdlComplete, CdlDiskError after a failed read); games detect
 * the end of a read that way (Spyro: Year of the Dragon). Reported through
 * v2_sdk.c's queue once the read is over. */
extern int cd_data_sync(int mode);
extern void pv2_sdk_queue_complete(int status);
#ifdef PV2_DEBUG
static const uint8_t *dbg_read_dst;
static uint32_t dbg_read_count, dbg_read_lba;
static int debug_line(const char *text);
static char *debug_hex(char *p, const char *tag, uint32_t v);
#endif
void pv2_read_end_check(void) {
    if (!idle_state.read_end || read_remaining || read_pumping) return;
    idle_state.read_end = 0;
#ifdef PV2_DEBUG
    {   /* CRC-32 of the delivered sectors, checked offline against the image */
        uint32_t crc = 0;   /* rotl5-xor over 32-bit little-endian words (fast) */
        for (uint32_t i = 0; i + 3u < dbg_read_count * 2048u; i += 4u) {
            uint32_t w = (uint32_t)dbg_read_dst[i] | ((uint32_t)dbg_read_dst[i + 1] << 8) |
                         ((uint32_t)dbg_read_dst[i + 2] << 16) | ((uint32_t)dbg_read_dst[i + 3] << 24);
            crc = ((crc << 5) | (crc >> 27)) ^ w;
        }
        crc = ~crc;
        char line[64], *q = line;
        q = debug_hex(q, "rd", dbg_read_lba);
        q = debug_hex(q, "n", dbg_read_count);
        q = debug_hex(q, "crc", ~crc);
        q = debug_hex(q, "d", (uint32_t)(uintptr_t)dbg_read_dst);
        q[-1] = 0;
        (void)debug_line(line);
    }
#endif
    pv2_sdk_queue_complete(cd_data_sync(1) < 0 ? 5 : 2);
}
#ifdef MMCE_PACKET_WORKER
/* The way into every read (cd_read, CdReadFile via cd_read) registers the
 * machinery here: the static references place it exactly with the hooks that
 * can start one. */
extern int cd_worker_pump(int blocking, unsigned budget);
extern void cd_dispatch_completion(void);
static void read_hooks_arm(void) {
    pv2_read_hooks.pump = cd_worker_pump;
    pv2_read_hooks.done = cd_dispatch_completion;
    pv2_read_hooks.end = pv2_read_end_check;
}
#else
#define read_hooks_arm() ((void)0)
#endif
int pv2_read_mode(unsigned mode);   /* v2_sdk.c */
/* libcd's CdRead goes several calls deep and leaves its own words on the stack
 * below its caller; the hook hardly does. Soviet Strike's file search tests a
 * name on its stack before anything was written to it: with the directory name
 * of the call before still there, it looks for the directory in itself and the
 * game jumps into an overlay that was never loaded. */
static inline void stack_wipe(void) {
    uint32_t *p;
    __asm__ volatile(".set push\n.set noreorder\n"
                     "addiu %0, $sp, -96\n1: addiu %0, %0, 4\nbne %0, $sp, 1b\nsw $0, -4(%0)\n"
                     ".set pop" : "=&r"(p) : : "memory");
}
int cd_read(int count, void *destination, int mode) {
    read_hooks_arm();
    pv2_read_mode((unsigned)mode);
    int queued = poc_cd_read(count, destination, mode);
    stack_wipe();
    IDLE_STATE(i);
    if (queued && idle_vcount) i->obs = i->last_step = *idle_vcount;
    i->read_end = queued;
#ifdef PV2_DEBUG
    { extern int cd_pos_to_lba(const uint8_t *pos); extern uint8_t *pv2_cd_last_pos(void);
      dbg_read_dst = destination; dbg_read_count = (uint32_t)count; dbg_read_lba = (uint32_t)cd_pos_to_lba(pv2_cd_last_pos()); }
#endif
#ifdef PV2_DEBUG
    { extern volatile uint32_t pv2_cmd_log[4], pv2_cmd_count;
      pv2_cmd_log[pv2_cmd_count++ & 3u] = 0xc0u | ((uint32_t)(count & 0xff) << 8) | ((uint32_t)(queued != 0) << 16) | ((uint32_t)mode << 24); }
#endif
    return queued;
}
static int cd_read_sync_impl(int mode, uint8_t *result);
int cd_read_sync(int mode, uint8_t *result) {
    int r = cd_read_sync_impl(mode, result);
    pv2_read_end_check();
    return r;
}
/* `seen`: the ticks at the previous CdReadSync(1). The idle hook only serves a
 * read if it runs between polls: NHL Powerplay 98 polls CdReadSync(1) ~1,000
 * times per frame without reaching its VSync wait, and the hooked wait's
 * counter (a game variable) stays still while it loads, so the counter
 * test alone left every poll status-only: the read never moved. */
#ifdef MMCE_PACKET_WORKER
static unsigned tick_worked(void);
#else
#define tick_worked() 0u
#endif
static int cd_read_sync_impl(int mode, uint8_t *result) {
    IDLE_STATE(i);
    uint32_t ticks = i->ticks, idle_ran = ticks ^ i->seen;
    i->seen = ticks;
    unsigned served = 0;                          /* status only, no transfer */
    if (mode == 1 && !read_pumping) {
        served = tick_worked();
        if (idle_ran && i->clock_ok) {   /* so it has seen the counter */
            int c = *idle_vcount;
            if (c - i->obs <= 1 && c - i->last_step <= 2) served = 1;
        }
        if (served) read_pumping = 1;
    }
    int n = poc_cd_read_sync(mode, result);
    if (served) read_pumping = 0;
    return n;
}

#ifdef MMCE_PACKET_WORKER
/* ---- VBlank interrupt worker (stream variant) ----
 * A game waiting for its CD callback in a busy loop needs transfers from an
 * interrupt (real libcd delivers sectors from the CD interrupt). libetc's and
 * the BIOS's IRQ dispatch are owned and rearranged by games (NFS III replaces
 * libetc's VBlank handler; the BIOS priority chains are cut short by libetc),
 * so the entry is the CPU exception vector itself: v2_irq.S runs
 * pv2_irq_tick for every VBlank interrupt before the original handler, which
 * then sees the VBlank still pending.
 * Budget per VBlank (scanlines, root counter 1 as the idle guard): if the
 * interrupted PC sat in the same small loop at this and the previous VBlank,
 * the game spins (waits for data) and the tick may use most of the frame;
 * otherwise it transfers nothing (the idle hook and the game's polls do),
 * except one step per VBlank once no idle progress was seen for 30 VBlanks
 * (a game without a hooked VSync wait that never spins either). */
/* own: up to four reclaimed kernel RAM ranges (start, end) from the launcher.
 * After _96_remove nothing of the BIOS runs there: a PC inside is the
 * resident (or a module's code), not the BIOS. */
#define PV2_IRQ_OWN 4
struct pv2_irq { uint32_t stack_top, next, own[2 * PV2_IRQ_OWN], *acknowledge; };
volatile struct pv2_irq pv2_irq;          /* all but next from the launcher */
static inline __attribute__((always_inline)) int own_pc(uint32_t epc) {
    for (unsigned i = 0; i < PV2_IRQ_OWN; ++i)
        if (epc >= pv2_irq.own[2 * i] && epc < pv2_irq.own[2 * i + 1]) return 1;
    return 0;
}
/* A program that waits in the BIOS (WaitEvent, TestEvent) for an event of the CD: $v0 is the event's control block
 * there. The BIOS drives no card then, and the VBlank is all the resident gets (Rascal). */
extern volatile uint32_t pv2_irq_save[];
static inline __attribute__((always_inline)) int cd_event_wait(void) {
    const uint32_t event = pv2_irq_save[1];
    return !(event & 0x5fff0003u) && R32(event | 0x80000000u) == 0xf0000003u;
}
/* Game RAM, or the resident in reclaimed kernel RAM (the game polling a
 * hook: Castlevania SotN's loader waits in CdReady/CdSync; before the
 * resident moved to kernel RAM such PCs were in game RAM). Refused: the
 * BIOS (ROM, or kernel RAM in use), which may be driving the card. Not so in a
 * ROM function that returns to the game: it has called nothing yet, and what the
 * ROM has without calls is memset, bzero and the like. They take long there: X-Men
 * vs. Street Fighter clears memory for 100 ms, and its music had a gap each time. */
static inline __attribute__((always_inline)) int game_code(uint32_t epc) {
    if (epc >> 19 == 0xbfc00000u >> 19) { epc = pv2_irq_save[19]; KEEP(epc); }   /* $ra */
    /* 64 KiB pieces 1 to 31, in every segment: a KUSEG-linked game runs at 0x0001xxxx-0x001fxxxx (same RAM) */
    return (epc << 3 >> 19) - 1u < 31u || idle_restore_point || own_pc(epc) || cd_event_wait();
}
extern void pv2_exc_entry(void);
extern int cd_worker_pump(int blocking, unsigned budget);
extern void cd_dispatch_completion(void);
extern uint32_t mmce_game_gp;
/* What the last ticks saw; one block, one address (the resident is short of room). */
static struct irq_state { uint32_t steps_seen, epc[2], at; uint16_t starved, end, start; uint8_t worked, clock, file, spin; } irq_state;   /* worked: 1, or MORE; and RAN */
#define MORE 2u
#define RAN 4u
#define LONG 8u   /* more, and the quiet time was long: a sector waits to be told (v2_stream.c FLAGGED) */
#define LATE 16u  /* the work of this VBlank comes later in the picture (irq_work), or that is what the tick is there for now */
#define LATE_LINES 70u      /* so much of the time for steps counts as gone then: the rest is enough for a sector and its way to the controller */
#define LATE_QUIET 0x100u   /* nine rounds, 107 lines: the program's own work at the VBlank is over, and a sector fits in front of the next one */
/* The first CdReadSync(1) after a tick that did something moves nothing itself: a program that asks once a frame, after such
 * a tick took most of it, would be in the middle of that when the next VBlank comes, and lose every other tick. */
static unsigned tick_worked(void) {
    const unsigned worked = irq_state.worked & ~RAN;
    irq_state.worked = worked & (MORE | LATE);
    return worked & ~LATE;
}
#define VECTOR ((volatile uint32_t *)(uintptr_t)0x80000080u)
/* lui k0,hi; addiu k0,k0,lo */
#define VECTOR0(to) (0x3c1a0000u | (((to) + 0x8000u) >> 16))
#define VECTOR1(to) (0x275a0000u | ((to) & 0xffffu))
static inline __attribute__((always_inline)) void set_vector(uint32_t to) {
    uint32_t sr;
    __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(sr));
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr & ~1u) : "memory");
    VECTOR[0] = VECTOR0(to);
    VECTOR[1] = VECTOR1(to);
    VECTOR[3] = 0;
    bios_a0(0x44, 0, 0, 0);                         /* FlushCache */
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr) : "memory");
}
/* A program that puts its own handler into the vector after CdInit keeps the four words it found there, ours, and
 * goes on to them: once our entry stands before that handler, both would call each other for ever (Jackie Chan
 * Stuntmaster, MTV Sports). So there are two entries, used in turn: v2_irq.S lets
 * the one of the time before (pv2_irq_old) through to the handler found first, pv2_irq_base. */
#define PV2_ENTRY2 16u
extern volatile uint32_t pv2_irq_old, pv2_irq_base;   /* v2_irq.S */
static uint32_t vector_offset(void) {               /* 0 or PV2_ENTRY2: ours */
    const uint32_t w1 = VECTOR[1];
    return (VECTOR[0] << 16) + ((w1 >> 16) == 0x375au ? (w1 & 0xffffu) : (uint32_t)(int32_t)(int16_t)w1) -
           (uint32_t)(uintptr_t)pv2_exc_entry;
}
static void irq_attach(void) {
    const uint32_t e = (uint32_t)(uintptr_t)pv2_exc_entry, op = VECTOR[1] >> 16;
#ifdef PV2_NO_IRQ
    return;
#endif
    /* only over the standard "lui k0,hi; addiu k0,k0,lo; jr k0; nop", or the
     * same with "ori k0,k0,lo": a game that installs its own vector after
     * CdInit (Knockout Kings 2000/2001, Tomb Raider II/III; built in code,
     * stored with sw 0x80($zero)) is taken over again on its next CdControl,
     * our entry continuing to its handler; otherwise the VBlank tick stops
     * and queued CdControlF completions never reach the game (Knockout Kings
     * waited forever for its Setloc's sync callback). Not over one that
     * goes on to our entry, the words it found here right behind its own code
     * (Sony's light gun library, Project: Horned Owl): it reads the beam's place first. */
    if (!pv2_irq.stack_top || (VECTOR[0] >> 16) != 0x3c1au || (op != 0x275au && op != 0x375au) ||
        VECTOR[2] != 0x03400008u || VECTOR[3]) return;
    const uint32_t old = pv2_irq_old, offset = vector_offset();
    if (offset & ~PV2_ENTRY2) {
        const uint32_t next = e + offset;
        for (const uint32_t *w = (const uint32_t *)(uintptr_t)next, *end = w + 16; w < end; ++w)
            if (!((*w - VECTOR1(e)) & ~PV2_ENTRY2)) return;
        if (!pv2_irq_base) pv2_irq_base = next;
        pv2_irq.next = next;
    } else {
        if (offset != old) return;
        pv2_irq.next = pv2_irq_base;                /* the program took its handler away again */
    }
    pv2_irq_old = old ^ PV2_ENTRY2;
    set_vector(e + old);
}
void pv2_irq_detach(void) {
    if (!(vector_offset() & ~PV2_ENTRY2)) set_vector(pv2_irq.next);
}
void cd_worker_install(void) {
    __asm__ volatile("move %0,$gp" : "=r"(mmce_game_gp));
    irq_attach();
}
void cd_worker_attach(int fresh) { (void)fresh; irq_attach(); }
#define IRQ_FRAME_MARGIN 40u   /* lines left to a loading or waiting game before the next VBlank */
#if IRQ_FRAME_MARGIN < PAD_QUIET_LINES
#undef IRQ_FRAME_MARGIN
#define IRQ_FRAME_MARGIN PAD_QUIET_LINES
#endif
#define IRQ_STEP_OVERHEAD 10u  /* POLL selection (the per-KiB average covers the rest) */
/* While a stream is active the game expects sectors in the background (a
 * drive delivers them by DMA while the game decodes the previous data):
 * this much of every frame goes to transfers even when it does not spin.
 * A movie (cd_stream_extra_lines) needs 2.5 sectors per VBlank and only decodes
 * besides. Devil Dice's on the console, KiB/s: 160 lines 221, 170 227, 182 255 to
 * 263, 190 230 (twice), 194 249, 198 263, 202 259, 214 245 (full speed 305). Not a
 * smooth curve: measure a new value, and its neighbours. */
#ifndef IRQ_BACKGROUND_LINES
#define IRQ_BACKGROUND_LINES 160u
#endif
#ifndef IRQ_BURST_SPARE
#define IRQ_BURST_SPARE 24u
#endif
#define IRQ_SPIN_BYTES 0x40u
/* Game callbacks run inside the tick (as libcd's ran inside its interrupt)
 * and may use Enter/ExitCriticalSection, turning CPU interrupts on again
 * while this exception is handled. A nested exception then goes straight to
 * the original handler (v2_irq.S, pv2_irq_busy), which handles that VBlank
 * as usual. I_MASK is never touched: the game may change it in a callback
 * (restoring an old mask left a timer IRQ enabled that libetc no longer
 * handled: BIOS "unresolved exception" in NFS III). */
/* The bus is shared with controller port 1, and the BIOS / libpad / the
 * game read the controllers right after the VBlank interrupt: after its
 * transfers the tick leaves the bus quiet for PAD_QUIET_LINES before the
 * original handler runs (a BlueRetro on a real PS1 missed ~25% of polls
 * 0.2-2 ms after a transfer). Running the transfers after the original
 * handler instead is not possible: the R3000A's EPC is read-only, so the
 * handler's return cannot be redirected. */
static unsigned irq_work(uint32_t epc, struct irq_state *s, unsigned worked);
extern void worker_invoke_callback(pv2_cd_callback, int, uint8_t *);
/* One VBlank, one tick. The kernel may serve another interrupt first and return
 * (a sound driver on root counter 2, 120 or 240 times a second): the VBlank is
 * still pending then and comes here again before the game ran one instruction.
 * With a second tick the counter is due again, and so on: the game stood still
 * for good (Syphon Filter 3's first movie). The same place and at most 40 lines
 * since the last tick's end tell; a tick ends earlier than that before the next
 * VBlank. A handler of the game may also open the interrupts itself and be interrupted there, before the
 * original one saw the VBlank (Jackie Chan Stuntmaster): not the same place, but right behind a mtc0 to SR. Less than a line: root counter 1 stands still. If the game lets every VBlank
 * reset that counter, the lines say the same each time (Street Fighter Alpha 3 waits in a
 * loop of three instructions): only a tick that did something is followed by a skipped one,
 * and never two in a row are. The place is the last part's of a tick that went on (irq_quiet): the game ran
 * meanwhile. With the first part's the VBlank was lost again and again (Final Fantasy VIII's films: half speed). */
__attribute__((noinline)) void pv2_irq_tick(uint32_t epc) {
    struct irq_state *s = &irq_state;
    KEEP(s);
    const uint16_t start = T1_COUNT;
    unsigned worked = s->worked; KEEP(worked);
    const uint32_t lines = (uint16_t)(start - s->end), at_vblank = R16(0xbf801070u) & 1u;
    if (!at_vblank) {   /* root counter 0 alone: the late work, or nothing */
        if (!(worked & LATE)) goto back;
        worked = LATE | MORE;
    } else {
        if (worked & LATE) {
            if (lines < 41u && R16(0xbf801074u) & 0x10u) { pv2_quiet = LATE_QUIET; return; }   /* the same VBlank again */
            worked = LONG;                                     /* the program has turned that counter's interrupt off: now, then */
        }
        if (lines < 41u && ((R32(epc - 4u) & 0xffe0ffffu) == 0x40806000u ? (worked & (RAN | MORE)) == RAN :
                            lines && worked & 1u && epc == s->at)) { s->worked = 0; return; }
    }
    KEEP(worked);
    s->worked = 0;
    s->at = epc;
    worked = irq_work(epc, s, worked & (MORE | LONG | LATE)); KEEP(worked);
    const uint16_t end = T1_COUNT;
    s->end = (uint16_t)(end + 4u * (pv2_quiet & 15u));      /* the VBlank comes back after the quiet time, 12 lines a round */
    if (!worked) worked = (uint16_t)(end - start) > 4u;
    s->worked = (uint8_t)(worked | RAN);
back:
    if (!at_vblank) pv2_quiet = 1;                             /* to the program: the original handler has nothing to do */
}
/* ---- the next disc (PV2_NEED_CHANGE: only a playlist has this, others pay nothing) ----
 * v2_irq.S calls pv2_change_tick instead of pv2_irq_tick then. Nobody else uses the console's own CD
 * controller, so it can tell about the lid: Getstat eight times a second, the answer is taken four VBlanks later.
 * Bit 4 is set while the lid is open, and once more after that. A lid that was closed for half a second, was open
 * and is closed for half a second again means the next disc. (Never closed: a console that is used without its lid.)
 * The program sees the open lid in the drive's status (cd_playing); what it reads still comes from the old disc. */
enum { FS_CHANGE_DISC = 0x1b, LID_QUIET = 4, LID_PATIENCE = 120 };
static struct { uint8_t ticks, closed, open, waited; } lid;
/* The card mounts the disc that the pack's record names, with its patched sectors (ps1-mmce-disc.md); the views follow it, so
 * the same place in the pack then tells of the new disc. All within one interrupt, some 20 ms: nothing of the program or of
 * this resident may read meanwhile. If the card refuses, the old disc is still there. */
static __attribute__((noinline)) void change_disc(void) {
    uint32_t r[3];                                  /* the start of struct pv2_disc_record */
    _Static_assert(__builtin_offsetof(struct pv2_disc_record, about) == sizeof r, "disc record");
    cd_stream_stop();
    crash_mmce_cancel_read();
    if (read_pack(PV2_PACK_DISC, (uint8_t *)r, sizeof r)) return;
    uint8_t status = 0xff;
    for (uint32_t tries = 0, command = FS_CHANGE_DISC; status && tries < 20000u; ++tries) {
        const int poll = command == FS_POLL;
        status = 0xff;
        if (!begin_transaction(mmce_config.slot, (uint8_t)command) && !send_zeroed(poll ? 0 : (uint8_t)r[0]) &&
            (poll || !send_zeroed((uint8_t)r[1])) && receive_byte(&status)) status = 0xff;
        close_transaction();
        command = FS_POLL;
        if (status != STATUS_BUSY && status) {      /* not understood, or refused: again, the disc is named by its number */
            command = FS_CHANGE_DISC; tries += 5000u;
            pending_active = 1; crash_mmce_cancel_read();
            while (finish_abort() == CRASH_MMCE_BUSY) { }
        }
    }
    burst_asked = BURST_NONE;
    if (!status) (void)read_pack(PV2_PACK_DISC + sizeof r, (uint8_t *)(uintptr_t)&cd_disc_config.count, r[2]);
}
void pv2_change_tick(uint32_t epc) {
    volatile uint8_t *cd = (volatile uint8_t *)(uintptr_t)0xbf801800u;
    KEEP(cd);
    const uint8_t bank = cd[0];                     /* the program may be at the volumes (CdMix) */
    const uint32_t phase = ++lid.ticks & 7u;
    if (phase == 4u) { cd[0] = 0; cd[1] = 1; }      /* CdlNop */
    if (!phase) {
        cd[0] = 1;
        if (cd[3] & 7u) {
#ifdef PV2_DBG_LID   /* test builds: nobody is there to open it. Open from that second of the program on, for three */
            static uint32_t eighths;
            const uint32_t open = ((void)cd[1], ++eighths) - PV2_DBG_LID * 60u / 8u < 180u / 8u;
#else
            const uint32_t open = cd[1] & CD_LID;
#endif
            cd[3] = 7;
            if (open) { if (lid.closed == LID_QUIET) lid.open = 1; lid.closed = 0; }
            else if (lid.closed < LID_QUIET) ++lid.closed;
        }
    }
    cd[0] = bank;
    if (lid.open) {
        cd_playing = CD_LID;
        if (lid.closed == LID_QUIET && game_code(epc) && !read_pumping && !bus_taken() &&
            (!read_remaining || ++lid.waited >= LID_PATIENCE)) {
            change_disc();
            lid.open = lid.waited = cd_playing = 0;
        }
    }
    pv2_irq_tick(epc);
}
#ifdef MMCE_STREAM
unsigned pv2_line_clock(void) { return irq_state.clock; }
#endif
/* The quiet time after a stream's transfers belongs to the game: a movie's decoder needs all it can get, and the MDEC works
 * in slices of about 1.5 ms, the DMA interrupt at the end of one starts the next. So the tick returns to the game with
 * the VBlank masked, and v2_irq.S lets it through when root counter 0 has come round four times.
 * Two rounds are the time between two sectors that the program's own ready callback takes: a drive's come 6.7 ms apart,
 * and the program may look at what came in between. Soul Blade waits in a loop for so many sectors and then sets the
 * next address and count: with two sectors in one tick it was too late and waited for ever. Guardian of Darkness has one
 * buffer and copies every sector out of it, byte by byte: 14 lines, one round was too short. Then the tick goes on (more).
 * Not if the game uses that counter: a wait for a count beyond the target would never end. */
enum { WITHOUT_VBLANK = 0x11, WITH_VBLANK = 0x10 };   /* what irq_quiet changes in the interrupt mask */
static __attribute__((noinline)) int irq_quiet(uint32_t rounds, uint32_t change) {
    uint32_t io = 0xbf801000u; KEEP(io);
#define IO16(r) R16(io + ((uint32_t)&(r) & 0xfffu))
    const uint32_t mask = R16(io + 0x74);
    if (mask & 0x10u || (IO16(T0_TARGET) != QUIET_CYCLES && IO16(T0_MODE) & 0x3ffu)) return 0;
    IO16(T0_TARGET) = QUIET_CYCLES;
    IO16(T0_MODE) = 0x58;                           /* from 0: interrupt at the target, again and again; CPU clock */
    R32(io + 0x70) = ~UINT32_C(0x10);
    pv2_quiet = rounds | 2u;                        /* as many as the position of its highest bit: two, or four */
    R16(io + 0x74) = (uint16_t)(mask ^ change);     /* the VBlank was on: this is one */
    return 1;
}
/* ---- a callback that goes on in another thread (PV2_NEED_THREADS: only a program that writes the kernel's current thread) ----
 * An interrupt returns to the thread that the kernel's process block names by then. So a callback of the CD writes the program's
 * loader there, which works on the sector, and changes back (This Is Football). The kernel keeps the interrupted registers only
 * after the tick, though, and would do so in the loader's place. So v2_irq.S (pv2_thread_call) puts the old thread back
 * after every callback, and here, at the end of the tick, the interrupted registers go into the old thread's block, as the kernel does
 * it, and the new one's are what the tick returns to; the VBlank, still pending, comes again there.
 * While the new thread runs there is no next sector for the time a drive takes for one: the program would drop it. */
struct pv2_threads { void (*tick)(uint32_t); uint32_t *next, *runs; uint32_t rounds, *kept; } pv2_threads = {.tick = pv2_irq_tick};
enum { FIRST = 3, REGISTERS = 35, KEPT = 32, SECTOR_ROUNDS = 4, STACK_AT = FIRST + 28, EPC_AT = FIRST + 31 };   /* a thread's block: state, -, $zero, $at ... $ra, EPC, HI, LO, SR */
#define CURRENT_THREAD (*(uint32_t *volatile *volatile *)(uintptr_t)0x80000108u)
/* The interrupted registers go into the block `from`, and come from the block `to`. */
static __attribute__((noinline)) void thread_registers(uint32_t *from, const uint32_t *to) {
    static const uint8_t place[REGISTERS] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, KEPT, KEPT + 1, KEPT + 2, KEPT + 3, KEPT + 4,
        KEPT + 5, KEPT + 6, KEPT + 7, 15, 16, KEPT + 9, 28, 17, 18, KEPT + 8, 19, 22, 20, 21, 23};   /* in pv2_irq_save (v2_irq.S), or kept[] */
    const uint32_t gte = R32(pv2_irq_save[22]) >> 25 == 0x25u ? 4u : 0;   /* a GTE command: carried out already */
    for (unsigned i = 0; i < REGISTERS; ++i) {
        uint32_t *at = place[i] < KEPT ? (uint32_t *)(uintptr_t)pv2_irq_save + place[i] : pv2_threads.kept + (place[i] - KEPT);
        if (from) from[FIRST + i] = *at;
        if (to) *at = to[FIRST + i];
    }
    if (from) from[EPC_AT] += gte;
}
/* Before and after a callback of the program (v2_irq.S). Who Wants to Be a Millionaire has one thread only and writes
 * a function of its own into its block, to go on in when the interrupt ends, with a copy of what was there: so the block holds the
 * interrupted registers first, and what it holds afterwards is what the tick returns to. A call of the kernel in the
 * callback writes the block as well; then its stack is the one we are on. */
void pv2_thread_before(void) {
    if (pv2_threads.kept) thread_registers(*CURRENT_THREAD, 0);
}
void pv2_thread_after(uint32_t *was) {
    enum { NEAR = 4096 };
    struct pv2_threads *t = &pv2_threads;
    uint32_t *const now = *CURRENT_THREAD;
    *CURRENT_THREAD = was;
    if (now != was) { t->next = now; return; }
    if (!t->kept || was[EPC_AT] - pv2_irq_save[22] <= 4u || was[STACK_AT] - (uint32_t)(uintptr_t)__builtin_frame_address(0) + NEAR < 2u * NEAR) return;
    thread_registers(0, was);
    t->runs = was; t->rounds = SECTOR_ROUNDS;
}
void pv2_thread_work(uint32_t epc, uint32_t *kept) {   /* kept: $s0-$s7, $fp and a word for $k0, which nobody keeps */
    struct pv2_threads *t = &pv2_threads;
    KEEP(t);
    uint32_t *const from = *CURRENT_THREAD;
    idle_state.card_quiet = CARD_QUIET_FRAMES;            /* callbacks from the interrupt only: the idle hook has them off, and nothing returns then */
    if (!t->next) {
        if (from == t->runs && t->rounds) { --t->rounds; (void)irq_quiet(1, WITHOUT_VBLANK); return; }
        t->runs = 0;
        t->kept = kept;
        t->tick(epc);
        t->kept = 0;
    }
    uint32_t *const to = t->next;
    if (!to) return;
    t->next = 0; t->runs = to; t->rounds = SECTOR_ROUNDS;
    t->kept = kept;
    thread_registers(from, to);
    t->kept = 0;
    *CURRENT_THREAD = to;
}
#ifdef PV2_STATS
static volatile uint32_t irq_dbg_last, irq_dbg_est;
#endif
#ifdef PV2_DBG_PAD   /* diagnostic (with PV2_STATS): VBlanks with a pad/card selection still open; ticks ending < 64 lines before the next VBlank; max tick lines */
static volatile uint32_t pv2_dbg_pad_sel, pv2_dbg_pad_late, pv2_dbg_pad_max;
#endif
static unsigned irq_work(uint32_t epc, struct irq_state *s, unsigned worked) {
    const int game_pc = game_code(epc);
    if (!(worked & MORE)) {                             /* else the tick goes on after a sector (irq_quiet) */
#ifdef PV2_DBG_PAD
        if (CTRL & 2) ++pv2_dbg_pad_sel;
#endif
        /* the idle restore point recurs every VBlank but is a VSync wait, not a spin */
        s->spin = !idle_restore_point && epc - s->epc[0] + IRQ_SPIN_BYTES < 2u * IRQ_SPIN_BYTES &&
                  s->epc[0] - s->epc[1] + IRQ_SPIN_BYTES < 2u * IRQ_SPIN_BYTES;
        s->epc[1] = s->epc[0]; s->epc[0] = epc;
        /* paced stream ready event (v2_stream.c), same guards as transfers */
        int may_fire = game_pc && !read_pumping && !bus_taken();
        KEEP(may_fire);
#ifdef PV2_DBG_FIRE   /* refusal reasons, 8-bit counters: PC, read pump, SIO select, SIO IRQ */
        extern volatile uint32_t pv2_dbg_fire[2];
        if (!may_fire) pv2_dbg_mf += (!game_pc ? 1u : 0u) | (read_pumping ? 0x100u : 0u) | ((CTRL & 2) ? 0x10000u : 0u) |
                                     ((R16(0xbf801074) & 0x80) ? 0x1000000u : 0u);
#endif
        s->file = (uint8_t)cd_stream_vblank(may_fire);
        if (may_fire) { READ_END_CHECK(); pv2_sdk_deliver(worker_invoke_callback); }
        /* Background transfers cost the game CPU time (every byte is polled):
         * only when the idle hook made no transfer step for two VBlanks. A game
         * whose VSync wait gives the idle hook time gets its stream there for
         * free (NFS III races ran at ~0.7x on hardware with 160 background
         * lines every frame). Steps, not mere idle-hook calls, count: on
         * hardware at 0x12 the guard can skip every step of a short wait. Not so
         * for a movie: its player may wait in VSync too, and then had only those waits
         * (BursTrick: 44 sectors a second of 150). */
        uint32_t seen = s->steps_seen, count = s->starved + 1u;
        s->steps_seen = pv2_idle_stats.steps;
        if (s->steps_seen != seen) { count = 0; KEEP(count); }
        s->starved = count;
        s->start = T1_COUNT;
        worked &= LONG;                                 /* LONG alone: not late again (pv2_irq_tick) */
    } else if (worked & LATE) s->start = (uint16_t)(T1_COUNT - LATE_LINES);   /* the program may have set the counter meanwhile */
    const int spin = s->spin, file = s->file;
    const unsigned stream = cd_stream_extra_lines();    /* 1: a load through the ready callback, more: a movie */
    /* A pending CdRead the idle hook does not serve: a drive delivers it by
     * DMA while the game's main loop runs, and games time the read out by
     * VBlanks (Spyro: Year of the Dragon allows sectors + 120 VBlanks and
     * re-issues the read). The PC sample cannot tell such a loop from real
     * work, so the read gets the spin budget (scanline-bounded). */
    const int full = spin || (s->starved >= 2u && (read_remaining || file & 1));
#ifdef PV2_BG_ALWAYS   /* diagnostic A/B build: the old policy */
    const int background = !full && cd_stream_busy();
#else
    const int background = !full && cd_stream_busy() && (s->starved >= 2u || file & 2 || stream > 1u);
#endif
    unsigned max_steps = full ? 64u : background ? 16u : 0;
    /* Nothing but music: there is time. A program that waits for the VBlank in a loop of its own puts its picture out right after it and
     * draws the next one; with our 5 ms in front of that, the picture was shown before it was finished (Street Fighter EX2 Plus). So
     * the VBlank goes to the program at once, and the work is done when root counter 0 has come round nine times. The bus is
     * quiet at the next VBlank then, without a wait.
     * And all work on an interlaced screen, but for films: a program that asks which field it is (GetODE) in its own VBlank handler
     * waits for the other one if we were first, for a whole picture. Then the next VBlank is pending, and so on: Hello Kitty's Cube
     * Frenzy and Kensei never came back from it. Four rounds are enough there. */
    const int idle = !max_steps || (!read_remaining && !cd_stream_busy());
    if (!idle && !(stream | worked) && file >= 4 && irq_quiet((uint32_t)file << 1, WITH_VBLANK)) {
        *(volatile uint32_t *)pv2_irq.acknowledge = 0;  /* the kernel leaves that counter's interrupt alone (v2_irq.S) */
        return LATE;
    }
    /* Interrupted inside the BIOS (ROM, or kernel RAM below the game): it may
     * be driving the memory card over the same bus (NFS III: firstfile on
     * "bu00:" never returned when a tick ran there). Leave the bus alone. */
#ifdef PV2_DEBUG
    {
        static uint32_t debug_ticks;
        extern int cd_stream_location(void);
        extern int cd_stream_busy(void);
        if (++debug_ticks >= 60u && !read_pumping && !bus_taken()) {
            char line[64], *q = line;
            debug_ticks = 0;
            q = debug_hex(q, "v", TICKS());
            q = debug_hex(q, "pc", epc);
            extern volatile uint32_t pv2_dbg_delivered, pv2_dbg_queued;
            extern uint32_t pv2_dbg_sync_cb(void);
            q = debug_hex(q, "cb", pv2_dbg_sync_cb());
            q = debug_hex(q, "g", idle_vcount ? (uint32_t)*idle_vcount : 0xffffffffu);
            q = debug_hex(q, "q", (pv2_dbg_queued << 16) | (pv2_dbg_delivered & 0xffffu));
            q[-1] = 0;
            (void)debug_line(line);
            q = line;
            q = debug_hex(q, "sl", (uint32_t)cd_stream_location() | ((uint32_t)cd_stream_busy() << 31));
            extern volatile uint32_t pv2_cmd_log[4], pv2_cmd_count;
            extern int cd_data_sync(int mode);
            uint32_t c = pv2_cmd_count;
            q = debug_hex(q, "n", c);
            q = debug_hex(q, "e", (uint32_t)(cd_data_sync(1) < 0) | (read_remaining << 8));
            q = debug_hex(q, "", pv2_cmd_log[(c - 1u) & 3u]);
            q = debug_hex(q, "m", (uint32_t)idle_mode | ((uint32_t)R16(0xbf801118) << 16));
            q = debug_hex(q, "k", (pv2_idle_stats.no_clock << 16) | (pv2_idle_stats.steps & 0xffffu));
            q[-1] = 0;
            (void)debug_line(line);
            q = line;   /* last four CD commands, oldest first (cmd | param0 << 8 | accepted << 16) */
            for (uint32_t i = 4; i; --i) q = debug_hex(q, "c", pv2_cmd_log[(c - i) & 3u]);
            q[-1] = 0;
            (void)debug_line(line);
#ifdef MMCE_PACKET_WORKER
            {   /* CdRead completion callback: calls, registered pointer */
                extern volatile uint32_t pv2_dbg_readcb_calls;
                extern uint32_t pv2_dbg_readcb(void);
                q = line;
                q = debug_hex(q, "rc", pv2_dbg_readcb_calls);
                q = debug_hex(q, "rp", pv2_dbg_readcb());
                extern int pv2_cd_mode(void);
                q = debug_hex(q, "md", (uint32_t)pv2_cd_mode());
                q[-1] = 0;
                (void)debug_line(line);
            }
#endif
#ifdef PV2_DBG_FIRE
            q = line;
            q = debug_hex(q, "fa", pv2_dbg_fire[0]);
            q = debug_hex(q, "fb", pv2_dbg_fire[1]);
            q = debug_hex(q, "fm", pv2_dbg_mf);
            q[-1] = 0;
            (void)debug_line(line);
#endif
#ifdef PV2_DBG_PAD
            q = line;
            q = debug_hex(q, "ps", pv2_dbg_pad_sel);
            q = debug_hex(q, "pl", pv2_dbg_pad_late);
            q = debug_hex(q, "pm", pv2_dbg_pad_max);
            q[-1] = 0;
            (void)debug_line(line);
#endif
            q = line;   /* read transport state */
            q = debug_hex(q, "x", (uint32_t)owned | ((uint32_t)!!sec_active << 1) | ((uint32_t)!!sec_done << 2) |
                                  ((uint32_t)!!abort_pending << 3) | ((uint32_t)!!pending_active << 4) |
                                  ((uint32_t)(sec_idle & 0xffu) << 8) | ((uint32_t)(abort_polls & 0xffu) << 16));
            q = debug_hex(q, "bd", mmce_baud);
            q = debug_hex(q, "l", sec_lba);
            q = debug_hex(q, "r", irq_dbg_est);
            q = debug_hex(q, "u", irq_dbg_last);
            q = debug_hex(q, "t", pv2_idle_stats.irq_steps);
            q[-1] = 0;
            (void)debug_line(line);
            q = line;   /* failed file reads: see dbg_fail */
            q = debug_hex(q, "f", dbg_fail[0]); q = debug_hex(q, "", dbg_fail[1]); q = debug_hex(q, "", dbg_fail[2]);
            q = debug_hex(q, "n", dbg_fail[6]); q = debug_hex(q, "a", dbg_fail[7]);
            q[-1] = 0;
            (void)debug_line(line);
            q = line;
            q = debug_hex(q, "g", dbg_fail[3]); q = debug_hex(q, "", dbg_fail[4]); q = debug_hex(q, "", dbg_fail[5]);
            q[-1] = 0;
            (void)debug_line(line);
            q = line;   /* disc bursts: pieces, failures, reads by the base path, bytes delivered, pv2_session.burst */
            q = debug_hex(q, "bu", pv2_burst_stats[0]);
            q = debug_hex(q, "bf", pv2_burst_stats[1]);
            q = debug_hex(q, "bb", pv2_burst_stats[2]);
            q = debug_hex(q, "by", delivered.bytes);
            q = debug_hex(q, "bs", pv2_session.burst);
            q[-1] = 0;
            (void)debug_line(line);
#ifdef PV2_DEBUG_MORE
            q = line;   /* transport profile, cumulative */
            extern volatile uint32_t pv2_prof_pb, pv2_prof_pl, pv2_prof_tc, pv2_prof_tl;
            q = debug_hex(q, "pb", pv2_prof_pb);
            q = debug_hex(q, "pl", pv2_prof_pl);
            q = debug_hex(q, "tc", pv2_prof_tc);
            q = debug_hex(q, "tl", pv2_prof_tl);
            q = debug_hex(q, "db", delivered.bytes);
            q[-1] = 0;
            (void)debug_line(line);
#ifdef PV2_PEEK1
            q = line;   /* test builds: game words at PV2_PEEK1..4 (-DPV2_PEEK1=0x... etc.) */
#ifndef PV2_PEEK2
#define PV2_PEEK2 PV2_PEEK1
#endif
#ifndef PV2_PEEK3
#define PV2_PEEK3 PV2_PEEK1
#endif
#ifndef PV2_PEEK4
#define PV2_PEEK4 PV2_PEEK1
#endif
            q = debug_hex(q, "k1", R32(PV2_PEEK1));
            q = debug_hex(q, "k2", R32(PV2_PEEK2));
            q = debug_hex(q, "k3", R32(PV2_PEEK3));
            q = debug_hex(q, "k4", R32(PV2_PEEK4));
            q[-1] = 0;
            (void)debug_line(line);
#endif
#ifdef MMCE_STREAM
            q = line;   /* stream events, cumulative */
            extern volatile uint32_t pv2_dbg_ready_fired, pv2_dbg_get_words, pv2_dbg_unannounced, pv2_dbg_get_refused, pv2_dbg_last_cb, pv2_dbg_last_ev;
            q = debug_hex(q, "rf", pv2_dbg_ready_fired);
            q = debug_hex(q, "gw", pv2_dbg_get_words);
            q = debug_hex(q, "un", pv2_dbg_unannounced | (pv2_dbg_get_refused << 16));
            q = debug_hex(q, "st", (uint32_t)cd_stream_location());
            q[-1] = 0;
            (void)debug_line(line);
            q = line;
            q = debug_hex(q, "cb", pv2_dbg_last_cb);
            q = debug_hex(q, "ev", pv2_dbg_last_ev);
            q[-1] = 0;
            (void)debug_line(line);
#endif
#endif   /* PV2_DEBUG_MORE */
        }
    }
#endif
#if defined(PV2_DBG_SOUND) && defined(MMCE_STREAM)   /* every 64 VBlanks: see pv2_dbg_sound */
    extern volatile uint16_t pv2_dbg_sound[5];
    static uint8_t sound_ticks;
    if (++sound_ticks >= 64u && !read_pumping && !bus_taken()) {
        char line[64], *q = line;
        q = debug_hex(q, "sd ", (uint32_t)pv2_dbg_sound[0] << 16 | pv2_dbg_sound[1]);
        q = debug_hex(q, "", (uint32_t)pv2_dbg_sound[2] << 16 | pv2_dbg_sound[3]);
        q = debug_hex(q, "", (uint32_t)pv2_dbg_sound[4] << 16 | sound_ticks);
        q = debug_hex(q, "pc ", epc);
        q[-1] = 0; (void)debug_line(line); sound_ticks = 0;
#if PV2_DBG_SOUND + 0 > 1
        extern volatile uint16_t pv2_dbg_sound_log[48]; extern volatile uint8_t pv2_dbg_sound_at;
        for (unsigned i = 0; i < pv2_dbg_sound_at && i < 48u;) {
            q = line; q = debug_hex(q, "sl ", (uint32_t)pv2_dbg_sound_log[i] << 16 | pv2_dbg_sound_log[i + 1]);
            for (i += 2; i & 7u; i += 2) q = debug_hex(q, "", (uint32_t)pv2_dbg_sound_log[i] << 16 | pv2_dbg_sound_log[i + 1]);
            q[-1] = 0; (void)debug_line(line);
        }
        pv2_dbg_sound_at = 0;
#endif
    }
#endif
#ifdef PV2_DBG_MOVIE   /* every 64 VBlanks: see pv2_dbg_movie */
    extern volatile uint16_t pv2_dbg_movie[10];
    extern volatile uint32_t pv2_dbg_lap[4];
    if (pv2_dbg_lap[0] && !read_pumping && !bus_taken()) {
        char line[64], *q = line;
        for (int i = 0; i < 4; ++i) q = debug_hex(q, i ? "" : "ml ", pv2_dbg_lap[i]);
        q[-1] = 0; pv2_dbg_lap[0] = 0;
        (void)debug_line(line);
    }
    if (++pv2_dbg_movie[7] >= 64u && !read_pumping && !bus_taken()) {
        char line[64], *q = line;
        for (int i = 0; i < 6; i += 2) q = debug_hex(q, i ? "" : "mv ", (uint32_t)pv2_dbg_movie[i] << 16 | pv2_dbg_movie[i + 1]);
        q = debug_hex(q, "", (uint32_t)pv2_dbg_movie[8] << 16 | pv2_dbg_movie[9]); pv2_dbg_movie[8] = pv2_dbg_movie[9] = 0;
        q[-1] = 0;
        pv2_dbg_movie[0] = pv2_dbg_movie[1] = pv2_dbg_movie[2] = pv2_dbg_movie[3] = pv2_dbg_movie[7] = 0;
        (void)debug_line(line);
    }
#endif
    PV2_STAT(if (spin && game_pc) ++pv2_idle_stats.irq_spin;)
    if (idle || !game_pc || read_pumping || bus_taken()) return 0;
    uint16_t mode = idle_state.mode;
    if (!mode) mode = T1_MODE;
    /* Within a tick it may also begin again at a target of the program's (RayStorm): too much time seems to have passed then. */
    unsigned clock = mode & 0x100u && !((mode + 1u) & 6u);
    if (mode & 8u) { const uint32_t target = T1_TARGET; KEEP(clock); s->clock = (uint8_t)(clock & (target == 0xffffu)); clock &= target >= 1024u; }
    else s->clock = (uint8_t)clock;
    const unsigned fill = clock;
    if (!clock && full) max_steps = 4;
    /* Clocked: steps sized to the room left (step_bytes). A pending CdRead
     * while the game spins or loads, or a stream while it spins, gets the
     * frame up to a margin before the next VBlank; a starved stream in a
     * running game gets the background budget. All budgets end at least
     * PAD_QUIET_LINES before the next VBlank. */
    uint32_t frame = (GPUSTAT & (1u << 20)) ? 312u : 262u;
    uint32_t limit = full ? frame - IRQ_FRAME_MARGIN : IRQ_BACKGROUND_LINES + stream;
    _Static_assert(IRQ_BACKGROUND_LINES + 39u <= 262u - PAD_QUIET_LINES &&
                   IRQ_FRAME_MARGIN >= PAD_QUIET_LINES, "all end before the quiet time");
    const uint16_t start = s->start;
    uint32_t empty = 0, releases0 = bus_releases, most = 2048u, rounds = 0;
    /* Bursts: one step for all the time there is (six sectors, five on NTSC).
     * They fill the time to the limit (a slower step rarely fits twice), and
     * the game's VBlank work then starts so late that every other VBlank is
     * lost: leave it IRQ_BURST_SPARE lines more. A load through the ready callback gets
     * two sectors' worth and the time between them: the game may be running meanwhile. */
    if (fill && pv2_burst_base) {
        most = 6u * 2048u; limit -= IRQ_BURST_SPARE;
        if (background && stream == 1u) { limit -= 26u; KEEP(limit); }
        burst_end.from = start;
    }
    unsigned later = (unsigned)background | worked;   /* not the first step of a tick any more */
    const unsigned enough = LONG & ~worked;        /* rounds after the last transfer: 8, or none */
    if (!enough) later = worked = 0;   /* the sector is told now, and the bus was quiet long enough: as much again after that, and the next VBlank is lost (NBA Live 96) */
go_on:
    pv2_in_step = 1;
    if (fill) burst_end.lines = (uint16_t)limit;
    for (; max_steps; --max_steps) {
        rounds = cd_stream_told() & ~(unsigned)file;   /* libds (1) takes a file's sectors itself */
        uint16_t now = T1_COUNT;
        uint32_t used = (uint32_t)(uint16_t)(now - start), bytes = MMCE_READ_POLL_BYTES;
        if (fill) {
            bytes = step_bytes(used, limit, most);
            /* the first step of a spinning or loading game always runs (the
             * tick starts at the VBlank) */
            if (!bytes) {
                if (later) {
                    if (rounds) rounds = enough;
                    break;
                }
                bytes = 256u;
            }
        }
        if (rounds) break;
        uint32_t got0 = delivered.bytes;
        if (read_remaining) READ_HOOK(pump, 0, bytes);
        else if (cd_stream_busy()) cd_stream_tick(fill ? bytes : 2340u);
        else break;
        READ_HOOK(done);
#ifdef PV2_STATS
        ++pv2_idle_stats.irq_steps;
        irq_dbg_last = ((uint32_t)max_steps << 16) | (uint16_t)(T1_COUNT - start);
        irq_dbg_est = ((uint32_t)xfer_lpk << 16) | (limit & 0xfffu) | ((uint32_t)(bytes >> 8) << 12) | ((uint32_t)clock << 31) |
                      ((uint32_t)(full && !spin) << 30) | ((uint32_t)spin << 29);
#endif
        if (fill) {
            uint32_t got = delivered.bytes - got0;
            step_sample(now, got);
            /* nothing ready (device still reading): a few cheap polls, then
             * leave the rest of the frame to the game. A movie waits longer:
             * each jump to its sound and back is two or three of them, and
             * its picture came at half the speed (Need for Speed III) */
            if (!got) { ++empty; KEEP(empty); if (empty > 2u + (stream >> 3)) break; }
        }
        later = 1;
    }
    burst_end.lines = 0;
    pv2_in_step = 0;
    /* pad quiet time (above), only after this tick selected the card: a step
     * that only delivered a held callback or found nothing to do leaves the
     * bus alone */
    if (!(worked & LATE) && worked | rounds | (bus_releases ^ releases0)) {
        if (!rounds && stream) { rounds = 8; KEEP(rounds); }
        if (rounds) {
            if (irq_quiet(rounds, WITHOUT_VBLANK)) return rounds & 1u ? rounds + 1u : 0;   /* MORE, or MORE | LONG */
            if (rounds & 1u) goto go_on;            /* the program has that counter: as fast as it comes */
        }
        wait_us(PAD_QUIET_US);
    }
#ifdef PV2_DBG_MOVIE
    { extern volatile uint16_t pv2_dbg_movie[10]; pv2_dbg_movie[3] = (uint16_t)(pv2_dbg_movie[3] + (uint16_t)(T1_COUNT - start)); }
#endif
#ifdef PV2_DBG_PAD
    {
        uint32_t used = (uint16_t)(T1_COUNT - start);
        if (clock && used + 64u > frame) ++pv2_dbg_pad_late;
        if (clock && used > pv2_dbg_pad_max) pv2_dbg_pad_max = used;
    }
#endif
    return 0;
}
#endif
