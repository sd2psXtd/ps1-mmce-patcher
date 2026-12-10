/* SPDX-License-Identifier: MIT
 *
 * MMCE Game Patcher resident MMCE read transport: pipeline-with-ACK only.
 *
 * A specialised copy of exactly the path the resident hooks use, derived from
 *   PoC transport/mmce_transport.c   (SIO ownership, pipelined block)
 *   PoC transport/read_at.c          (cursor / pending request)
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
#ifdef PV2_TEST_RETURN_EXEC
#include "../exec_descriptor.h"

#endif

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdRead, cd_read)
PV2_STUB(CdReadSync, cd_read_sync)

/* State of one cooperative exact read (read_at_step): each step returns 1 at
 * a storage BUSY boundary, 0 only for an exact completed read, or an error.
 * No SIO selection survives a return. phase 2 = the cursor is already at
 * offset. */
typedef struct {
    uint8_t *data;
    uint32_t offset, requested, total;
    uint16_t sequence, idle_polls;
    uint8_t handle, phase, prepare_only;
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
       STREAM_BLOCK_READY = 0x01, STREAM_COMPLETE = 0x02, STATUS_BUSY = 0xf0 };

/* Set by the launcher after exact-byte calibration. mmce_ack must remain
 * SIO_BLOCK_ACK_LAST: it is checked, not used to select a mode. */
/* Per-boot values written by the launcher (and copied into loaded modules by
 * the redirect fixups): calibrated baud, payload ACK policy, pack handle. */
struct pv2_session { uint32_t baud, ack, pack_fd, reserved; };
volatile struct pv2_session pv2_session = {0x88, SIO_BLOCK_ACK_LAST, 0xff, 0};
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

/* ---- SIO ownership (mmce_transport.c) ----
 * Stream variant: the PoC VBlank worker (packet_worker.c) also transfers
 * from the interrupt; it marks that with mmce_irq_active. A transaction never
 * waits for the bus (cooperative: BUSY at once), in the interrupt or not. */
#ifdef MMCE_PACKET_WORKER
volatile unsigned mmce_irq_active;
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
/* Selection timing. PV2_FAST_SEL (test option): shorter idle/setup gaps; the
 * deselect gap still covers the sd2psx's deselect reset (GPIO IRQ, a few us). */
#ifdef PV2_FAST_SEL
#define SEL_IDLE_US 10
#define SEL_SETUP_US 5
#define DESEL_US 20
#else
#define SEL_IDLE_US 100
#define SEL_SETUP_US 30
#define DESEL_US 100
#endif
static int select_slot(unsigned slot) {
    if (slot > 1 || owned) return -1;
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        uint32_t status = lock_cpu();
        uint16_t control = CTRL;
        if ((control & 2) || (ISTAT & 0x80)) {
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
#ifdef PV2_DEBUG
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
/* Payload bytes: RX-paced two-byte pipeline, ACK settled at block end. */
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
    if (length) {
        unsigned quiet = 0;
        wait_us(8);
        for (unsigned spins = 0; spins < 100000; ++spins) {
            if (STAT & 0x80) quiet = 0;
            else if (++quiet == 32) return 0;
        }
        return -3;
    }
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
#define receive_payload receive_pipelined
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
/* Header at the session's fast rate: the device queues each header response
 * before it ACKs (any rate works for it), and the payload only runs after the
 * launcher calibrated this rate against the same MMCE device. If a fast
 * header does not get the MMCE reply (0x5A), that transaction is redone at
 * 0x88 and the rest of the session keeps the slow header (fail closed).
 * PV2_SLOW_HEADER restores the 0x88 header. */
#ifdef PV2_SLOW_HEADER
static uint8_t slow_header = 1;
#else
static uint8_t slow_header;
#endif
static int begin_transaction(unsigned slot, uint8_t command) {
    uint8_t response;
    uint16_t baud = (uint16_t)mmce_baud;
    int fast;
retry:
    fast = !slow_header && baud != 0x88;
    active = 0;
#ifdef PV2_DEBUG_MORE
    prof_t0 = PROF_T1;
#endif
    int selected = select_slot(slot);
    if (selected) return selected == MMCE_FS_BUSY ? selected : MMCE_FS_TRANSPORT;
    active = 1;
    if (fast) BAUD = baud;   /* nothing clocked yet in this selection */
    if (xfer(0x81, &response, 1) || xfer(0x28, &response, 1) || xfer(command, &response, 1)) {
        if (fast) { slow_header = 1; close_transaction(); goto retry; }
        goto transport;
    }
    if (response != 0x5a) {
        if (fast) { slow_header = 1; close_transaction(); goto retry; }
        goto reply;
    }
    if (!fast && baud != 0x88) { if (!owned || wait_status(4, 4)) goto transport; BAUD = baud; }
    /* Reserved header byte, the first one at the fast rate: 0xA5 asks the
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
static int receive_read_transfer(uint8_t status, mmce_fs_read_state_t *s, int *done, uint8_t *result) {
    while (status == STREAM_BLOCK_READY) {
        uint8_t header[4], available;
        uint32_t remaining = s->requested - s->total;
        uint16_t expected = remaining > MMCE_FS_BLOCK_SIZE ? MMCE_FS_BLOCK_SIZE : (uint16_t)remaining;
        int error = receive_fixed(header, 4);
        if (error) return error;
        uint16_t length = be16(header + 2);
        if (be16(header) != s->sequence || !length || length > expected) return MMCE_FS_REPLY;
        if (receive_payload(s->data + s->total, length)) return MMCE_FS_TRANSPORT;
        error = receive_byte(&available);
        if (error) return error;
        if (available > 1U || (length < expected && available)) return MMCE_FS_REPLY;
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
        if (status != STREAM_BLOCK_READY && status != STREAM_COMPLETE) return MMCE_FS_REPLY;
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
    if (be32(body + 1) != s->total) return MMCE_FS_REPLY;
    *done = 1;
    return MMCE_FS_OK;
}

/* READ_AT (sd2psx 0x14): one positionless transaction instead of SEEK +
 * POLL + READ; the device serves it from its read-ahead ring, so a hit
 * streams in the same transaction. Required: firmware without it answers the
 * header with 0xFF and the read fails (no fallback). PV2_NO_READ_AT (A/B
 * tests only) uses SEEK + READ. */
#ifdef PV2_NO_READ_AT
#define read_at_mode 0
#else
#define read_at_mode 1
#endif
/* Cooperative exact read-at (mmce_fs_read_at_step, FIXED_BLOCK_BUS). */
static int read_at_step(unsigned slot, mmce_fs_read_state_t *s) {
    if (!s->data || !s->requested || s->requested > 2048 || s->phase > 4) return MMCE_FS_ARGUMENT;
    while (s->phase < 4) {
        if (s->phase == 3 && s->prepare_only) return 1;
        uint8_t first = 0, result = MMCE_FS_RESULT_INTERNAL;
        unsigned phase = s->phase;
        int error;
        int at = phase == 2 && read_at_mode;
        if (phase == 0 && read_at_mode) { s->phase = 2; continue; }   /* READ_AT needs no seek */
        if (phase == 0 || phase == 2) {
            error = begin_transaction(slot, at ? FS_READ_AT : phase == 0 ? FS_SEEK_FILE : FS_READ_FILE);
            if (error) return error;
            error = send_zeroed(s->handle);
            if (at) error = error ? error : send_u32(s->offset);
            if (phase == 0) {
                if (!error) error = send_u32(0);
                if (!error) error = send_u32(s->offset);
                if (!error) error = send_zeroed(0);              /* whence: SEEK_SET */
            } else {
                uint16_t blocks = (uint16_t)((s->requested + MMCE_FS_BLOCK_SIZE - 1U) / MMCE_FS_BLOCK_SIZE);
                if (!error) error = send_u16(blocks);
                if (!error) error = send_u16((uint16_t)(s->requested - (uint32_t)(blocks - 1U) * MMCE_FS_BLOCK_SIZE));
            }
            if (!error) error = receive_byte(&first);
        } else {
            error = begin_transaction(slot, FS_POLL);
            if (error) return error;
            error = send_zeroed(0);
            if (!error) error = receive_byte(&first);
        }
        if (error) { close_transaction(); return error; }
        if (first == STATUS_BUSY) {
            error = finish_transaction();
            if (error) return error;
            if (phase == 0 || phase == 2) { ++s->phase; continue; }
            if (++s->idle_polls >= MMCE_FS_POLL_LIMIT) return MMCE_FS_REPLY;
            return 1;
        }
        s->idle_polls = 0;
        if (phase < 2) {
            uint8_t position[8];
            error = receive_fixed(position, 8);
            if (error) close_transaction(); else error = finish_transaction();
            if (error) return error;
            if (first || be32(position) || be32(position + 4) != s->offset) return MMCE_FS_REPLY;
            s->phase = 2;
        } else if (phase == 2 && !at) {
            close_transaction();
            return MMCE_FS_REPLY;                               /* read must be accepted as BUSY */
        } else {
            if (at) {
                s->phase = 3;                                   /* READ_AT hit: the stream starts here */
                /* A prefetch must not deliver: deselect before the first
                 * block; the device commits a block only after sending it
                 * whole, so the next POLL starts with this block. */
                if (s->prepare_only) { close_transaction(); return 1; }
            }
            int done = 0;
            error = receive_read_transfer(first, s, &done, &result);
            close_transaction();
            if (error) return error;
            if (!done) { if (rx_stop && s->total >= rx_stop) return 1; continue; }
            if (result != MMCE_FS_RESULT_OK || s->total != s->requested) return MMCE_FS_REPLY;
            s->phase = 4;
        }
    }
    return MMCE_FS_OK;
}

/* ---- request cursor / pending state (read_at.c) ---- */
static uint32_t cursor_offset;
static unsigned cursor_slot;
static uint8_t cursor_fd;
static int cursor_valid;
static mmce_fs_read_state_t pending;
static unsigned pending_slot;
static int pending_active, abort_pending;
static unsigned abort_polls;

static int sec_active, sec_done;
void crash_mmce_cancel_read(void) {
    if (pending_active) { abort_pending = 1; abort_polls = 0; }
    pending_active = 0; cursor_valid = 0;
    sec_active = 0; sec_done = 0;
}
/* Partial delivery: a read of the image's user data asks the device for the
 * rest of that sector's 2048 user bytes at once (one SEEK + READ per sector
 * instead of one per call) and hands bytes to the caller as their blocks
 * arrive, at most `length` per call; each POLL drains only the blocks the
 * call asked for (rx_stop), so a step's cost follows its byte budget. Every
 * caller's destination maps linearly to image offsets and holds the whole
 * sector (CdRead: the game's sector buffer; stream: the 2352-byte buffer), so
 * bytes past `length` land where the next call asks for them. Other handles
 * (pack, LoadExec) keep exact requests. */
static uint32_t pending_delivered;
int pv2_file_step(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length,
                  int prepare_only) {
    if (slot > 1 || !destination || !length || length > 2048 || length > UINT32_MAX - offset)
        return MMCE_FS_ARGUMENT;
    if (abort_pending) {
        int e = abort_step(pending_slot);
        if (e == 1) return ++abort_polls < MMCE_FS_POLL_LIMIT ? CRASH_MMCE_PENDING : MMCE_FS_REPLY;
        if (e) return e;
        abort_pending = 0;
    }
    if (!pending_active) {
        uint32_t request = length, stride = mmce_config.stride, user = mmce_config.user_offset;
        if (fd == (uint8_t)mmce_config.fd && (stride == 2048u || stride == 2352u) && offset >= user) {
            uint32_t within = (offset - user) % stride;
            if (within + length <= 2048u) request = 2048u - within;
        }
        pending = (mmce_fs_read_state_t){.data = destination, .offset = offset, .requested = request,
            .handle = fd,
            .phase = cursor_valid && cursor_slot == slot && cursor_fd == fd && cursor_offset == offset ? 2 : 0};
        pending_slot = slot; pending_active = 1; cursor_valid = 0; pending_delivered = 0;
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
        if (e < 0) { crash_mmce_cancel_read(); return e; }
    }
    if (prepare_only) return CRASH_MMCE_PENDING;   /* a prefetch never delivers (its result is not consumed) */
    uint32_t ready = pending.total - pending_delivered;
    if (!ready) return CRASH_MMCE_PENDING;
    if (ready > want) ready = want;
    pending_delivered += ready;
    if (pending_delivered == pending.requested) {
        if (pending.phase != 4) { crash_mmce_cancel_read(); return MMCE_FS_REPLY; }   /* all bytes, no footer */
        pending_active = 0; cursor_slot = slot; cursor_fd = fd;
        cursor_offset = pending.offset + pending.requested; cursor_valid = 1;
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

    if (slot > 1 || !destination || !length || within + length > 2048u) return MMCE_FS_ARGUMENT;
    if (abort_pending) {
        int e = abort_step(pending_slot);
        if (e == 1) return ++abort_polls < MMCE_FS_POLL_LIMIT ? CRASH_MMCE_PENDING : MMCE_FS_REPLY;
        if (e) return e;
        abort_pending = 0;
    }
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

static volatile uint32_t pv2_bytes_delivered;
static int run_read(unsigned slot, uint8_t fd, uint32_t offset, void *destination, uint32_t length, int mode) {
    uint32_t baud = mmce_baud;
    if (slot > 1 || baud < 0x08 || baud > 0x88 || (baud & 1) || mmce_ack != SIO_BLOCK_ACK_LAST) return -3;
    if (owned) return CRASH_MMCE_BUSY;
    cooperative = 1;
    pv2_read_step_t step = mmce_read_impl;
    if (!step) return -3;
    int n = step(slot, fd, offset, destination, length, mode == 2);
    cooperative = 0;
    if (n > 0) pv2_bytes_delivered += (uint32_t)n;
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
 * The launcher patched every other EXE on the disc and wrote the results into
 * one pack file on the MMCE card. A game read whose disc LBA falls inside a
 * patched file is served from the pack instead; per-boot values are then
 * copied into the module's own payload copy (fixups). A module the launcher
 * refused fails its read instead of running unpatched. */
#define PV2_REDIRECTS 16u
#define PV2_REDIRECT_REFUSED 1u
#define PV2_REDIRECT_EXEC_ONLY 2u  /* resident outside the image: LoadExec only */
/* With EXEC_ONLY: the module's entry jumps to a stub (7 words in its dead libcd
 * code: lui t9; lw t9,cell; ori t8,zero,index; 1: beqz t9,1b; nop; jr t9; nop)
 * that calls the kernel installer (payload/kinstall.c, fixed in reserved
 * kernel RAM): it installs the module's segments and restores its two entry
 * words (kept in the last segment slot of the blob). The launcher's loader
 * bits (8: boot, 16 + k: module k) say which residents may serve it by
 * CdRead; each such resident's own table copy has the entry's flags 0. */
#define PV2_REDIRECT_STUB 4u
/* A stub module this resident may serve has flags 0 in its own table copy
 * (the launcher writes one per image): served like any module; any other
 * flagged entry is refused. */
/* hi_size: bytes of the module's resident outside its text (reclaimed kernel
 * RAM, high window), stored in the pack right after the text (file offset
 * 2048 + t_size) as: segment count, (address, bytes) x MODULE_SEGS, segment bytes.
 * The opt-in returning Exec pack uses hi_addr for the text fingerprint and
 * the last two segment-header words for the original entry word and IRQ entry. */
struct pv2_redirect_entry { uint32_t lba, count, pack_offset, config_off, session_off, flags, name_hash, hi_addr, hi_size; };
struct pv2_redirect_table { uint32_t count; struct pv2_redirect_entry e[PV2_REDIRECTS]; };
volatile struct pv2_redirect_table pv2_redirect;
static int redirect_path; /* 0 base, 1 pack */

static void fixup(uint32_t at, uint32_t size, const volatile void *src, uint32_t file_off, uint8_t *dst,
                  uint32_t length) {
    if (!at) return;
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t o = at + i;
        if (o >= file_off && o < file_off + length) dst[o - file_off] = ((const volatile uint8_t *)src)[i];
    }
}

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
            if (lba < e->lba || lba - e->lba >= e->count) continue;
#ifdef PV2_TEST_RETURN_EXEC
            if (e->flags && e->flags != PV2_REDIRECT_RETURNING) return MMCE_FS_REPLY;
#else
            if (e->flags) return MMCE_FS_REPLY;
#endif
            if (in < user || in - user >= 2048u) {   /* header / trailer bytes: from the image */
                uint32_t cut = in < user ? user - in : stride - in;
                if (length > cut) length = cut;
                break;
            }
            if (within + length > 2048u) length = 2048u - within;
            if (redirect_path != 1 && pending_active) { crash_mmce_cancel_read(); }
            redirect_path = 1;
            uint32_t file_off = (lba - e->lba) * 2048u + within;
            int got = pv2_file_step(slot, (uint8_t)pv2_session.pack_fd, e->pack_offset + file_off, destination,
                                    length, prepare_only);
            if (got == (int)length) {
                fixup(e->config_off, sizeof(mmce_config), &mmce_config, file_off, destination, length);
                fixup(e->session_off, sizeof(pv2_session), &pv2_session, file_off, destination, length);
            }
            return got;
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
 * walk; a packed module is read from the pack (header, then text to t_addr),
 * its per-boot values are copied in and BIOS Exec runs it. The launcher keeps
 * this resident outside every packed module's text. Unknown names fall back
 * to the BIOS (which fails without a disc, as before). */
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
static int fd_read(uint8_t fd, uint32_t offset, uint8_t *dst, uint32_t length) {
    while (length) {
        uint32_t n = length > 2048u ? 2048u : length;
        for (unsigned tries = 0;; ++tries) {
            int got = pv2_file_step(mmce_config.slot, fd, offset, dst, n, 0);
            if (got == (int)n) break;
            if ((got != CRASH_MMCE_PENDING && got != CRASH_MMCE_BUSY) || tries > 2000000u) return -1;
            wait_us(20);
        }
        offset += n; dst += n; length -= n;
    }
    return 0;
}
static int pack_read(uint32_t offset, uint8_t *dst, uint32_t length) {
    return fd_read((uint8_t)pv2_session.pack_fd, offset, dst, length);
}
static int bios_a0(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    register uint32_t r4 __asm__("$4") = a0, r5 __asm__("$5") = a1, r6 __asm__("$6") = a2, r9 __asm__("$9") = fn;
    register uint32_t r2 __asm__("$2");
    __asm__ volatile("li $10,0xa0\n\tjalr $10\n\tnop" : "=r"(r2), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r9)
                     :: "$1", "$3", "$7", "$8", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "memory");
    return (int)r2;
}
/* BIOS _96_init (A0h:71h) replacement: the BIOS CD driver would seek a disc
 * that is not there and stop in SystemError; with LoadExec served from the
 * pack nothing needs it. */
int pv2_bios_cd_init(void) { return 1; }
/* Exception vector back to the handler it had before the resident hooked it
 * (stream variant): the module about to be copied may overwrite this
 * resident, and the module's own resident hooks the vector again. */
#ifdef MMCE_PACKET_WORKER
void pv2_irq_detach(void);
#else
static void pv2_irq_detach(void) { }
#endif
#define MODULE_SEGS 8u   /* = launcher/main.c MODULE_SEGS (pack segment blob) */
/* Segments of a module (blob after its text) to their addresses, per-boot
 * values copied in; a stub entry gets its two entry words back. */
static int install_segs(const volatile struct pv2_redirect_entry *e, uint32_t t_size, const uint32_t *seg, uint32_t pc0) {
    for (uint32_t k = 0, off = 2048u + t_size + (1u + 2u * MODULE_SEGS) * 4u; k < seg[0]; ++k) {
        uint8_t *to = (uint8_t *)(uintptr_t)seg[1u + 2u * k];
        uint32_t len = seg[2u + 2u * k];
        if (pack_read(e->pack_offset + off, to, len)) return -1;
        fixup(e->config_off, sizeof(mmce_config), &mmce_config, off, to, len);
        fixup(e->session_off, sizeof(pv2_session), &pv2_session, off, to, len);
        off += len;
    }
    if (e->flags & PV2_REDIRECT_STUB) {
        volatile uint32_t *entry = (volatile uint32_t *)(uintptr_t)pc0;
        entry[0] = seg[1u + 2u * (MODULE_SEGS - 1u)]; entry[1] = seg[2u + 2u * (MODULE_SEGS - 1u)];
    }
    return 0;
}
int pv2_load_exec(const char *name, uint32_t stack_base, uint32_t stack_offset) {
    uint32_t h = name_hash(name), n = pv2_redirect.count, hdr[19];
    for (uint32_t i = 0; i < n && i < PV2_REDIRECTS; ++i) {
        const volatile struct pv2_redirect_entry *e = &pv2_redirect.e[i];
        if (e->name_hash != h) continue;
        if (e->flags & PV2_REDIRECT_REFUSED) return 0;
#ifdef PV2_TEST_RETURN_EXEC
        if (e->flags == PV2_REDIRECT_RETURNING) return 0;
#endif
        crash_mmce_cancel_read();
        uint32_t seg[1u + 2u * MODULE_SEGS];
        if (pack_read(e->pack_offset, (uint8_t *)hdr, sizeof hdr)) return 0;
        uint32_t t_addr = hdr[6], t_size = hdr[7];
        /* segment list (pack blob after the text: count, (address, bytes)...) */
        if (e->hi_size && (e->hi_size < sizeof seg ||
                           pack_read(e->pack_offset + 2048u + t_size, (uint8_t *)seg, sizeof seg) ||
                           seg[0] > MODULE_SEGS)) return 0;
        pv2_irq_detach();
        if (pack_read(e->pack_offset + 2048u, (uint8_t *)(uintptr_t)t_addr, t_size)) return 0;
        uint8_t *text = (uint8_t *)(uintptr_t)t_addr;
        fixup(e->config_off, sizeof(mmce_config), &mmce_config, 2048u, text, t_size);
        fixup(e->session_off, sizeof(pv2_session), &pv2_session, 2048u, text, t_size);
        if (e->hi_size && install_segs(e, t_size, seg, hdr[4])) return 0;
        if (stack_base) { hdr[12] = stack_base; hdr[13] = stack_offset; }
        bios_a0(0x44, 0, 0, 0);                         /* FlushCache */
        return bios_a0(0x43, (uint32_t)(uintptr_t)&hdr[4], 1, 0); /* Exec */
    }
    return bios_a0(0x51, (uint32_t)(uintptr_t)name, stack_base, stack_offset);
}

#ifdef PV2_TEST_RETURN_EXEC
#ifdef MMCE_PACKET_WORKER
static int return_irq_detach(void);
static int return_irq_restore(uint32_t module_entry);
extern volatile uint32_t read_remaining;
extern int cd_stream_busy(void);
#else
/* The non-stream payload has no IRQ worker and does not support this test. */
int pv2_exec_returning(uint32_t desc, uint32_t argc, uint32_t argv) {
    (void)desc; (void)argc; (void)argv;
    return 0;
}
#endif
#ifdef MMCE_PACKET_WORKER
struct pv2_exec_manifest pv2_exec_manifest;
/* A failure after installation starts may leave a partial resident or an
 * active module IRQ. Stop before executing any more game code. */
static void return_exec_stall(void) { for (;;) __asm__ volatile("nop"); }
_Static_assert(sizeof(mmce_config) == PV2_EXEC_CONFIG_BYTES && sizeof(pv2_session) == PV2_EXEC_SESSION_BYTES,
               "Exec fingerprint fixup sizes");
static int return_ram_range(uint32_t addr, uint32_t size) {
    return addr >= 0x80000000u && addr < 0x80200000u && size <= 0x80200000u - addr;
}
static int abort_module_read(void) {
    cursor_valid = 0;
    for (unsigned i = 0; i < 200000u; ++i) {
        int e = abort_step(mmce_config.slot);
        if (!e) return 1;
        if (e != MMCE_FS_BUSY && e != 1) break;
        wait_us(20);
    }
    return 0;
}
/* ---- swap file: the boot resident's memory under the module's segments ----
 * The module's resident uses RAM the boot resident occupies too (reclaimed
 * kernel RAM): before the segments are installed, exactly their ranges are
 * written to the swap area at the end of the pack (launcher open_swap; the
 * pack handle is read/write), and read back after the module returns, before
 * the boot's IRQ handler can run again. Blocking SEEK_FILE + WRITE_FILE
 * (ps1-mmce-fs.md 04/05); only this handoff writes to the card, and only to
 * that area. */
#define SWAP_REQUEST 2048u
static int swap_wait(uint8_t *status) {   /* POLL until not BUSY; the selection stays open */
    for (unsigned i = 0; i < 200000u; ++i) {
        int e = begin_transaction(mmce_config.slot, FS_POLL);
        if (e) return e;
        e = send_zeroed(0);
        if (!e) e = receive_byte(status);
        if (e) { close_transaction(); return e; }
        if (*status != STATUS_BUSY) return 0;
        if ((e = finish_transaction())) return e;
        wait_us(50);
    }
    return MMCE_FS_REPLY;
}
/* Request (handle + value) that the device must accept as BUSY. */
static int swap_request(uint8_t command, uint8_t fd, uint32_t value, int seek) {
    uint8_t first = 0;
    int e = begin_transaction(mmce_config.slot, command);
    if (e) return e;
    e = send_zeroed(fd);
    if (!e && seek) e = send_u32(0);
    if (!e) e = send_u32(value);
    if (!e && seek) e = send_zeroed(0);                  /* origin: start */
    if (!e) e = receive_byte(&first);
    if (!e && first != STATUS_BUSY) e = MMCE_FS_REPLY;
    if (e) { close_transaction(); return e; }
    return finish_transaction();
}
static int swap_write(uint8_t fd, uint32_t offset, const uint8_t *src, uint32_t length) {
    uint8_t status, b[8];
    int e = swap_request(FS_SEEK_FILE, fd, offset, 1);
    if (!e) e = swap_wait(&status);
    if (e) return e;
    e = receive_fixed(b, 8);
    if (e) close_transaction(); else e = finish_transaction();
    if (e || status || be32(b) || be32(b + 4) != offset) return e ? e : MMCE_FS_REPLY;
    while (length) {
        uint32_t n = length > SWAP_REQUEST ? SWAP_REQUEST : length, sent = 0;
        uint16_t sequence = 0;
        if ((e = swap_request(FS_WRITE_FILE, fd, n, 0))) return e;
        for (;;) {
            if ((e = swap_wait(&status))) return e;
            if (status == STREAM_BLOCK_READY && sent < n) {
                uint32_t len = n - sent > MMCE_FS_BLOCK_SIZE ? MMCE_FS_BLOCK_SIZE : n - sent;
                e = send_u16(sequence);
                if (!e) e = send_u16((uint16_t)len);
                for (uint32_t i = 0; !e && i < len; ++i) e = send_zeroed(src[sent + i]);
                if (!e) e = receive_byte(&status);
                if (!e && status != STATUS_BUSY) e = MMCE_FS_REPLY;
                if (e) { close_transaction(); return e; }
                if ((e = finish_transaction())) return e;
                sent += len; ++sequence;
                continue;
            }
            if (status != STREAM_COMPLETE) { close_transaction(); return MMCE_FS_REPLY; }
            e = receive_fixed(b, 5);
            if (e) close_transaction(); else e = finish_transaction();
            if (e || b[0] || be32(b + 1) != n || sent != n) return e ? e : MMCE_FS_REPLY;
            break;
        }
        src += n; length -= n;
    }
    return 0;
}
/* All segment ranges in segment order, back to back in the swap file. */
static int swap_segments(const uint32_t *seg, int out) {
    uint8_t fd = (uint8_t)pv2_session.pack_fd;
    for (uint32_t k = 0, off = pv2_exec_manifest.swap_off; k < seg[0]; ++k) {
        uint8_t *at = (uint8_t *)(uintptr_t)seg[1u + 2u * k];
        uint32_t len = seg[2u + 2u * k];
        if (out ? swap_write(fd, off, at, len) : fd_read(fd, off, at, len)) return -1;
        off += len;
    }
    return 0;
}
int pv2_exec_returning(uint32_t desc, uint32_t argc, uint32_t argv) {
    const pv2_exec_descriptor *expected = &pv2_exec_manifest.descriptor;
    const uint32_t *seg = pv2_exec_manifest.segments;
    if ((desc & 3u) || desc < 0x80010000u || !return_ram_range(desc, 15u * 4u) ||
        pv2_redirect.count != 1 || pv2_redirect.e[0].flags != PV2_REDIRECT_RETURNING ||
        read_remaining || cd_stream_busy() || pending_active || abort_pending) return 0;
    const volatile struct pv2_redirect_entry *e = &pv2_redirect.e[0];
    pv2_exec_descriptor *live = (pv2_exec_descriptor *)(uintptr_t)desc;
    uint32_t text_addr = expected->text_addr, text_size = expected->text_size;
    /* The launcher has already validated the immutable fields in expected. */
    if (!pv2_exec_fields_match(live, expected) || !pv2_exec_stack_ok(live) ||
        (desc < text_addr + text_size && text_addr < desc + 15u * 4u) ||
        pv2_exec_fingerprint((const uint8_t *)(uintptr_t)text_addr, text_size, e->config_off, e->session_off) != e->hi_addr)
        return 0;
    volatile uint32_t *entry = (volatile uint32_t *)(uintptr_t)expected->entry;
    if (*entry != PV2_EXEC_UNARMED) return 0;
    if (!return_irq_detach()) return 0;
    cursor_valid = 0;
    if (swap_segments(seg, 1)) return_exec_stall();   /* nothing overwritten yet, but the IRQ is detached */
    uint32_t off = 2048u + text_size + 17u * sizeof(uint32_t);
    for (uint32_t k = 0; k < seg[0]; ++k) {
        uint8_t *to = (uint8_t *)(uintptr_t)seg[1u + 2u * k];
        uint32_t len = seg[2u + 2u * k];
        if (pack_read(e->pack_offset + off, to, len)) return_exec_stall();
        fixup(e->config_off, sizeof(mmce_config), &mmce_config, off, to, len);
        fixup(e->session_off, sizeof(pv2_session), &pv2_session, off, to, len);
        off += len;
    }
    uint8_t *text = (uint8_t *)(uintptr_t)text_addr;
    fixup(e->config_off, sizeof(mmce_config), &mmce_config, 2048u, text, text_size);
    fixup(e->session_off, sizeof(pv2_session), &pv2_session, 2048u, text, text_size);
    *entry = seg[15];
    bios_a0(0x44, 0, 0, 0);
    int result = bios_a0(0x43, desc, argc, argv);
    /* The boot's IRQ handler may live in the swapped ranges: CPU locked from
     * here, vector back, the module's transfer ended, then the ranges back. */
    uint32_t sr = lock_cpu();
    if (!return_irq_restore(seg[16]) || !abort_module_read()) return_exec_stall();
    cursor_valid = 0;
    if (swap_segments(seg, 0)) return_exec_stall();
    *entry = PV2_EXEC_UNARMED;
    bios_a0(0x44, 0, 0, 0);
    unlock_cpu(sr);
    return result;
}
#endif
#endif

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
extern volatile int read_pumping;
extern volatile uint32_t read_remaining;
#ifdef MMCE_STREAM
/* v2_stream.c: CdlReadN/ReadS streams are served here too (one sector part
 * per step, same guard); the VBlank worker covers games that never wait.
 * Stream steps are 512 bytes: at the highest reload that works on hardware
 * (0x12) that is ~45 scanlines, so steps fit the idle time of a busy frame
 * (a 2 KiB step is ~180 lines). */
#define STREAM_STEP_BYTES 512u
extern int cd_stream_busy(void);
extern void cd_stream_tick(unsigned budget);
extern void cd_stream_vblank(int may_fire);
#define STREAM_BUSY() cd_stream_busy()
#else
#define STREAM_BUSY() 0
#endif
static const volatile int *idle_vcount;   /* libetc VSync counter, once seen */
static int idle_obs, idle_last_step, idle_clock_ok;
/* stream variant (VBlank interrupt worker): VSync-wait passes seen, and
 * VBlanks without one */
static volatile uint32_t idle_obs_ticks __attribute__((unused)), irq_quiet __attribute__((unused));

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
    return (mode & 0x100) && (!(mode & 0x8) || T1_TARGET == 0xffffu) && (!(mode & 1) || (mode & 6) == 6);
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
#define PAD_QUIET_US 3000u   /* the same without a scanline clock */
#endif
#ifndef IDLE_MARGIN_LINES
#define IDLE_MARGIN_LINES PAD_QUIET_LINES
#endif
/* magic 'PV2S' first so probes can find the block in RAM (placement varies) */
struct pv2_idle_stats { uint32_t magic, steps, skipped, unanchored, no_clock, step_max, mode, irq_ticks, irq_spin, irq_steps; };
volatile struct pv2_idle_stats pv2_idle_stats = {0x53325650u, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static int idle_count = -1, anchor_count = -1;
static uint16_t idle_last, idle_anchor, idle_mode;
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
#define STEP_OVERHEAD_LINES 10u   /* POLL selection; the average covers the rest */
#ifdef MMCE_PACKET_WORKER
/* The CdRead machinery (worker pump, completion dispatch, end check) is
 * reached from the VBlank tick and the idle hook only through these
 * pointers, which the launcher fills when those chunks are placed anyway
 * (a hooked CdRead / CdReadSync ... pulled them in). A resident without
 * CdRead (stream-only, Metal Gear Solid) then does without ~1.6 KB. */
struct pv2_read_hooks { int (*pump)(int, unsigned); void (*done)(void); void (*end)(void); };
volatile struct pv2_read_hooks pv2_read_hooks;
#define READ_END_CHECK() do { if (pv2_read_hooks.end) pv2_read_hooks.end(); } while (0)
#else
#define READ_END_CHECK() pv2_read_end_check()
#endif
static uint16_t xfer_lpk = 200u;
static volatile uint32_t pv2_bytes_delivered;   /* read progress (run_read) */
static uint32_t step_bytes(uint32_t room) {
    if (room <= STEP_OVERHEAD_LINES) return 0;
    uint32_t bytes = ((room - STEP_OVERHEAD_LINES) * 1024u / xfer_lpk) & ~255u;
    return bytes > 2048u ? 2048u : bytes;
}
static void step_sample(uint32_t lines, uint32_t got) {
    if (got < 256u) return;
    uint32_t lpk = lines * 1024u / got;
    if (lpk > 4000u) lpk = 4000u;
    if (lpk < 16u) lpk = 16u;
    xfer_lpk = (uint16_t)((7u * xfer_lpk + lpk + 7u) / 8u);
}
#ifndef CARD_QUIET_FRAMES
#define CARD_QUIET_FRAMES 8u
#endif
static uint8_t idle_card_quiet;
void cd_idle_poll(int target, const volatile int *counter) {
    READ_END_CHECK();
    pv2_sdk_deliver(0);   /* queued CdControlF / CdRead completion (v2_sdk.c) */
    uint16_t now = T1_COUNT;
    int c = *counter;
    idle_vcount = counter; idle_obs = c; ++idle_obs_ticks;
    /* Memory card activity (a pad/card transfer selected, or the SIO
     * interrupt armed by the BIOS card driver), sampled on every call: the
     * idle hook then makes no transfer for CARD_QUIET_FRAMES. Steps in the
     * gaps of a card check still broke it (Silent Hill: retried for ~40 s,
     * rewriting the card's write-test frame 63); the VBlank tick, which
     * runs before the BIOS handler, did not. */
#ifndef PV2_NO_CARD_QUIET   /* diagnostic A/B */
    if ((CTRL & 2) || (R16(0xbf801074) & 0x80)) idle_card_quiet = CARD_QUIET_FRAMES;
#endif
    if (c != idle_count) {
        if (idle_card_quiet) --idle_card_quiet;
        if (idle_count >= 0) { idle_anchor = idle_last; anchor_count = idle_count + 1; }
        idle_count = c;
        /* once per frame: reading the mode register clears its reached-flags */
        idle_mode = T1_MODE; pv2_idle_stats.mode = idle_mode;
    }
    idle_last = now;
#ifdef PV2_T1_STRICT_IDLE   /* diagnostic A/B: old rule for the idle hook only */
    idle_clock_ok = (idle_mode & 0x100) && !(idle_mode & 0x8) && (!(idle_mode & 1) || (idle_mode & 6) == 6);
#else
    idle_clock_ok = t1_hblank_clock(idle_mode);
#endif
    if (c >= target || read_pumping || (!read_remaining && !STREAM_BUSY())) return;
    if (!idle_clock_ok) { ++pv2_idle_stats.no_clock; return; }
    if (idle_card_quiet) { ++pv2_idle_stats.skipped; return; }
    uint32_t frames = (uint32_t)(c - anchor_count);
    if (anchor_count < 0 || frames > 100u) { ++pv2_idle_stats.unanchored; return; }
    uint32_t lines = (GPUSTAT & (1u << 20)) ? 312u : 262u;   /* <= real PAL/NTSC frame */
    int32_t elapsed = (int32_t)(uint16_t)(now - idle_anchor) - (int32_t)(frames * lines);
    if (elapsed < 0) elapsed = 0;   /* cannot happen with lines <= real; be safe */
    uint32_t used = (uint32_t)elapsed + IDLE_MARGIN_LINES;
    uint32_t bytes = used < lines ? step_bytes(lines - used) : 0u;
    if (!bytes) { ++pv2_idle_stats.skipped; return; }
    /* The step runs with interrupts masked. The BIOS card driver (StartCARD)
     * talks to the memory card from the VBlank / SIO interrupt; one taken in
     * the middle of a step drove the card bus inside an MMCE transaction
     * (Silent Hill's card check failed and retried every second, rewriting
     * the card's write-test frame 63). A VBlank during the step now waits
     * for its end (the step is sized to end before it; the VBlank tick
     * delays the BIOS handler the same way). Like the tick, a step never
     * starts inside a pad or card transfer. */
    uint32_t sr = irq_mask();
    if ((CTRL & 2) || (R16(0xbf801074) & 0x80)) { idle_irq_restore(sr); ++pv2_idle_stats.skipped; return; }
    ++pv2_idle_stats.steps; idle_last_step = c;
    uint32_t ticks_before = pv2_idle_stats.irq_ticks, got0 = pv2_bytes_delivered;
#ifdef MMCE_PACKET_WORKER
#ifdef MMCE_STREAM
    if (!read_remaining) cd_stream_tick(bytes); else
#endif
    { if (pv2_read_hooks.pump) pv2_read_hooks.pump(0, bytes); if (pv2_read_hooks.done) pv2_read_hooks.done(); }
#else
    /* A frame with room for less than a full poll still gets a 256-byte step:
     * a game that reaches its VSync wait late in every frame and never polls
     * CdReadSync made no progress at all (Killing Zone, Granstream Saga:
     * one CdRead, then nothing). */
    if (bytes < 256u) { --pv2_idle_stats.steps; ++pv2_idle_stats.skipped; idle_irq_restore(sr); return; }
    poc_cd_read_sync(bytes >= MMCE_READ_POLL_BYTES ? 1 : 0x100, 0);   /* PoC step */
#endif
    uint16_t end = T1_COUNT, d = (uint16_t)(end - now);
    if (d > pv2_idle_stats.step_max) pv2_idle_stats.step_max = d;
    /* a VBlank tick inside the step (its transfers included) is not its cost */
    if (pv2_idle_stats.irq_ticks == ticks_before) step_sample(d, pv2_bytes_delivered - got0);
    idle_last = end;
    idle_irq_restore(sr);
}
/* libcd's CdRead ends with a Pause whose completion reaches the sync
 * callback (CdlComplete, CdlDiskError after a failed read); games detect
 * the end of a read that way (Spyro: Year of the Dragon). Reported through
 * v2_sdk.c's queue once the read is over. */
extern int cd_data_sync(int mode);
extern void pv2_sdk_queue_complete(int status);
static int read_end_pending;
#ifdef PV2_DEBUG
static const uint8_t *dbg_read_dst;
static uint32_t dbg_read_count, dbg_read_lba;
static int debug_line(const char *text);
static char *debug_hex(char *p, const char *tag, uint32_t v);
#endif
void pv2_read_end_check(void) {
    if (!read_end_pending || read_remaining || read_pumping) return;
    read_end_pending = 0;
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
/* Every way into a CdRead (cd_read, CdReadSync, CdReadFile via cd_read)
 * registers the machinery here: the static references place it exactly with
 * the hooks that can start a read. */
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
int cd_read(int count, void *destination, int mode) {
    read_hooks_arm();
    int queued = poc_cd_read(count, destination, mode);
    if (queued && idle_vcount) idle_obs = idle_last_step = *idle_vcount;
    read_end_pending = queued != 0;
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
    read_hooks_arm();
    int r = cd_read_sync_impl(mode, result);
    pv2_read_end_check();
    return r;
}
/* idle_obs_ticks at the previous CdReadSync(1). The idle hook only serves a
 * read if it runs between polls: NHL Powerplay 98 polls CdReadSync(1) ~1,000
 * times per frame without reaching its VSync wait, and the hooked wait's
 * counter (a game variable) stays still while it loads, so the counter
 * test alone left every poll status-only: the read never moved. */
static uint32_t sync_idle_seen;
static int cd_read_sync_impl(int mode, uint8_t *result) {
    uint32_t idle_ran = idle_obs_ticks != sync_idle_seen;
    sync_idle_seen = idle_obs_ticks;
    if (mode == 1 && idle_ran && idle_vcount && idle_clock_ok && !read_pumping) {
        int c = *idle_vcount;
        if (c - idle_obs <= 1 && c - idle_last_step <= 2) {
            read_pumping = 1;                     /* status only, no transfer */
            int n = poc_cd_read_sync(1, result);
            read_pumping = 0;
            return n;
        }
    }
    return poc_cd_read_sync(mode, result);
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
struct pv2_irq { uint32_t stack_top, next, own[2 * PV2_IRQ_OWN]; };
volatile struct pv2_irq pv2_irq;          /* stack_top, own from the launcher */
static int own_pc(uint32_t epc) {
    for (unsigned i = 0; i < PV2_IRQ_OWN; ++i)
        if (epc >= pv2_irq.own[2 * i] && epc < pv2_irq.own[2 * i + 1]) return 1;
    return 0;
}
extern void pv2_exc_entry(void);
extern int cd_worker_pump(int blocking, unsigned budget);
extern void cd_dispatch_completion(void);
extern uint32_t mmce_game_gp;
static uint32_t irq_idle_seen, irq_epc[2], irq_steps_seen, irq_starved;
#define VECTOR ((volatile uint32_t *)(uintptr_t)0x80000080u)
/* The two vector words irq_attach wrote. pv2_irq_detach compares against
 * these, not against pv2_exc_entry: an address reference would make the
 * whole VBlank tick part of pv2_load_exec's closure, which the launcher must
 * keep clear of every module (~7 KB more; THPS2's boot EXE then had no room
 * for the LoadExec hook at all). Nothing of the tick runs after detach. */
static uint32_t irq_vec[2];
static void irq_attach(void) {
    uint32_t e = (uint32_t)(uintptr_t)pv2_exc_entry, w0 = VECTOR[0], w1 = VECTOR[1];
#ifdef PV2_NO_IRQ
    return;
#endif
    if (!pv2_irq.stack_top) return;
    if (w0 == (0x3c1a0000u | ((e + 0x8000u) >> 16)) && w1 == (0x275a0000u | (e & 0xffffu))) return;
    /* only over the standard "lui k0,hi; addiu k0,k0,lo; jr k0; nop", or the
     * same with "ori k0,k0,lo": a game that installs its own vector after
     * CdInit (Knockout Kings 2000/2001, Tomb Raider II/III; built in code,
     * stored with sw 0x80($zero)) is taken over again on its next CdControl,
     * our entry continuing to its handler; otherwise the VBlank tick stops
     * and queued CdControlF completions never reach the game (Knockout Kings
     * waited forever for its Setloc's sync callback). */
    uint32_t op = w1 & 0xffff0000u;
    if ((w0 & 0xffff0000u) != 0x3c1a0000u || (op != 0x275a0000u && op != 0x375a0000u) ||
        VECTOR[2] != 0x03400008u || VECTOR[3]) return;
    pv2_irq.next = (w0 << 16) + (op == 0x375a0000u ? (w1 & 0xffffu) : (uint32_t)(int32_t)(int16_t)(w1 & 0xffffu));
    uint32_t sr;
    __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(sr));
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr & ~1u) : "memory");
    irq_vec[0] = 0x3c1a0000u | ((e + 0x8000u) >> 16);
    irq_vec[1] = 0x275a0000u | (e & 0xffffu);
    VECTOR[0] = irq_vec[0];
    VECTOR[1] = irq_vec[1];
    bios_a0(0x44, 0, 0, 0);                         /* FlushCache */
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr) : "memory");
}
void pv2_irq_detach(void) {
    uint32_t n = pv2_irq.next, sr;
    if (!n || !irq_vec[0] || VECTOR[0] != irq_vec[0] || VECTOR[1] != irq_vec[1]) return;
    __asm__ volatile("mfc0 %0,$12\n\tnop" : "=r"(sr));
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr & ~1u) : "memory");
    VECTOR[0] = 0x3c1a0000u | ((n + 0x8000u) >> 16);
    VECTOR[1] = 0x275a0000u | (n & 0xffffu);
    bios_a0(0x44, 0, 0, 0);                         /* FlushCache */
    __asm__ volatile("mtc0 %0,$12\n\tnop\n\tnop" :: "r"(sr) : "memory");
}
#ifdef PV2_TEST_RETURN_EXEC
static int return_irq_detach(void) {
    uint32_t sr = lock_cpu();
    uint32_t n = pv2_irq.next;
    int owned = n && irq_vec[0] && VECTOR[0] == irq_vec[0] && VECTOR[1] == irq_vec[1] &&
                VECTOR[2] == 0x03400008u && !VECTOR[3];
    if (owned) {
        VECTOR[0] = 0x3c1a0000u | ((n + 0x8000u) >> 16);
        VECTOR[1] = 0x275a0000u | (n & 0xffffu);
        bios_a0(0x44, 0, 0, 0);
    }
    unlock_cpu(sr);
    return owned;
}
/* The caller holds the CPU lock until the entry is disarmed. */
static int return_irq_restore(uint32_t module_entry) {
    uint32_t w0 = VECTOR[0], w1 = VECTOR[1];
    if ((w0 & 0xffff0000u) != 0x3c1a0000u || (w1 & 0xffff0000u) != 0x275a0000u ||
        VECTOR[2] != 0x03400008u || VECTOR[3]) return 0;
    uint32_t active = (w0 << 16) + (uint32_t)(int32_t)(int16_t)w1;
    if (active != pv2_irq.next && active != module_entry) return 0;
    VECTOR[0] = irq_vec[0];
    VECTOR[1] = irq_vec[1];
    return 1;
}
#endif
void cd_worker_install(void) {
    __asm__ volatile("move %0,$gp" : "=r"(mmce_game_gp));
    irq_attach();
}
void cd_worker_attach(int fresh) { (void)fresh; irq_attach(); }
#define IRQ_SPIN_LINES 200u
#define IRQ_FRAME_MARGIN 40u   /* lines left to a loading game before the next VBlank */
#define IRQ_SPIN_MARGIN PAD_QUIET_LINES   /* ... to a game busy-waiting for the read */
#if IRQ_FRAME_MARGIN < PAD_QUIET_LINES
#undef IRQ_FRAME_MARGIN
#define IRQ_FRAME_MARGIN PAD_QUIET_LINES
#endif
#define IRQ_STEP_OVERHEAD 10u  /* POLL selection (the per-KiB average covers the rest) */
/* While a stream is active the game expects sectors in the background (a
 * drive delivers them by DMA while the game decodes the previous data):
 * this much of every frame goes to transfers even when it does not spin. */
#define IRQ_BACKGROUND_LINES 160u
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
static void irq_work(uint32_t epc);
extern void worker_invoke_callback(pv2_cd_callback, int, uint8_t *);
void pv2_irq_tick(uint32_t epc) { irq_work(epc); }
static struct { uint16_t start; uint8_t max_steps, fill, clock, background, loading, spin; uint32_t limit, frame; } irq_plan;
static void irq_steps(void);
static volatile uint32_t irq_dbg_last, irq_dbg_est;
#ifdef PV2_DBG_PAD   /* diagnostic: VBlanks with a pad/card selection still open; ticks ending < 64 lines before the next VBlank; max tick lines */
static volatile uint32_t pv2_dbg_pad_sel, pv2_dbg_pad_late, pv2_dbg_pad_max;
#endif
static void irq_work(uint32_t epc) {
    ++pv2_idle_stats.irq_ticks;
#ifdef PV2_DBG_PAD
    if (CTRL & 2) ++pv2_dbg_pad_sel;
#endif
    /* the idle restore point recurs every VBlank but is a VSync wait, not a spin */
    int spin = !idle_restore_point && epc - irq_epc[0] + IRQ_SPIN_BYTES < 2u * IRQ_SPIN_BYTES &&
               irq_epc[0] - irq_epc[1] + IRQ_SPIN_BYTES < 2u * IRQ_SPIN_BYTES;
    irq_epc[1] = irq_epc[0]; irq_epc[0] = epc;
    if (idle_obs_ticks != irq_idle_seen) { irq_idle_seen = idle_obs_ticks; irq_quiet = 0; } else ++irq_quiet;
    /* paced stream ready event (v2_stream.c), same guards as transfers */
    /* Game RAM, or the resident in reclaimed kernel RAM (the game polling a
     * hook: Castlevania SotN's loader waits in CdReady/CdSync; before the
     * resident moved to kernel RAM such PCs were in game RAM). Refused: the
     * BIOS (ROM, or kernel RAM in use), which may be driving the card. */
    /* a KUSEG-linked game runs at 0x0001xxxx-0x001fxxxx (same RAM) */
    uint32_t gpc = epc < 0x00200000u ? epc | 0x80000000u : epc;
    int game_pc = (gpc >= 0x80010000u && gpc < 0x80200000u) || idle_restore_point || own_pc(epc);
    int may_fire = game_pc && !read_pumping &&
                   !(CTRL & 2) && !(R16(0xbf801074) & 0x80);
#ifdef PV2_DBG_FIRE   /* refusal reasons, 8-bit counters: PC, read pump, SIO select, SIO IRQ */
    extern volatile uint32_t pv2_dbg_fire[2];
    if (!may_fire) pv2_dbg_mf += (!game_pc ? 1u : 0u) | (read_pumping ? 0x100u : 0u) | ((CTRL & 2) ? 0x10000u : 0u) |
                                 ((R16(0xbf801074) & 0x80) ? 0x1000000u : 0u);
#endif
    cd_stream_vblank(may_fire);
    if (may_fire) { READ_END_CHECK(); pv2_sdk_deliver(worker_invoke_callback); }
    /* Background transfers cost the game CPU time (every byte is polled):
     * only when the idle hook made no transfer step for two VBlanks. A game
     * whose VSync wait gives the idle hook time gets its stream there for
     * free (NFS III races ran at ~0.7x on hardware with 160 background
     * lines every frame). Steps, not mere idle-hook calls, count: on
     * hardware at 0x12 the guard can skip every step of a short wait. */
    if (pv2_idle_stats.steps != irq_steps_seen) { irq_steps_seen = pv2_idle_stats.steps; irq_starved = 0; }
    else if (irq_starved < 255u) ++irq_starved;
#ifdef PV2_BG_ALWAYS   /* diagnostic A/B build: the old policy */
    int background = !spin && cd_stream_busy();
#else
    int background = !spin && cd_stream_busy() && irq_starved >= 2u;
#endif
    /* A pending CdRead the idle hook does not serve: a drive delivers it by
     * DMA while the game's main loop runs, and games time the read out by
     * VBlanks (Spyro: Year of the Dragon allows sectors + 120 VBlanks and
     * re-issues the read). The PC sample cannot tell such a loop from real
     * work, so the read gets the spin budget (scanline-bounded). */
    int loading = !spin && read_remaining && irq_starved >= 2u;
    unsigned max_steps = spin || loading ? 64u : background ? 16u : irq_quiet >= 30u ? 1u : 0u;
    /* Interrupted inside the BIOS (ROM, or kernel RAM below the game): it may
     * be driving the memory card over the same bus (NFS III: firstfile on
     * "bu00:" never returned when a tick ran there). Leave the bus alone. */
#ifdef PV2_DEBUG
    {
        static uint32_t debug_ticks;
        extern int cd_stream_location(void);
        extern int cd_stream_busy(void);
        if (++debug_ticks >= 60u && !read_pumping && !(CTRL & 2) && !(R16(0xbf801074) & 0x80)) {
            char line[64], *q = line;
            debug_ticks = 0;
            q = debug_hex(q, "v", pv2_idle_stats.irq_ticks);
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
                                  ((uint32_t)(sec_idle & 0xffu) << 8) | ((uint32_t)(abort_polls & 0xffu) << 16) |
                                  ((uint32_t)slow_header << 24));
            q = debug_hex(q, "l", sec_lba);
            q = debug_hex(q, "r", irq_dbg_est);
            q = debug_hex(q, "u", irq_dbg_last);
            q = debug_hex(q, "t", pv2_idle_stats.irq_steps);
            q[-1] = 0;
            (void)debug_line(line);
#ifdef PV2_DEBUG_MORE
            q = line;   /* transport profile, cumulative */
            extern volatile uint32_t pv2_prof_pb, pv2_prof_pl, pv2_prof_tc, pv2_prof_tl;
            q = debug_hex(q, "pb", pv2_prof_pb);
            q = debug_hex(q, "pl", pv2_prof_pl);
            q = debug_hex(q, "tc", pv2_prof_tc);
            q = debug_hex(q, "tl", pv2_prof_tl);
            q = debug_hex(q, "db", pv2_bytes_delivered);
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
    if (!game_pc) return;
    if (spin) ++pv2_idle_stats.irq_spin;
    if (!max_steps || read_pumping || (!read_remaining && !cd_stream_busy())) return;
    /* never take the bus from a PAD or card transfer (packet_worker.c) */
    if ((CTRL & 2) || (R16(0xbf801074) & 0x80)) return;
    uint16_t mode = idle_mode;
    if (!mode) mode = T1_MODE;
    int clock = t1_hblank_clock(mode);
    if (!clock && (spin || loading)) max_steps = 4;
    /* Clocked: steps sized to the room left (step_bytes). A pending CdRead
     * while the game spins or loads, or a stream while it spins, gets the
     * frame up to a margin before the next VBlank; a starved stream in a
     * running game gets the background budget. All budgets end at least
     * PAD_QUIET_LINES before the next VBlank. */
    uint32_t frame = (GPUSTAT & (1u << 20)) ? 312u : 262u;
    uint32_t limit = spin ? frame - IRQ_SPIN_MARGIN : loading ? frame - IRQ_FRAME_MARGIN :
                     background ? IRQ_BACKGROUND_LINES : IRQ_SPIN_LINES;
    if (limit > frame - PAD_QUIET_LINES) limit = frame - PAD_QUIET_LINES;
    irq_plan.start = T1_COUNT; irq_plan.max_steps = (uint8_t)max_steps; irq_plan.clock = (uint8_t)clock;
    irq_plan.fill = (uint8_t)(clock && (spin || loading || background));
    irq_plan.background = (uint8_t)background; irq_plan.loading = (uint8_t)loading; irq_plan.spin = (uint8_t)spin;
    irq_plan.limit = limit; irq_plan.frame = frame;
    irq_steps();
}
static void irq_steps(void) {
    uint16_t start = irq_plan.start;
    unsigned max_steps = irq_plan.max_steps;
    int fill = irq_plan.fill, clock = irq_plan.clock, background = irq_plan.background;
    uint32_t limit = irq_plan.limit, empty = 0, releases0 = bus_releases;
    /* per-step cost of the tick's own (poll-sized) steps: recent maximum,
     * decaying; independent of the idle hook's estimate */
    static uint16_t irq_est = 40u;
    mmce_irq_active = 1;
    for (unsigned steps = 0; steps < max_steps; ++steps) {
        uint16_t now = T1_COUNT;
        uint32_t used = (uint32_t)(uint16_t)(now - start), bytes = MMCE_READ_POLL_BYTES;
        if (fill) {
            bytes = used < limit ? step_bytes(limit - used) : 0u;
            /* the first step of a spinning or loading game always runs (the
             * tick starts at the VBlank) */
            if (!bytes) { if (steps || background) break; bytes = 256u; }
        }
        uint32_t got0 = pv2_bytes_delivered;
        if (read_remaining && pv2_read_hooks.pump) pv2_read_hooks.pump(0, bytes);
        else if (cd_stream_busy()) cd_stream_tick(fill ? bytes : 2340u);
        else break;
        if (pv2_read_hooks.done) pv2_read_hooks.done();
        ++pv2_idle_stats.irq_steps;
        irq_dbg_last = ((uint32_t)(steps + 1u) << 24) | ((uint32_t)max_steps << 16) | (uint16_t)(T1_COUNT - start);
        irq_dbg_est = ((uint32_t)xfer_lpk << 16) | (limit & 0xfffu) | ((uint32_t)(bytes >> 8) << 12) | ((uint32_t)clock << 31) |
                      ((uint32_t)irq_plan.loading << 30) | ((uint32_t)irq_plan.spin << 29);
        if (fill) {
            uint32_t got = pv2_bytes_delivered - got0;
            step_sample((uint16_t)(T1_COUNT - now), got);
            /* nothing ready (device still reading): a few cheap polls, then
             * leave the rest of the frame to the game */
            if (!got && ++empty >= 3u) break;
        } else if (clock && bytes == MMCE_READ_POLL_BYTES) {   /* unclocked/idle-quiet path estimate */
            uint32_t d = (uint16_t)(T1_COUNT - now);
            irq_est = (uint16_t)(d >= irq_est ? d : irq_est - ((irq_est - d) >> 3));
        }
    }
    mmce_irq_active = 0;
    /* pad quiet time (above), only after this tick selected the card: a step
     * that only delivered a held callback or found nothing to do leaves the
     * bus alone */
    if (bus_releases != releases0) {
        if (clock) { uint16_t t = T1_COUNT; while ((uint16_t)(T1_COUNT - t) < PAD_QUIET_LINES) { } }
        else wait_us(PAD_QUIET_US);
    }
#ifdef PV2_DBG_PAD
    {
        uint32_t used = (uint16_t)(T1_COUNT - start);
        if (clock && used + 64u > irq_plan.frame) ++pv2_dbg_pad_late;
        if (clock && used > pv2_dbg_pad_max) pv2_dbg_pad_max = used;
    }
#endif
}
#endif
