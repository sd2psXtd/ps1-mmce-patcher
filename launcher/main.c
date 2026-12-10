/* Generic MMCE launcher (patcher v2).
 *
 * Adapted from the Crash 2 proof-of-concept launcher: same MMCE boot, calibration,
 * CUE/ISO/SYSTEM.CNF handling and hand-off. Instead of a per-SHA target
 * table, the PS1 itself detects Psy-Q libcd in the loaded original EXE,
 * decides the hook set and resident location, relocates the shared MMCE
 * payload, retargets every live direct call and commits under guard.
 * Anything unsupported stops before the game runs.
 */
#include "core.h"
#include "calibration.h"
#include "screen.h"
#include "mmce/mmce_fs.h"
#include "mmce/mmce.h"
#include "mmce/mmce_disc.h"
#include "sio/sio.h"
#include "sio/transport.h"
#include "util/time.h"
#include "libcd_layout.h"
#include "plan.h"
#include <stddef.h>
#include "crt0.h"
#include "payload_reloc.h"
#include "resident_place.h"
#include "diagnostic/guarded_commit.h"
#include "mmce_disc.h"
#include "pv2_request.h"
#include "idle_detect.h"
#ifdef PV2_TEST_RESERVE_MODULES
#include "exec_descriptor.h"
#endif
#if defined(PV2_TEST_RETURN_EXEC) && !defined(PV2_TEST_RESERVE_MODULES)
#error PV2_TEST_RETURN_EXEC requires PV2_TEST_RESERVE_MODULES
#endif

#include "payload_blob.h"
#ifdef PV2_TEST_RETURN_EXEC
#define PACK_OPEN MMCE_FS_BLOB_UPDATE   /* the swap area at its end is written by the handoff */
#else
#define PACK_OPEN MMCE_FS_BLOB_READ
#endif
#ifdef PV2_TEST_CUE
/* Test builds: every launcher message also goes to the sd2psx USB serial
 * (MMCE command 0x26 of the patched firmware), once the SIO is set up. */
static int serial_ready;
static void serial_line(const char *s) {
    const sio_bus_t *bus = sio_bus_default();
    uint8_t r, n = 0;
    while (s[n] && n < 60u) ++n;
    if (!serial_ready || !bus || bus->select(bus->ctx, PV2_TEST_SLOT)) return;
    int e = bus->xfer(bus->ctx, 0x81, &r, 1) || bus->xfer(bus->ctx, 0x26, &r, 1) ||
            bus->xfer(bus->ctx, 0, &r, 1) || bus->xfer(bus->ctx, n, &r, 1);
    for (uint8_t i = 0; !e && i < n; ++i) e = bus->xfer(bus->ctx, (uint8_t)s[i], &r, i + 1u < n);
    bus->deselect(bus->ctx);
}
static void pv2_message(const char *s) { message(s); serial_line(s); }
static void pv2_hex_line(char *b, const char *s, unsigned v) {
    unsigned n = 0;
    while (*s && n < 52) b[n++] = *s++;
    for (int i = 28; i >= 0; i -= 4) b[n++] = "0123456789abcdef"[(v >> i) & 15];
    b[n] = 0;
}
static void pv2_hex_message(const char *s, unsigned v) {
    char b[61];
    pv2_hex_line(b, s, v);
    message(b);   /* original screen output (macro defined below) */
    serial_line(b);
}
#ifdef PV2_TRACE_PLACEMENT
static void placement_hex(const char *s, unsigned v) {
    char b[61];
    pv2_hex_line(b, s, v);
    serial_line(b);
}
#endif
#define message pv2_message
#define hex_message(s, v) pv2_hex_message(s, v)
#endif

extern void bios_flush_cache(void);
extern void start_game(uint32_t, uint32_t, uint32_t);

/* Resident fallback when the dead libcd range is too small. Above the
 * launcher image, below the header-validated game stack (>= 0x801f8000). It
 * is NOT a verified reservation: a game heap may reach it. */
#define FALLBACK_START PV2_STACK_WINDOW_BASE
#define FALLBACK_END 0x801f8000u

struct file { const sio_bus_t *bus; unsigned slot; uint8_t fd; };
struct iso_file { struct iso *iso; struct extent extent; };
static char image_name[NAME_CAP], boot_name[NAME_CAP], game_id[MMCE_GAME_ID_MAX + 1];
/* SYSTEM.CNF text: only parsed before calibration, so it lives in the still
 * free game area below the calibration buffers (loader.ld, 0x801bb000). */
#define CNF_TEXT_BYTES 4097u
#define cnf_text ((char *)(uintptr_t)0x801b9000u)
/* The CUE text (file mode only) is parsed before any analysis, so it shares
 * the high window later used by the layout workspace. */
static uint8_t header[2048];
/* Boot re-read buffer; also the placement temporaries (resident_place.c,
 * PV2_PLACE_WORK) and the shared trampoline words, each at its own time. */
uint8_t reread[4096] __attribute__((aligned(4)));
static struct iso disc;
static uint32_t selected_ack;
/* The detection workspace (20 KiB) lives between the fallback window and the
 * launcher stack (top 0x801ff000), leaving 8 KiB of stack. Game text/BSS are
 * header-validated to end below 0x801c0000, and nothing runs here until the
 * game starts. */
#define DETECT_WS_ADDR 0x801f8000u
#define detect_ws (*(struct pv2_libcd_workspace *)(uintptr_t)DETECT_WS_ADDR)
_Static_assert(sizeof(struct pv2_libcd_workspace) <= 0x801fd000u - DETECT_WS_ADDR, "detect workspace window");
static struct pv2_libcd_result detected;
/* Subchannel Q overrides the device holds for the mounted disc (GET_SUBQ). */
static uint16_t disc_subq_count;              /* overrides on the device (0: none) */
static uint32_t disc_subq_first, disc_subq_last;
/* The layout workspace (~27 KiB) is only needed before any placement; it
 * lives in the high-RAM window that the fallback resident uses afterwards
 * (below the launcher stack, above the launcher image). */
#define layout_ws (*(struct pv2_layout_workspace *)(uintptr_t)FALLBACK_START)
_Static_assert(sizeof(struct pv2_layout_workspace) <= FALLBACK_END - FALLBACK_START, "layout workspace window");
static struct pv2_layout_result layout;
/* Not in the detection workspace window (0x801f8000): without kernel RAM the
 * boot resident goes into the high window, which overlaps it, and installing
 * it overwrote the plan before the guarded commit (PLAN_REJECTED). */
static patch_plan plan;
static patch_record record;

static _Noreturn void die(const char *s) {
    message("STOPPED - NO PATCH APPLIED / NOT STARTED");
    message(s);   /* reason last, so it stays visible after scrolling */
    for (;;) { }
}
/* The module pack and its index are blobs of the mounted image
 * (ps1-mmce-image.md: PV2P, PV2I), opened as views on the disc handle; they
 * take no file handle of their own. */
static uint8_t disc_handle;
/* Launch request from a host menu (pv2_request.h); 1 taken, 0 none, -1 bad. */
static int take_request(unsigned *slot) {
    volatile struct pv2_request *r = (volatile struct pv2_request *)(uintptr_t)PV2_REQUEST_ADDRESS;
    _Static_assert(PV2_REQUEST_PATH == NAME_CAP, "request path size");
    if (r->magic != PV2_REQUEST_MAGIC || r->check != (~PV2_REQUEST_MAGIC ^ r->slot) || r->slot > 1) {
#ifdef PV2_TEST_CUE   /* test builds only: boot this CUE as if the Suite had asked */
        static const char test_cue[] = PV2_TEST_CUE;
        unsigned n = 0;
        while (n < NAME_CAP - 1u && (image_name[n] = test_cue[n])) ++n;
        image_name[n] = 0;
        *slot = PV2_TEST_SLOT;
        return 1;
#endif
        return 0;
    }
    r->magic = 0;
    unsigned i = 0;
    while (i < NAME_CAP && (image_name[i] = r->cue[i])) ++i;
    if (i == NAME_CAP) return -1;
    *slot = r->slot;
    return 1;
}
static int read_file(void *context, uint32_t at, void *dst, uint32_t length) {
    struct file *f = context; uint64_t pos = 0; uint32_t got = 0; uint8_t result = 0xff;
    int e = mmce_fs_seek_file(f->bus, f->slot, f->fd, at, 0, &pos, &result);
    if (e || result || pos != at) return -1;
    e = mmce_fs_read_file(f->bus, f->slot, f->fd, dst, length, &got, &result);
    return e || (result != MMCE_FS_RESULT_OK && result != MMCE_FS_RESULT_EOF) || got != length ? -1 : 0;
}
static int file_size(struct file *f, uint32_t *size) {
    uint64_t pos = 0; uint8_t r = 0xff;
    if (mmce_fs_seek_file(f->bus, f->slot, f->fd, 0, 2, &pos, &r) || r || pos > UINT32_MAX) return -1;
    *size = (uint32_t)pos; return 0;
}
static int close_file(struct file *f) {
    uint8_t r = 0xff; return mmce_fs_close_file(f->bus, f->slot, f->fd, &r) || r ? -1 : 0;
}
/* Payload bytes are not part of the launcher image: PV2PAYLD.BIN (payload/
 * build.py) sits at the root of the card holding the CUE (the MMCE Suite
 * keeps it there). Checked once at start (size + SHA-256 of this build);
 * at install each needed chunk is read straight to its resident address. */
static const char payload_name[] = "PV2PAYLD.BIN";
static const uint8_t payload_sha[32] = PV2_PAYLOAD_FILE_SHA256;
static const sio_bus_t *payload_bus;
static unsigned payload_slot;
#ifdef PV2_TEST_PAYLOAD_RAM
/* Test builds only: the EXE also carries the payload file at this address;
 * if it is this build's (SHA-256), it is written to the card first. */
static void install_test_payload(const sio_bus_t *bus, unsigned slot) {
    const uint8_t *blob = (const uint8_t *)(uintptr_t)PV2_TEST_PAYLOAD_RAM;
    uint8_t hash[32], fd = 0, result = 0xff;
    struct sha256 sha; sha_init(&sha); sha_update(&sha, blob, PV2_PAYLOAD_FILE_SIZE); sha_final(&sha, hash);
    for (unsigned i = 0; i < 32; ++i) if (hash[i] != payload_sha[i]) { message("TEST PAYLOAD: NOT THIS BUILD"); return; }
    int oe = 0;
    for (unsigned tries = 0; tries < 5; ++tries) {
        result = 0xff;
        oe = mmce_fs_open_file(bus, slot, 0x19, payload_name, &fd, &result);
        if (!oe && !result) break;
        if (bus->wait_us) bus->wait_us(bus->ctx, 200000);
        (void)mmce_fs_abort(bus, slot);
    }
    if (oe || result) {
        hex_message("TEST PAYLOAD: OPEN FAILED ", ((uint32_t)(oe & 0xffff) << 16) | result);
        return;
    }
    for (uint32_t at = 0; at < PV2_PAYLOAD_FILE_SIZE;) {
        uint32_t n = PV2_PAYLOAD_FILE_SIZE - at < 2048u ? PV2_PAYLOAD_FILE_SIZE - at : 2048u, written = 0;
        if (mmce_fs_write_file(bus, slot, fd, blob + at, n, &written, &result) || result || written != n) {
            message("TEST PAYLOAD: WRITE FAILED"); break;
        }
        at += n;
    }
    struct file f = {bus, slot, fd};
    (void)close_file(&f);
    message("TEST PAYLOAD WRITTEN");
}
#endif
static void check_payload_file(const sio_bus_t *bus, unsigned slot) {
    struct file f = {bus, slot, 0}; uint8_t result = 0xff, hash[32]; uint32_t size = 0;
#ifdef PV2_TEST_PAYLOAD_RAM
    install_test_payload(bus, slot);
#endif
    if (mmce_fs_open_file(bus, slot, 0, payload_name, &f.fd, &result) || result) die("PV2PAYLD.BIN NOT FOUND AT CARD ROOT");
    if (file_size(&f, &size) || size != PV2_PAYLOAD_FILE_SIZE) die("PV2PAYLD.BIN IS FROM ANOTHER BUILD");
    struct sha256 sha; sha_init(&sha);
    for (uint32_t at = 0; at < size; at += sizeof reread) {
        uint32_t n = size - at < sizeof reread ? size - at : sizeof reread;
        if (read_file(&f, at, reread, n)) die("PV2PAYLD.BIN READ FAILED");
        sha_update(&sha, reread, n);
    }
    if (close_file(&f)) die("PV2PAYLD.BIN CLOSE FAILED");
    sha_final(&sha, hash);
    for (unsigned i = 0; i < 32; ++i) if (hash[i] != payload_sha[i]) die("PV2PAYLD.BIN IS FROM ANOTHER BUILD");
    payload_bus = bus; payload_slot = slot;
}
/* When the launcher starts nothing may still hold an MMCE handle: the Suite
 * closed its files, everything else is left from an earlier session (a
 * patched game never closes its disc or raw data file, and a reset button
 * press does not reset the card). The device has four handle slots and one
 * disc mount (OPEN_DISC answers NO_HANDLES while a disc is mounted), so a
 * second boot after a reset failed with MMCE DISC OPEN ERROR 0000010C. */
static void release_stale_handles(const sio_bus_t *bus, unsigned slot) {
    unsigned closed = 0;
    /* A reset during a transfer can leave the device's filesystem side
     * mid-operation (further opens fail): abort it first. */
    (void)mmce_fs_abort(bus, slot);
    for (uint8_t h = 1; h <= 4; ++h) {
        uint8_t r = 0xff;
        if (!pv2_disc_close(bus, slot, h)) ++closed;
        if (!mmce_fs_close_file(bus, slot, h, &r) && !r) ++closed;
        r = 0xff;
        if (!mmce_fs_close_dir(bus, slot, h, &r) && !r) ++closed;
    }
    if (closed) hex_message("STALE MMCE HANDLES CLOSED ", closed);
}
static int fetch_payload(void *ctx, uint32_t at, uint8_t *to, uint32_t n) { return read_file(ctx, at, to, n); }
static uint32_t calibrate(struct file *image, struct cue_image layout_, struct extent exe) {
    selected_ack = SIO_BLOCK_ACK_LAST;
    mmce_fs_set_read_ack(image->slot, SIO_BLOCK_ACK_LAST);
    uint8_t mode_fd = 0, result = 0xff;
    int mode_error = mmce_fs_open_file(image->bus, image->slot, 0, "MMCE.SLOW", &mode_fd, &result);
    if (mode_error) die("MMCE SPEED OPTION READ FAILED");
    if (!result) {
        struct file mode = {image->bus, image->slot, mode_fd};
        if (close_file(&mode)) die("MMCE SPEED OPTION CLOSE FAILED");
#if defined(PV2_TEST_RELOAD) && PV2_TEST_RELOAD != 0x88
        die("REMOVE MMCE.SLOW FOR FIXED RELOAD TEST");
#endif
        message("STANDARD MMCE SPEED REQUESTED");
        return 0x88;
    }
    if (result != MMCE_FS_RESULT_NOT_FOUND) die("MMCE SPEED OPTION ACCESS FAILED");
    uint32_t positions[4] = {16, exe.lba, exe.lba + exe.size / 4096, exe.lba + (exe.size - 1) / 2048};
    for (unsigned i = 0; i < 4; ++i) {
        positions[i] = positions[i] * layout_.stride + layout_.offset;
        if (positions[i] > disc.image.size || 4096 > disc.image.size - positions[i])
            positions[i] = disc.image.size - 4096;
    }
    uint32_t best;
    if (calibrate_image(&disc.image, image->bus, image->slot, positions, &best)) die("MMCE CALIBRATION FAILED");
#ifdef PV2_MIN_RELOAD   /* diagnostic: emulate the hardware's fastest reliable reload */
#ifdef PV2_TEST_RELOAD
#error Select either PV2_MIN_RELOAD or PV2_TEST_RELOAD
#endif
    if (best < PV2_MIN_RELOAD) best = PV2_MIN_RELOAD;
#endif
    hex_message("SAMPLED MMCE BAUD RELOAD ", best);
    message("READ MODE: PIPELINE WITH ACK");
    return best;
}
static int read_iso(void *context, uint32_t at, void *dst, uint32_t length) {
    struct iso_file *f = context; return iso_read(f->iso, f->extent, at, dst, length);
}
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int same(const char *a, const char *b) {
    while (*a && upper(*a) == upper(*b)) { ++a; ++b; }
    return !*a && !*b;
}
static int is_image(const char *s) {
    unsigned n = 0; while (s[n]) ++n;
    return n >= 6 && same(s + n - 5, ".MMCD");
}
/* Any root *.MMCD; GAME.MMCD wins; several others are ambiguous. */
static int find_image(const sio_bus_t *bus, unsigned slot) {
    uint8_t handle = 0, result = 0xff; int found = 0, preferred = 0, failed = 0;
    if (mmce_fs_open_dir(bus, slot, "", &handle, &result) || result) return 0;
    for (unsigned count = 0; count < 4096; ++count) {
        char name[NAME_CAP]; mmce_fs_dir_entry_t ent;
        int e = mmce_fs_read_dir(bus, slot, handle, &ent, name, sizeof name, &result);
        if (!e && result == MMCE_FS_RESULT_EOF) break;
        if (e || result) { failed = 1; break; }
        if (ent.type == MMCE_FS_TYPE_FILE && is_image(name)) {
            if (same(name, "GAME.MMCD")) { preferred = 1; found = 1; }
            else if (preferred) continue;
            else ++found;
            if (found == 1) { unsigned i = 0; do { image_name[i] = name[i]; } while (name[i++]); }
        }
        if (count == 4095) failed = 1;
    }
    int e = mmce_fs_close_dir(bus, slot, handle, &result);
    if (e || result || failed) return -1;
    return found > 1 ? -2 : found;
}
/* Boot EXE text that reaches into the launcher's own RAM (Ace Combat 3's
 * loader: 0x80160000-0x801d7800) is staged: loaded, analysed and patched at
 * exe_load = 0x801c0000 - size (the game area is free by then), then moved
 * to its base by hi_copy (hi_copy.S) from above the launcher stack just
 * before the game starts; that also clears the BSS. The text and BSS must
 * end below 0x801f8000 (request block, launcher stack, hi_copy): the
 * fallback window and the layout workspace below it are launcher-only until
 * the copy, and high_window() starts above the text (Breath of Fire III:
 * 0x80096800-0x801f7000). */
static uint32_t exe_load;
static int boot_kuseg;   /* boot EXE linked at KUSEG (analysed at its KSEG0 alias) */
static int module_kuseg; /* the module being patched is KUSEG-linked */
/* KUSEG RAM address (0x00010000-0x001fffff) to its KSEG0 alias (same RAM). */
static uint32_t kuseg_fold(uint32_t a) { return a >= 0x00010000u && a < 0x00200000u ? a | 0x80000000u : a; }
extern const uint32_t hi_copy[], hi_copy_end[];
#define HI_COPY_AT 0x801ff000u   /* above the launcher stack, below the game stack top */
static _Noreturn void start_staged(const struct exe_header *h) {
    volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)HI_COPY_AT;
    uint32_t words = (uint32_t)(hi_copy_end - hi_copy);
    if (words > 0xc0u) for (;;) { }
    for (uint32_t i = 0; i < words; ++i) dst[i] = hi_copy[i];
    volatile uint32_t *arg = dst + 0xc0u;   /* parameter block at +0x300 */
    arg[0] = h->base; arg[1] = exe_load; arg[2] = h->size; arg[3] = h->bss;
    arg[4] = h->bss_size; arg[5] = h->kuseg ? h->entry & 0x1fffffffu : h->entry; arg[6] = h->gp; arg[7] = h->stack;
    bios_flush_cache();
    ((void (*)(volatile uint32_t *))(uintptr_t)HI_COPY_AT)(arg);
    for (;;) { }
}
/* Load header + text into RAM (hashing the whole file for the log); the
 * transfer check is reread_matches. */
static int hash_source(const struct reader *source, struct exe_header *h, uint8_t hash[32], int load) {
    if (source->size > 2 * 1024 * 1024 || source->size < 2048 || source->read(source->ctx, 0, header, sizeof header))
        return -1;
    if (pv2_boot_header_parse(header, source->size, h, &exe_load)) return -2;
    boot_kuseg = (int)h->kuseg;
    struct sha256 sha; sha_init(&sha); sha_update(&sha, header, sizeof header);
    uint32_t pos = 0;
    while (pos < source->size - 2048) {
        uint32_t n = source->size - 2048 - pos;
        uint8_t *dst = reread;
        if (load && pos < h->size) {
            if (n > h->size - pos) n = h->size - pos;
            if (n > 32768) n = 32768;
            dst = (uint8_t *)(uintptr_t)(exe_load + pos);
        } else if (n > sizeof reread) n = sizeof reread;
        if (source->read(source->ctx, 2048 + pos, dst, n)) return -3;
        sha_update(&sha, dst, n); pos += n;
        if (load && pos <= h->size && (pos & 0xffff) == 0) hex_message("LOADED ", pos);
    }
    sha_final(&sha, hash);
    return 0;
}
/* The boot EXE is read once (1.1 MB took 21 s per pass for Need for Speed
 * III). Transfer stability: the header and seven text sectors spread over the
 * file (16 KiB) are read again at the same speed and compared byte for byte
 * with what was loaded; calibration already compared 16 KiB read twice. */
static int reread_matches(const struct reader *source, const struct exe_header *h) {
    if (source->read(source->ctx, 0, reread, 2048)) return -1;
    for (uint32_t i = 0; i < 2048; ++i) if (reread[i] != header[i]) return -1;
    uint32_t sectors = (h->size + 2047u) / 2048u;
    for (uint32_t k = 0; k < 7u && sectors; ++k) {
        uint32_t off = (k == 6u ? sectors - 1u : (sectors - 1u) / 6u * k) * 2048u;
        uint32_t n = h->size - off < 2048u ? h->size - off : 2048u;
        const uint8_t *ram = (const uint8_t *)(uintptr_t)(exe_load + off);
        if (source->read(source->ctx, 2048u + off, reread, n)) return -1;
        for (uint32_t i = 0; i < n; ++i) if (reread[i] != ram[i]) return -1;
    }
    return 0;
}
static uint32_t irq_save(void *c) {
    uint32_t s; (void)c;
    __asm__ volatile("mfc0 %0, $12\n\tnop" : "=r"(s));
    __asm__ volatile("mtc0 %0, $12\n\tnop\n\tnop" : : "r"(s & ~1u));
    return s;
}
static void irq_restore(void *c, uint32_t s) { (void)c; __asm__ volatile("mtc0 %0, $12\n\tnop\n\tnop" : : "r"(s)); }
static int read_word(void *c, volatile uint32_t *a, uint32_t *v) { (void)c; *v = *a; return 0; }
static int flush_code(void *c) { (void)c; bios_flush_cache(); return 0; }
static _Noreturn void fatal(void *c, uint32_t reason) {
    (void)c; hex_message("COMMIT FAILURE ", reason); die("PARTIAL PATCH - HALTED");
}
static void fatal_wrapper(void *c, uint32_t reason) { fatal(c, reason); }
static const struct p2_commit_ops commit_ops = { 0, irq_save, irq_restore, read_word, flush_code, fatal_wrapper };

static uint8_t disc_tracks;
static uint32_t disc_leadout;
static struct pv2_disc_reader disc_reader;
static struct pv2_resident_hooks resident_hooks;
static uint8_t needed[PV2_MAX_CHUNKS];
static uint32_t chunk_addr[PV2_MAX_CHUNKS];
/* Licensing region from the boot file prefix (SxES/SxUS/SxPS/SxPM...). */
static uint32_t boot_region(const char *boot) {
    const char *leaf = boot;
    for (const char *q = boot; *q; ++q) if (*q == '\\' || *q == '/' || *q == ':') leaf = q + 1;
    if (upper(leaf[0]) != 'S' || !leaf[1] || !leaf[2]) return 0;
    switch (upper(leaf[2])) {
    case 'E': return 0x45454353u;  /* "SCEE" */
    case 'U': return 0x41454353u;  /* "SCEA" */
    case 'P': return 0x49454353u;  /* "SCEI" */
    default: return 0;
    }
}

/* ---- image patching shared by the boot EXE and packed modules ---- */
static int read_mode(int redirecting);
static struct {
    int disc_mode; unsigned slot; uint8_t fd; uint32_t stride, offset, baud, length, pack_fd;
    /* Disc mode only: the data track's own file (0xff: none). With a module
     * pack the residents read game data through it, so they carry only the
     * file read path (which the pack needs anyway). */
    uint8_t data_fd; uint32_t data_stride, data_offset;
    const sio_bus_t *bus;
} g;
/* 0 open, 1 the device has no blob views (OPEN_DISC_BLOB unknown), -1 error. */
static int no_blob_views;
static int open_blob(const char tag[4], uint8_t access, uint8_t *fd) {
    uint8_t result = 0xff;
    int e = mmce_fs_open_disc_blob(g.bus, g.slot, disc_handle, tag, access, fd, &result);
    if (e == MMCE_FS_UNSUPPORTED) return 1;
    return e || result ? -1 : 0;
}
/* A module's resident outside its own text: one segment per used free range
 * (kernel RAM pieces, high window), stored after the text in the pack. */
#define MODULE_SEGS 8u
#define SEG_HEADER (4u + 8u * MODULE_SEGS)
struct pv2_target {
    uint32_t base, size;   /* guest load address and text bytes */
    uint8_t *data;         /* current location of the text (boot EXE: base, or its stage) */
    int module;            /* retargets applied directly */
    uint32_t config_at, session_at, redirect_at; /* guest addresses (out) */
    int in_libcd;          /* out: resident placed in dead libcd code */
    uint8_t *hi_data;      /* module: staging copy of the high window (NULL: no fallback) */
    uint32_t hi_lo, hi_hi; /* out: resident span in the high window when !in_libcd */
    int index;             /* module index, -1 for the boot EXE */
    uint32_t entry;        /* PS-X EXE pc0 (start-up code for the crt0 analysis) */
    struct pv2_range win;  /* out: verified high window (Psy-Q stack reserve), or empty */
    int idle;              /* out: VSync wait idle-poll hook installed */
    struct pv2_range seg[MODULE_SEGS]; /* out (modules): resident outside the text */
    uint32_t seg_count;
    int shared;            /* out (modules): calls the boot resident through trampolines */
    uint32_t stub_at;      /* out (modules): 20 bytes reserved for an entry-install stub */
    int installer;         /* out (modules): its resident carries the entry installer */
};
/* High window: the low part of the game's Psy-Q stack reserve, between its
 * heap end and $sp minus the stack margin. A game whose start-up is not
 * recognised gets no window (no high fallback at all). Modules stage their
 * window copy in HI_STAGE bytes. The boot window also stays below the
 * launcher stack and above the launcher image while the launcher runs. */
#define HI_STAGE PV2_STACK_WINDOW_STAGE
/* Modules stage reclaimed kernel RAM (0x80008000..0x80010000) after the
 * window copy. */
#define K_STAGE_LO 0x80008000u
#define K_STAGE 0x8000u
/* ---- reclaimed kernel RAM (BIOS CD driver removed), boot EXE only ----
 * Ranges from the survey table for the identified BIOS ROM, plus the space
 * above the kernel TCB/EvCB tables sized from the game's SYSTEM.CNF. Used only
 * if the EXE calls _96_remove, minus anything the EXE addresses itself, and
 * only where kernel RAM is still all-zero at launch. */
#include "kernel_ranges.h"
static struct pv2_range kernel_free[PV2_KERNEL_RANGES_MAX + 1 + 4];   /* + room for exact cuts */
/* The boot EXE's free kernel RAM, once known: module residents are packed
 * before the boot EXE is read, so a module may take kernel RAM the boot EXE
 * claims (Dead or Alive: SysInitMemory 0x8000e900). On that conflict the
 * boot EXE's ranges are kept here and the modules are packed again inside
 * them (main: one repack, then the EXE is read again). */
static struct pv2_range boot_kfree[sizeof kernel_free / sizeof kernel_free[0]];
static uint32_t boot_kfree_count, boot_kfree_known;
static const char REPACK[] = "MODULE KERNEL RAM NOT FREE FOR BOOT EXE";
static uint32_t kernel_free_count;
/* Final summary screen (shown before the game starts). */
static uint32_t kernel_bytes;
static const char *game_id_state = "GAME ID: NOT SENT";
static int boot_stream, boot_vblank, boot_shared;
static uint32_t bios_a0(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    register uint32_t r4 __asm__("$4") = a0, r5 __asm__("$5") = a1, r6 __asm__("$6") = a2, r9 __asm__("$9") = fn;
    register uint32_t r2 __asm__("$2");
    __asm__ volatile("li $10,0xa0\n\tjalr $10\n\tnop" : "=r"(r2), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r9)
                     :: "$1", "$3", "$7", "$8", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "memory");
    return r2;
}
/* Version strings of the surveyed ROMs that carry one (SCPH-1000/3000 do
 * not); matched only against the exact text in the ROM. */
static const char surveyed_versions[][21] = {
    "2.0 05/10/95 E", "2.1 07/17/95 J", "2.2 12/04/95 A", "2.2 12/04/95 J", "3.0 01/06/97 E",
    "3.0 09/09/96 J", "3.0 11/18/96 A", "4.0 08/18/97 J", "4.1 12/16/97 A", "4.1 12/16/97 E",
    "4.3 03/11/00 J", "4.4 03/24/00 E", "4.5 05/25/00 A",
};
static int launched_by_suite;
static int surveyed_version(void) {
    static const char tag[] = "System ROM Version ";
    for (uint32_t a = 0xbfc7e000u; a < 0xbfc7ffc0u; ++a) {
        unsigned n = 0;
        while (n < sizeof tag - 1u && *(volatile const char *)(uintptr_t)(a + n) == tag[n]) ++n;
        if (n != sizeof tag - 1u) continue;
        for (unsigned v = 0; v < sizeof surveyed_versions / sizeof surveyed_versions[0]; ++v) {
            unsigned i = 0;
            while (surveyed_versions[v][i] && *(volatile const char *)(uintptr_t)(a + n + i) == surveyed_versions[v][i]) ++i;
            if (!surveyed_versions[v][i]) return 1;
        }
        return 0;
    }
    return 0;
}
static uint32_t rom_fnv(void) {
    uint32_t h = 2166136261u;
    for (uint32_t a = 0xbfc00000u; a < 0xbfc80000u; a += 4) {
        uint32_t w = *(volatile uint32_t *)(uintptr_t)a;
        for (unsigned i = 0; i < 4; ++i) h = (h ^ ((w >> (8 * i)) & 0xffu)) * 16777619u;
    }
    return h;
}
/* SYSTEM.CNF "KEY = hex" (BIOS semantics: hexadecimal); dflt when absent. */
static uint32_t cnf_value(const char *key, uint32_t dflt) {
    for (const char *p = cnf_text; *p; ++p) {
        if (p != cnf_text && p[-1] != '\n' && p[-1] != '\r') continue;
        const char *q = p, *k = key;
        while (*q == ' ' || *q == '\t') ++q;
        while (*k && (*q | 32) == (*k | 32)) { ++q; ++k; }
        if (*k) continue;
        while (*q == ' ' || *q == '\t') ++q;
        if (*q++ != '=') continue;
        while (*q == ' ' || *q == '\t') ++q;
        uint32_t v = 0; unsigned digits = 0;
        for (;; ++q, ++digits) {
            char c = *q;
            if (c >= '0' && c <= '9') v = v * 16u + (uint32_t)(c - '0');
            else if ((c | 32) >= 'a' && (c | 32) <= 'f') v = v * 16u + (uint32_t)((c | 32) - 'a' + 10);
            else break;
        }
        return digits ? v : dflt;
    }
    return dflt;
}
/* Parsed once right after SYSTEM.CNF is read: the boot EXE load may
 * overwrite cnf_text (text reaching 0x801b9000, or a staged EXE). */
static uint32_t cnf_tcb, cnf_event, cnf_stack;
static void parse_game_conf(void) {
    cnf_event = cnf_value("EVENT", 0x10); cnf_tcb = cnf_value("TCB", 4);
    cnf_stack = cnf_value("STACK", 0x801fff00u);
}
/* Apply the game's SYSTEM.CNF kernel configuration like the BIOS boot does
 * (A0h:9Ch SetConf), unless it already matches (A0h:9Dh GetConf). */
static void apply_game_conf(void) {
    uint32_t ev = 0, tcb = 0, stack = 0;
#ifdef PV2_NO_SETCONF
    return;
#endif
    uint32_t want_stack = cnf_stack;
    bios_a0(0x9d, (uint32_t)(uintptr_t)&ev, (uint32_t)(uintptr_t)&tcb, (uint32_t)(uintptr_t)&stack);
    if (ev != cnf_event || tcb != cnf_tcb) {
        bios_a0(0x9c, cnf_event, cnf_tcb, want_stack);
        /* SetConf reinitialises the kernel, root counters included: on a real
         * BIOS the next MMCE reads then failed (MiSTer .150: every game stopped
         * at ISO VOLUME DESCRIPTOR READ FAILED). Timer 2 is the MMCE library's
         * clock (util_time: CPU/8); set it up again, and mask interrupts as at start. */
        util_time_init();
        *(volatile uint16_t *)0xbf801074 = 0; *(volatile uint32_t *)0xbf801070 = 0;
        hex_message("KERNEL CONF SET, EVENT ", cnf_event);
    }
}
static int calls_bios(const struct pv2_target *t, uint32_t table, uint32_t fn) {
    const uint32_t *w = (const uint32_t *)(uintptr_t)t->data;
    uint32_t words = t->size / 4u;
    for (uint32_t i = 0; i + 2 < words; ++i) {
        if (w[i] != (0x240a0000u | table) || w[i + 1] != 0x01400008u || w[i + 2] != (0x24090000u | fn)) continue;
        uint32_t stub = t->base + 4u * i;
        for (uint32_t k = 0; k < words; ++k) {
            uint32_t op = w[k] >> 26, pc = t->base + 4u * k;
            if ((op == 2u || op == 3u) && ((((pc + 4u) & 0xf0000000u) | ((w[k] & 0x03ffffffu) << 2)) == stub)) return 1;
        }
    }
    return 0;
}
static void drop_overlap(uint32_t lo, uint32_t hi) {
    for (uint32_t i = 0; i < kernel_free_count; ++i)
        if (lo < kernel_free[i].end && hi > kernel_free[i].start) kernel_free[i].start = kernel_free[i].end;
}
/* Exact exclusion of [lo, hi): a range is split when there is room for the
 * second part (else it is cut back to its lower part). */
static void cut_exact(uint32_t lo, uint32_t hi) {
    const uint32_t cap = sizeof kernel_free / sizeof kernel_free[0];
    for (uint32_t i = 0, n = kernel_free_count; i < n; ++i) {
        struct pv2_range *r = &kernel_free[i];
        if (hi <= r->start || lo >= r->end) continue;
        if (lo > r->start && hi < r->end) {
            if (kernel_free_count < cap) {
                kernel_free[kernel_free_count].start = hi; kernel_free[kernel_free_count].end = r->end; ++kernel_free_count;
            }
            r->end = lo;
        } else if (lo > r->start) r->end = lo;
        else r->start = hi < r->end ? hi : r->end;
    }
}
#define PV2_KERNEL_PATCH_LO 0x8000df80u
#define KERNEL_TABLE_UNKNOWN 0xffffu
/* Survey table entry for this BIOS (memoised: the ROM hash reads 512 KiB). */
static uint32_t kernel_table_index(void) {
    static uint32_t index = 0xffffffffu;
    if (index != 0xffffffffu) return index;
    uint32_t id = rom_fnv(), k;
    for (k = 0; k < sizeof pv2_kernel_ranges / sizeof pv2_kernel_ranges[0] && pv2_kernel_ranges[k].rom_fnv != id; ++k) { }
    if (k == sizeof pv2_kernel_ranges / sizeof pv2_kernel_ranges[0]) {
        /* A surveyed retail ROM patched in place (MiSTer fast boot, region
         * patches) changes the hash, not the kernel: accept the exact
         * version string of a surveyed ROM. All surveyed ROMs share the
         * same ranges (kernel_table.py). */
        k = surveyed_version() ? 0u : KERNEL_TABLE_UNKNOWN;
        if (k) hex_message("KERNEL RAM: UNKNOWN BIOS ", id);
        else hex_message("KERNEL RAM: BIOS BY VERSION, HASH ", id);
    }
    return index = k;
}
/* GAME.PVI key part: the kernel ranges this BIOS gives (module residents may
 * sit there), not the ROM hash: a pack built under another BIOS with the same
 * ranges stays valid (a MiSTer's in-place patched ROM vs its file), any other
 * BIOS rebuilds. 0: unknown BIOS (no kernel RAM). */
static uint32_t kernel_key(void) {
    uint32_t k = kernel_table_index(), h = 2166136261u;
    if (k == KERNEL_TABLE_UNKNOWN) return 0;
    for (uint32_t i = 0; i < pv2_kernel_ranges[k].count; ++i) {
        h = (h ^ pv2_kernel_ranges[k].r[i].start) * 16777619u;
        h = (h ^ pv2_kernel_ranges[k].r[i].end) * 16777619u;
    }
    return h | 1u;
}
/* Entry-install cell (payload PV2_REDIRECT_STUB): the kernel word a resident
 * serving a stub module publishes its installer in, read by the module's entry
 * stub. Kept out of every resident; usable only if every image leaves it free. */
#include "payload/kinstall.h"
#define PV2_CELL PV2_KI_CELL
/* The last kernel_ranges() image leaves the kernel installer's RAM
 * [PV2_KI_BASE, 0x80010000) free (game code; residents avoid it themselves). */
static int kernel_cell;
static void kernel_ranges(const struct pv2_target *t) {
    kernel_free_count = 0; kernel_cell = 0;
#ifdef PV2_NO_KERNEL_RAM
    (void)t; return;
#endif
    uint32_t k = kernel_table_index();
    if (k == KERNEL_TABLE_UNKNOWN) return;
    if (!calls_bios(t, 0xa0, 0x72)) { message("KERNEL RAM: GAME KEEPS BIOS CD DRIVER"); return; }
    for (uint32_t i = 0; i < pv2_kernel_ranges[k].count; ++i) {
        /* Psy-Q libcard/libapi patch the kernel at 0x8000DF80 (9 words of
         * card SIO code, game-side copy: Spyro YotD); the BIOS-only survey
         * never sees it. */
        struct pv2_range r = pv2_kernel_ranges[k].r[i];
        if (r.end > PV2_KERNEL_PATCH_LO && r.start < 0x8000e000u) r.end = PV2_KERNEL_PATCH_LO;
        if (r.end > r.start) kernel_free[kernel_free_count++] = r;
    }
    uint32_t tables_end = PV2_KERNEL_TABLES + cnf_tcb * 0xc0u + cnf_event * 0x1cu;
    uint32_t lo = ((tables_end + 63u) & ~63u) + 0x80u;
    if (cnf_tcb < 0x100u && cnf_event < 0x400u && lo + 256u <= 0x80010000u) {
        kernel_free[kernel_free_count].start = lo; kernel_free[kernel_free_count++].end = 0x80010000u;
    }
#ifdef PV2_TEST_CUE
    for (uint32_t i = 0; i < kernel_free_count; ++i) { hex_message("KFREE ", kernel_free[i].start); hex_message("  TO ", kernel_free[i].end); }
#endif
    /* The EXE's own kernel-RAM accesses (lui 0x8000/0xa000 + load/store). */
    const uint32_t *w = (const uint32_t *)(uintptr_t)t->data;
    for (uint32_t i = 0, words = t->size / 4u; i < words; ++i) {
        uint32_t hi16 = w[i] & 0xffffu, rt = (w[i] >> 16) & 31u;
        if ((w[i] >> 26) != 0x0f || (hi16 != 0x8000u && hi16 != 0xa000u)) continue;
        for (uint32_t j = i + 1; j < words && j <= i + 5; ++j) {
            uint32_t op = w[j] >> 26, base = (w[j] >> 21) & 31u;
            if (op >= 0x20 && op <= 0x2e && base == rt) {
                uint32_t a = 0x80000000u + (uint32_t)(int32_t)(int16_t)(w[j] & 0xffffu);
                drop_overlap(a - 64u, a + 64u);
                break;
            }
            if (((w[j] >> 16) & 31u) == rt && op != 0 && !(op >= 0x28 && op <= 0x2e)) break;
        }
    }
    /* C(08h) SysInitMemory(addr, size): the game (re)creates the kernel heap
     * there and the BIOS allocates from it at run time (B(00h)
     * alloc_kernel_memory: Metal Gear Solid, 0xA000E800 + 0x1000). The
     * address is only an argument, never a load/store base, so the scan above
     * misses it. Stubs: t2 = 0xC0, jr t2, t1 = 8 (delay slot). Constant
     * arguments of every caller are excluded; a caller whose arguments do not
     * resolve excludes the whole upper kernel area (fail closed). */
    for (uint32_t i = 1, words = t->size / 4u; i + 1u < words; ++i) {
        if (w[i] != 0x01400008u) continue;                                  /* jr $t2 */
        if (w[i + 1] != 0x35290008u && w[i + 1] != 0x24090008u) continue;   /* t1 = 8 */
        uint32_t first = 0, found = 0;
        for (uint32_t k = 1; k <= 3 && k <= i; ++k)
            if (w[i - k] == 0x354a00c0u || w[i - k] == 0x240a00c0u) { found = 1; first = i - k; }
        if (!found) continue;
        if (first && w[first - 1] == 0x01405024u) --first;                 /* and t2,t2,zero */
        uint32_t stub = t->base + 4u * first;
        for (uint32_t j = 0; j < words; ++j) {
            if ((w[j] >> 26) != 3u || (((w[j] & 0x03ffffffu) << 2) | 0x80000000u) != stub) continue;
            uint32_t hi = 0, lo = 0, size = 0, have_hi = 0, have_lo = 0;
            uint32_t stop = j >= 6u ? j - 6u : 0u;
            for (uint32_t k = j + 1u;; --k) {   /* delay slot, then up to 6 back */
                uint32_t x = w[k];
                if ((x & 0xffff0000u) == 0x3c040000u && !have_hi) { hi = x & 0xffffu; have_hi = 1; }   /* lui a0 */
                else if ((x & 0xffff0000u) == 0x34840000u && !have_lo) { lo = x & 0xffffu; have_lo = 1; }  /* ori a0 */
                else if ((x & 0xffff0000u) == 0x24840000u && !have_lo)                                       /* addiu a0 */
                    { lo = (uint32_t)(int32_t)(int16_t)(x & 0xffffu); have_lo = 1; }
                else if (((x & 0xffff0000u) == 0x24050000u || (x & 0xffff0000u) == 0x34050000u) && !size)  /* a1 */
                    size = x & 0xffffu;
                if (k == stop) break;
            }
            uint32_t a = (hi << 16) + lo;
            if (have_hi && size && (hi == 0x8000u || hi == 0xa000u)) {
                a = 0x80000000u | (a & 0x1fffffffu);
                cut_exact(a, a + size);
            } else {
                drop_overlap(PV2_KERNEL_TABLES, 0x80010000u);
            }
        }
    }
    if (t->module && boot_kfree_known) {
        struct pv2_range in[sizeof kernel_free / sizeof kernel_free[0]];
        uint32_t n = 0;
        for (uint32_t i = 0; i < kernel_free_count; ++i)
            for (uint32_t j = 0; j < boot_kfree_count && n < sizeof in / sizeof in[0]; ++j) {
                uint32_t lo = kernel_free[i].start > boot_kfree[j].start ? kernel_free[i].start : boot_kfree[j].start;
                uint32_t hi = kernel_free[i].end < boot_kfree[j].end ? kernel_free[i].end : boot_kfree[j].end;
                if (hi > lo) { in[n].start = lo; in[n].end = hi; ++n; }
            }
        for (uint32_t i = 0; i < n; ++i) kernel_free[i] = in[i];
        kernel_free_count = n;
    }
    /* Still untouched at launch (whatever loaded the launcher may use some).
     * Started by the MMCE Suite, the kernel was restored from ROM and nothing
     * stays resident there: contents are leftovers of the BIOS CD driver's
     * buffers (real drive activity), so the check is skipped. */
    uint32_t total = 0;
    for (uint32_t i = 0; i < kernel_free_count; ++i) {
        for (uint32_t a = kernel_free[i].start; a < kernel_free[i].end && !launched_by_suite; a += 4)
            if (*(volatile uint32_t *)(uintptr_t)a) {
#ifdef PV2_TEST_CUE
                hex_message("KERNEL RANGE IN USE AT ", a);
#endif
                kernel_free[i].start = kernel_free[i].end; break;
            }
        total += kernel_free[i].end - kernel_free[i].start;
    }
    for (uint32_t i = 0; i < kernel_free_count; ++i)
        if (kernel_free[i].start <= PV2_KI_BASE && kernel_free[i].end >= 0x80010000u) kernel_cell = 1;
#ifndef PV2_TEST_NO_CELL_CUT
    if (kernel_cell) { cut_exact(PV2_CELL & ~15u, PV2_CELL + 8u); total -= 16u; }
#endif
    /* The ranges are free only without the BIOS CD driver; the game removes
     * it in libcd's CdInit, which is replaced: remove it now, before any of
     * the resident lands there (its interrupt handler and buffers would
     * otherwise stay live under the resident). */
    if (t->module) { hex_message("MODULE KERNEL RAM, BYTES ", total); return; }
    static int cd_removed;
    if (total && !cd_removed) { bios_a0(0x72, 0, 0, 0); cd_removed = 1; }
    hex_message("KERNEL RAM RECLAIMED, BYTES ", total);
    kernel_bytes = total;
}
static void high_window(struct pv2_target *t) {
    struct pv2_stack_window w;
    enum pv2_stack_window_status status = pv2_stack_window(t->data, t->base, t->size, t->entry, t->module, &w);
    t->win = (struct pv2_range){w.start, w.end};
    if (status == PV2_STACK_WINDOW_UNKNOWN_CRT0) {
        if (!t->module) message("NO STACK WINDOW: CRT0 NOT RECOGNISED");
    } else if (status == PV2_STACK_WINDOW_NO_RESERVE) {
        if (!t->module) { hex_message("NO STACK WINDOW: HEAP END ", w.heap_end); hex_message("  SP ", w.sp); }
    } else if (status == PV2_STACK_WINDOW_GAME_REFERENCE) {
        hex_message("HIGH WINDOW USED BY THE GAME ", w.reference);
    }
}
#define PV2_REDIRECTS 16u
struct pv2_redirect_entry { uint32_t lba, count, pack_offset, config_off, session_off, flags, name_hash, hi_addr, hi_size; };
static struct { uint32_t count; struct pv2_redirect_entry e[PV2_REDIRECTS]; } redirect;
/* Text ranges of every packed module: a resident that replaces BIOS LoadExec
 * must not sit where the module it loads is written. */
static struct pv2_range module_text[PV2_REDIRECTS], module_seg[PV2_REDIRECTS][MODULE_SEGS];
/* Bit k set: the module's text names module k in a "cdrom:" string, i.e. it
 * may LoadExec it. 0xffff: unknown (treated as every module). */
static uint16_t module_targets[PV2_REDIRECTS];
static uint32_t module_text_count;
/* ---- shared boot resident ----
 * A module whose resident does not fit its own dead libcd code needs kernel
 * RAM or the high window, which only the LoadExec replacement installs
 * (redirect flags 2): a game that loads it with CdRead had its reads refused
 * (RayStorm). Such a module instead calls the boot EXE's resident, placed in
 * reclaimed kernel RAM that no module addresses and in the boot's dead libcd
 * code outside every module's memory (module_forbid): each libcd call goes
 * through a trampoline in the module's own
 * dead libcd code, which stores the module's libetc ResetCallback (the
 * resident's only per-image value; its CdInit clears the callbacks) and jumps
 * to the boot hook. The trampolines depend on the boot placement, so they are
 * written into the pack after it, on every launch where they differ. A boot
 * placement that cannot hold the shared resident repacks without sharing. */
#define SHARE_NAMES 40u
struct shared_module { uint32_t block, file_off, reset_cb; uint8_t idle, count, names[SHARE_NAMES], pad[2]; };
static struct shared_module shared[PV2_REDIRECTS], share_tmp;   /* index: redirect entry */
static uint32_t shared_count;
/* Kernel RAM free for every analysed module (intersection). */
static struct pv2_range share_kfree[PV2_KERNEL_RANGES_MAX + 1 + 4];
static uint32_t share_kfree_count, share_kfree_known;
#ifdef PV2_NO_SHARE   /* A/B test builds: never share the boot resident */
static int share_off = 1;
#else
static int share_off;   /* set after a failed shared placement: repack without sharing */
#endif
/* RAM each analysed module may write besides kernel RAM, [start, end): from
 * its text (or the lowest address below it that its code builds or accesses)
 * to the top of RAM, where a Psy-Q start-up puts its BSS, heap and stack.
 * Unrecognised start-up: all of RAM. The shared resident may also use the boot
 * EXE's dead libcd code outside every one of these (Granstream Saga: modules
 * load above the boot EXE and return to it). */
static struct pv2_range module_forbid[PV2_REDIRECTS];
static struct pv2_range share_window;   /* the boot's stack window: never shared */
/* Entry-install stubs (payload PV2_REDIRECT_STUB): redirect entry -> module
 * index, whether every analysed module leaves the cell free, and the entry
 * being patched (its resident's image id is entry + 1). */
#define REDIRECT_STUB 4u
#define LOADER_BOOT 0x100u
#define LOADER_BOOT_RELAXED 0x200u   /* only the installer clear of the module (payload) */
static uint8_t entry_module[PV2_REDIRECTS];
static uint32_t cell_modules = 1;
static uint32_t rcut(struct pv2_range *r, uint32_t n, uint32_t cap, uint32_t lo, uint32_t hi) {
    for (uint32_t i = 0, m = n; i < m; ++i) {
        if (hi <= r[i].start || lo >= r[i].end) continue;
        if (lo > r[i].start && hi < r[i].end && n < cap) { r[n].start = hi; r[n].end = r[i].end; ++n; r[i].end = lo; }
        else if (lo > r[i].start) r[i].end = lo;
        else r[i].start = hi < r[i].end ? hi : r[i].end;
    }
    return n;
}
static struct pv2_range stub_boot;   /* the boot's text: stub modules loaded over it are not its to serve */
static int boot_may_serve(uint32_t i) {
    const struct pv2_range *m = &module_text[entry_module[i]];
    return (redirect.e[i].flags & REDIRECT_STUB) && (m->end <= stub_boot.start || m->start >= stub_boot.end);
}
/* Boot placement for chain loaders: only clear of the stub modules' texts
 * (they are read while it runs); the installer closure also of their segments. */
static uint32_t stub_text_reserve(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    (void)ctx;
    for (uint32_t i = 0; i < redirect.count && i < PV2_REDIRECTS; ++i)
        if (boot_may_serve(i))
            n = rcut(r, n, cap, module_text[entry_module[i]].start, module_text[entry_module[i]].end);
    return n;
}
static int ki_boot, boot_strict;   /* boot placement keeps the kernel installer's RAM free; strict attempt */
static uint32_t (*boot_live)(void *, struct pv2_range *, uint32_t, uint32_t);
/* Placements kept out of the kernel installer's RAM. */
static uint32_t ki_reserve(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    (void)ctx;
    return rcut(r, n, cap, PV2_KI_BASE, 0x80010000u);
}
/* Boot placement that may serve stub modules: clear of their texts and segments. */
static uint32_t stub_reserve(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    (void)ctx;
    for (uint32_t i = 0; i < redirect.count && i < PV2_REDIRECTS; ++i) {
        if (!boot_may_serve(i)) continue;
        uint32_t m = entry_module[i];
        n = rcut(r, n, cap, module_text[m].start, module_text[m].end);
        for (uint32_t k = 0; k < MODULE_SEGS; ++k)
            if (module_seg[m][k].end > module_seg[m][k].start) n = rcut(r, n, cap, module_seg[m][k].start, module_seg[m][k].end);
    }
    return n;
}
/* Boot attempts with stub modules: the caller's own reservation, the kernel
 * installer's RAM, and the stub modules (texts and segments, or texts only). */
static uint32_t boot_reserve(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    if (boot_live) n = boot_live(ctx, r, n, cap);
    n = ki_reserve(ctx, r, n, cap);
    return boot_strict ? stub_reserve(ctx, r, n, cap) : stub_text_reserve(ctx, r, n, cap);
}
static const char SHARE_FAILED[] = "SHARED RESIDENT DOES NOT FIT";
/* a := a intersected with b (at most cap pieces). */
static uint32_t range_and(struct pv2_range *a, uint32_t an, const struct pv2_range *b, uint32_t bn, uint32_t cap) {
    struct pv2_range out[PV2_KERNEL_RANGES_MAX + 1 + 4];
    uint32_t n = 0;
    if (cap > sizeof out / sizeof out[0]) cap = sizeof out / sizeof out[0];
    for (uint32_t i = 0; i < an; ++i)
        for (uint32_t j = 0; j < bn && n < cap; ++j) {
            uint32_t lo = a[i].start > b[j].start ? a[i].start : b[j].start;
            uint32_t hi = a[i].end < b[j].end ? a[i].end : b[j].end;
            if (hi > lo) { out[n].start = lo; out[n].end = hi; ++n; }
        }
    for (uint32_t i = 0; i < n; ++i) a[i] = out[i];
    return n;
}
#define LOAD_EXEC_SITES 16u
static uint32_t load_exec_sites[LOAD_EXEC_SITES];
static uint8_t load_exec_fn[LOAD_EXEC_SITES];
#ifdef PV2_TEST_RETURN_EXEC
static uint32_t module_irq_entry;

static unsigned exec_fixup_mask(const struct pv2_redirect_entry *e, uint32_t start, uint32_t size) {
    unsigned mask = 0;
    if (size >= PV2_EXEC_CONFIG_BYTES && e->config_off - start <= size - PV2_EXEC_CONFIG_BYTES) mask |= 1;
    if (size >= PV2_EXEC_SESSION_BYTES && e->session_off - start <= size - PV2_EXEC_SESSION_BYTES) mask |= 2;
    return mask;
}

/* Read and validate the cold pack metadata before the boot payload is placed. */
static int read_exec_manifest(struct pv2_exec_manifest *m) {
    const struct pv2_redirect_entry *e = &redirect.e[0];
    struct file f = {g.bus, g.slot, (uint8_t)g.pack_fd};
    uint32_t pack_size;
    if (module_text_count != 1 || g.pack_fd == 0xff || e->pack_offset || !e->count ||
        e->count > 1024u || e->hi_size < sizeof m->segments || file_size(&f, &pack_size) ||
        read_file(&f, 16u, &m->descriptor, sizeof m->descriptor)) return -1;
    const pv2_exec_descriptor *d = &m->descriptor;
    if (!pv2_exec_shape(d) || d->text_addr != module_text[0].start ||
        d->text_addr + d->text_size != module_text[0].end ||
        (d->text_size + 2047u) / 2048u + 1u != e->count) return -1;

    pv2_exec_descriptor original;
    struct extent source = {e->lba, e->count * 2048u};
    if (iso_read(&disc, source, 16u, &original, sizeof original)) return -1;
    for (uint32_t b = 0; b < sizeof original; ++b)
        if (((const uint8_t *)&original)[b] != ((const uint8_t *)d)[b]) return -1;

    uint32_t blob = 2048u + d->text_size;
    if (blob > pack_size || e->hi_size > pack_size - blob ||
        read_file(&f, blob, m->segments, sizeof m->segments)) return -1;
    const uint32_t *s = m->segments;
    if (!s[0] || s[0] >= MODULE_SEGS || (s[16] & 3u)) return -1;
    if (((e->config_off | e->session_off) & 3u) ||
        (e->config_off < e->session_off + PV2_EXEC_SESSION_BYTES &&
         e->session_off < e->config_off + PV2_EXEC_CONFIG_BYTES)) return -1;
    uint32_t used = sizeof m->segments;
    unsigned fixups = exec_fixup_mask(e, 2048u, d->text_size);
    int irq_known = s[16] >= d->text_addr && s[16] - d->text_addr < d->text_size;
    for (uint32_t i = 0; i < s[0]; ++i) {
        uint32_t start = s[1u + i * 2u], size = s[2u + i * 2u];
        if (start < K_STAGE_LO || start >= 0x80010000u || (start & 3u) || !size ||
            size > 0x80010000u - start || size > e->hi_size - used ||
            start != module_seg[0][i].start || start + size != module_seg[0][i].end) return -1;
        irq_known |= s[16] >= start && s[16] - start < size;
        fixups |= exec_fixup_mask(e, blob + used, size);
        used += size;
    }
    for (uint32_t i = s[0]; i < MODULE_SEGS; ++i)
        if (module_seg[0][i].end > module_seg[0][i].start) return -1;
    return used == e->hi_size && irq_known && fixups == 3 ? 0 : -1;
}
#endif

/* J/JAL sites calling the Psy-Q BIOS stub: li t2,0xa0; jr t2; li t1,fn.
 * A0h:51h (LoadExec) also collects A0h:71h (_96_init) to patch together.
 * A0h:43h (Exec) looks only for returning calls and requires the complete set. */
static uint32_t find_exec_sites(const struct pv2_target *t, uint8_t function) {
    const uint32_t *w = (const uint32_t *)(uintptr_t)t->data;
    uint32_t words = t->size / 4u, count = 0, primary = 0;
    for (uint32_t i = 0; i + 2 < words; ++i) {
        uint32_t selector = w[i + 2];
        if (w[i] != 0x240a00a0u || w[i + 1] != 0x01400008u ||
            (selector != (0x24090000u | function) && !(function == 0x51u && selector == 0x24090071u)))
            continue;
        uint32_t stub = t->base + 4u * i;
        for (uint32_t k = 0; k < words; ++k) {
            uint32_t op = w[k] >> 26, pc = t->base + 4u * k;
            if ((op != 3u && !(op == 2u && function == 0x51u)) ||
                (((pc + 4u) & 0xf0000000u) | ((w[k] & 0x03ffffffu) << 2)) != stub) continue;
            int dead = 0;
            for (uint32_t r = 0; r < layout.range_count; ++r)
                if (pc >= layout.ranges[r].start && pc < layout.ranges[r].end) dead = 1;
            if (dead) continue;
            if (count >= LOAD_EXEC_SITES) {
                if (function == 0x43u) return 0;
                continue;
            }
            load_exec_fn[count] = (uint8_t)selector;
            load_exec_sites[count++] = pc;
            if ((uint8_t)selector == function) ++primary;
        }
    }
    return primary ? count : 0;
}
static uint32_t module_hash[PV2_REDIRECTS];
/* Modules named by "cdrom:..." strings in an image (normalised and hashed
 * like pv2_load_exec). A name built at run time is not seen here. */
static uint16_t named_modules(const struct pv2_target *t) {
    uint16_t mask = 0; uint8_t found = 0; /* found: some "cdrom:" string at all */
    for (uint32_t i = 0; i + 6 < t->size; ++i) {
        const uint8_t *p = t->data + i;
        if ((p[0] | 32) != 'c' || (p[1] | 32) != 'd' || (p[2] | 32) != 'r' || (p[3] | 32) != 'o' ||
            (p[4] | 32) != 'm' || p[5] != ':')
            continue;
        found = 1;
        uint32_t j = i + 6, h = 2166136261u;
        while (j < t->size && (t->data[j] == '\\' || t->data[j] == '/')) ++j;
        for (; j < t->size && t->data[j] && t->data[j] != ';' && j < i + 70; ++j) {
            uint8_t c = t->data[j];
            if (c == '/') c = '\\';
            if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32);
            h = (h ^ c) * 16777619u;
        }
        for (uint32_t m = 0; m < module_text_count; ++m) if (module_hash[m] == h) mask |= (uint16_t)(1u << m);
    }
    (void)found;
    return mask ? mask : 0xffffu; /* nothing recognised: assume any module */
}
/* Ranges minus what a resident with LoadExec must keep clear of: the text
 * and high span of every module it may load, and the high span of every
 * already placed module that may load it. */
static uint32_t avoid_modules(const struct pv2_target *t, uint16_t targets, struct pv2_range *r, uint32_t n, uint32_t cap) {
    for (uint32_t m = 0; m < module_text_count; ++m) {
      if ((int)m == t->index) continue;
      int loads = (targets >> m) & 1, loaded_by = t->index >= 0 && ((module_targets[m] >> t->index) & 1);
      for (uint32_t pass = 0; pass <= MODULE_SEGS; ++pass) {
        struct pv2_range a = pass ? module_seg[m][pass - 1u] : module_text[m];
        if (!(loads || (pass && loaded_by)) || a.start >= a.end) continue;
        for (uint32_t i = 0; i < n; ++i) {
            if (a.end <= r[i].start || a.start >= r[i].end) continue;
            if (a.start > r[i].start && a.end < r[i].end) {
                if (n >= cap) { r[i].end = a.start; continue; }
                r[n].start = a.end; r[n].end = r[i].end; ++n;
                r[i].end = a.start;
            } else if (a.start > r[i].start) r[i].end = a.start;
            else r[i].start = a.end < r[i].end ? a.end : r[i].end;
        }
      }
    }
    return n;
}
struct resident_context { const struct pv2_target *target; uint16_t modules; };

static uint32_t resident_exclude_modules(void *ctx, struct pv2_range *ranges, uint32_t count, uint32_t cap) {
    const struct resident_context *c = ctx;
    return avoid_modules(c->target, c->modules, ranges, count, cap);
}

#ifdef PV2_TEST_RESERVE_MODULES
/* Exercise the returning-module layout before enabling module activation. */
static uint32_t resident_reserve_modules(void *ctx, struct pv2_range *ranges, uint32_t count, uint32_t cap) {
    const struct resident_context *c = ctx;
    return avoid_modules(c->target, 0xffffu, ranges, count, cap);
}
#endif
#ifdef PV2_TEST_RETURN_EXEC
/* Returning Exec with a swap file: the boot resident runs while the game's
 * CdRead loads the module's text (clear of every module text); only the
 * handoff (keep_root closure) must also stay clear of the module's segments,
 * the rest of the resident under them is swapped out and back. */
static uint32_t resident_reserve_texts(void *ctx, struct pv2_range *ranges, uint32_t count, uint32_t cap) {
    (void)ctx;
    for (uint32_t m = 0; m < module_text_count; ++m)
        count = rcut(ranges, count, cap, module_text[m].start, module_text[m].end);
    return count;
}
/* Swap area: the last bytes of GAME.PV2 (appended when the pack is built, so
 * a cached pack has it too; the card allows only 4 open handles). Its size
 * is the module's segment blob rounded up to whole sectors; the handoff
 * writes only there, through the pack handle opened read/write. */
static uint32_t swap_bytes(const struct pv2_redirect_entry *e) { return (e->hi_size + 2047u) & ~2047u; }
static int open_swap(struct pv2_exec_manifest *m) {
    const struct pv2_redirect_entry *e = &redirect.e[0];
    struct file f = {g.bus, g.slot, (uint8_t)g.pack_fd};
    uint32_t size = 0, need = swap_bytes(e), used = 0;
    for (uint32_t k = 0; k < m->segments[0]; ++k) used += m->segments[2u + 2u * k];
    if (file_size(&f, &size) || size < need || size - need < 2048u + m->descriptor.text_size + e->hi_size ||
        used > need) return -1;
    m->swap_off = size - need;
    hex_message("SWAP AREA IN PACK AT ", m->swap_off);
    return 0;
}
#endif

static void resident_notice(void *ctx, enum pv2_resident_notice notice) {
    const struct resident_context *c = ctx;
    switch (notice) {
    case PV2_RESIDENT_DROP_UNCALLED: message("NO ROOM FOR UNCALLED LIBCD HOOKS"); break;
    case PV2_RESIDENT_DROP_IDLE: message("NO ROOM FOR VSYNC IDLE POLL"); break;
    case PV2_RESIDENT_TRY_WINDOW:
        message(c->target->module ? "MODULE RESIDENT NEEDS THE STACK WINDOW" : "RESIDENT NEEDS THE STACK WINDOW");
        break;
    case PV2_RESIDENT_DROP_LOAD_EXEC: message("LOADEXEC NOT HOOKED: NO ROOM OUTSIDE MODULES"); break;
    }
}

#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PLACEMENT)
static void log_placement_inputs(const struct pv2_resident_request *r) {
    placement_hex("PV2 VARIANT ", (uint32_t)(r->payload - pv2_payloads));
    placement_hex("PV2 MODULES ", module_text_count);
    placement_hex("PV2 EVENT ", cnf_event);
    placement_hex("PV2 TCB ", cnf_tcb);
    placement_hex("PV2 STACK ", cnf_stack);
    placement_hex("PV2 WINDOW START ", r->window.start);
    placement_hex("PV2 WINDOW END ", r->window.end);
    placement_hex("PV2 MODE ", r->mode);
    placement_hex("PV2 FLAGS ", (r->use_idle != 0) | ((r->load_exec != 0) << 1) | ((r->allow_window != 0) << 2));
    placement_hex("PV2 SCRATCH BYTES ", r->scratch_bytes);
    uint32_t kernel_count = 0;
    for (uint32_t i = 0; i < r->kernel_count; ++i) {
        if (r->kernel[i].start >= r->kernel[i].end) continue;
        placement_hex("PV2 KERNEL START ", r->kernel[i].start);
        placement_hex("PV2 KERNEL END ", r->kernel[i].end);
        ++kernel_count;
    }
    placement_hex("PV2 KERNEL COUNT ", kernel_count);
    placement_hex("PV2 INPUT END ", 0);
}

static void log_placement_result(const struct pv2_resident_request *r, const struct pv2_resident_result *p, int rc) {
    placement_hex("PV2 PLACE RESULT ", (uint32_t)rc);
    placement_hex("PV2 PLACE FLAGS ", (p->in_libcd != 0) | ((p->use_idle != 0) << 1) | ((p->load_exec != 0) << 2));
    placement_hex("PV2 NEEDED BYTES ", p->need_bytes);
    placement_hex("PV2 SCRATCH AT ", p->scratch);
    if (!rc) for (uint32_t i = 0; i < r->payload->chunk_count; ++i) {
        if (!needed[i]) continue;
        placement_hex("PV2 CHUNK ", i);
        placement_hex("PV2 CHUNK AT ", chunk_addr[i]);
    }
    placement_hex("PV2 PLACE END ", 0);
}
#endif

static uint32_t redirect_table_off[PV2_REDIRECTS]; /* file offset of each module's table copy */

static uint8_t *at_target(void *ctx, uint32_t a) {
    struct pv2_target *t = ctx;
    if (t->hi_data && a >= K_STAGE_LO && a < 0x80010000u) return t->hi_data + HI_STAGE + (a - K_STAGE_LO);
    if (t->hi_data && a >= t->win.start && a < t->win.end) return t->hi_data + (a - t->win.start);
    /* boot EXE: only its text may be staged elsewhere (pv2_boot_header_parse) */
    if (!t->module && (a < t->base || a - t->base >= t->size)) return (uint8_t *)(uintptr_t)a;
    return t->data + (a - t->base);
}
/* Pack file offset of a guest address in a module (text, then high span). */
/* 0 = absent (the chunk is not part of this module's resident: a module
 * that needs no redirect step has no table to fill in). */
static uint32_t module_file_off(const struct pv2_target *t, uint32_t a) {
    if (!a) return 0;
    uint32_t off = 2048u + t->size + SEG_HEADER;
    for (uint32_t k = 0; k < t->seg_count; ++k) {
        if (a >= t->seg[k].start && a < t->seg[k].end) return off + (a - t->seg[k].start);
        off += t->seg[k].end - t->seg[k].start;
    }
    return 2048u + (a - t->base);
}
static void tput32(struct pv2_target *t, uint32_t a, uint32_t v) { *(volatile uint32_t *)(uintptr_t)at_target(t, a) = v; }

/* ---- shared boot resident: module side ----
 * Trampoline k (7 words) for name names[k], then the idle trampoline (2 words):
 *   lui t0,hi(cb); addiu t0,t0,lo(cb); lui t1,hi(&reset_callback); sw t0,lo(..)(t1)
 *   lui t1,hi(&mmce_game_gp); j hook; sw gp,lo(..)(t1)
 *   j idle_thunk; nop     (no thunk: jr ra; lw v0,16(sp), the replaced pair itself)
 * The caller's image thus sets the resident's per-image values on every call:
 * its libetc ResetCallback (CdInit) and its gp (the stream variant calls game
 * callbacks from the VBlank worker with it). The boot EXE gets the same
 * trampolines (in the resident's extra block), so a module that returns to it
 * (Exec overlay: Bushido Blade 2's movie player) does not leave its values.
 * Written as placeholders here (jr ra; move v0,zero / the replaced pair) and
 * filled in after the boot placement (share_fixup). t0/t1 are caller-saved at
 * every call site and libcd entry; the idle trampoline keeps every register
 * and ra (the thunk reads the caller's code at ra). */
#define SHARE_SLOT 28u
static uint32_t share_slot(const struct shared_module *s, uint16_t name) {
    for (uint32_t k = 0; k < s->count; ++k) if (s->names[k] == name) return k;
    return 0xffffffffu;
}
static const char *share_module(struct pv2_target *t, const struct pv2_idle_site *idle, uint32_t reset_cb) {
    struct shared_module *s = &share_tmp;
    const uint32_t n = resident_hooks.name_count;
    if (n > SHARE_NAMES) return "SHARED: TOO MANY LIBCD NAMES";
    for (uint32_t k = 0; k < n; ++k) {
        if (resident_hooks.names[k] >= 256u) return "SHARED: LIBCD NAME OUT OF RANGE";
        s->names[k] = (uint8_t)resident_hooks.names[k];
    }
    s->count = (uint8_t)n; s->idle = idle != 0; s->reset_cb = reset_cb; s->file_off = 0;
    const uint32_t bytes = SHARE_SLOT * n + (idle ? 8u : 0u);
    /* Room: dead libcd code inside the text, minus the libcd entry veneers. */
    enum { CAP = PV2_LAYOUT_MAX_RANGES + PV2_RESIDENT_ENTRY_MAX };
    struct pv2_range r[CAP];
    uint32_t rn = 0, block = 0;
    for (uint32_t i = 0; i < layout.range_count; ++i) {
        uint32_t lo = (layout.ranges[i].start + 3u) & ~3u, hi = layout.ranges[i].end & ~3u;
        if (lo < t->base) lo = t->base;
        if (hi > t->base + t->size) hi = t->base + t->size;
        if (hi > lo) { r[rn].start = lo; r[rn].end = hi; ++rn; }
    }
    for (uint32_t e = 0; e < resident_hooks.entry_count; ++e) {
        uint32_t lo = resident_hooks.entries[e], hi = lo + 8u;
        for (uint32_t i = 0, m = rn; i < m; ++i) {
            if (hi <= r[i].start || lo >= r[i].end) continue;
            if (lo > r[i].start && hi < r[i].end && rn < CAP) { r[rn].start = hi; r[rn].end = r[i].end; ++rn; r[i].end = lo; }
            else if (lo > r[i].start) r[i].end = lo;
            else r[i].start = hi < r[i].end ? hi : r[i].end;
        }
    }
    for (uint32_t i = 0; i < rn && !block; ++i)
        if (r[i].end - r[i].start >= bytes) block = r[i].start;
    if (!block) return "SHARED: NO ROOM FOR TRAMPOLINES";
    s->block = block;
    patch_image words = {t->base, t->size / 4u, (const uint32_t *)(uintptr_t)t->data, 1};
    plan.count = 0;
    plan.required_dependencies = plan.resolved_dependencies = 1;
    plan.jump_base = block; plan.jump_words = bytes / 4u;
    for (uint32_t i = 0; i < layout.call_count; ++i) {
        uint32_t k = share_slot(s, layout.calls[i].name);
        if (k == 0xffffffffu || plan.count >= PATCH_PLAN_MAX_ENTRIES) return "SHARED: HOOK TABLE INCONSISTENT";
        patch_entry *e = &plan.entries[plan.count++];
        e->address = layout.calls[i].pc; e->expected = *(const uint32_t *)(uintptr_t)at_target(t, layout.calls[i].pc);
        e->replacement = block + SHARE_SLOT * k; e->binding_origin = layout.calls[i].pc; e->dependencies = 1;
        e->kind = PATCH_RETARGET;
    }
    if (idle) {
        if (plan.count >= PATCH_PLAN_MAX_ENTRIES) return "SHARED: HOOK TABLE INCONSISTENT";
        patch_entry *e = &plan.entries[plan.count++];
        e->address = idle->hook; e->expected = *(const uint32_t *)(uintptr_t)at_target(t, idle->hook);
        e->replacement = block + SHARE_SLOT * n; e->binding_origin = idle->hook; e->dependencies = 1; e->kind = PATCH_JAL;
    }
    patch_result pr = patch_plan_validate(&words, &plan, 0);
    if (pr != PATCH_OK) { hex_message("SHARED PLAN REJECTED ", pr); return "SHARED: PLAN VALIDATION FAILED"; }
    for (uint32_t i = 0; i < plan.count; ++i)
        if (plan.entries[i].address + 8u > block && plan.entries[i].address < block + bytes)
            return "SHARED: CALL SITE INSIDE TRAMPOLINES";
    for (uint32_t e = 0; e < resident_hooks.entry_count; ++e)
        if (share_slot(s, resident_hooks.entry_names[e]) == 0xffffffffu) return "SHARED: HOOK TABLE INCONSISTENT";
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t a = block + SHARE_SLOT * k;
        tput32(t, a, 0x03e00008u); tput32(t, a + 4u, 0x00001021u);   /* jr ra; move v0,zero */
        for (uint32_t b = 8u; b < SHARE_SLOT; b += 4u) tput32(t, a + b, 0);
    }
    if (idle) { tput32(t, block + SHARE_SLOT * n, 0x03e00008u); tput32(t, block + SHARE_SLOT * n + 4u, 0x8fa20010u); }
    for (uint32_t i = 0; i < plan.count; ++i) tput32(t, plan.entries[i].address, patch_plan_word(&plan.entries[i]));
    /* original libcd entries (indirect callers, overlays): to the trampolines */
    for (uint32_t e = 0; e < resident_hooks.entry_count; ++e) {
        uint32_t k = share_slot(s, resident_hooks.entry_names[e]), a = resident_hooks.entries[e];
        tput32(t, a, 0x08000000u | (((block + SHARE_SLOT * k) >> 2) & 0x03ffffffu)); tput32(t, a + 4u, 0);
    }
    t->shared = 1;
    hex_message("MODULE USES THE BOOT RESIDENT, CALLS ", layout.call_count);
    return 0;
}

/* Lowest RAM address in [0x80010000, below) a module's code builds (lui +
 * addiu/ori/load/store, or a bare lui): KSEG0/KSEG1 constants, and KUSEG ones
 * only in a KUSEG-linked module (elsewhere 0x0001xxxx is a plain number). */
static uint32_t module_low_ref(const struct pv2_target *t, uint32_t below) {
    const uint32_t *w = (const uint32_t *)(uintptr_t)t->data;
    uint32_t words = t->size / 4u, found = 0;
    for (uint32_t i = 0; i < words; ++i) {
        if ((w[i] >> 26) != 0x0fu) continue;
        uint32_t rt = (w[i] >> 16) & 31u, hi = (w[i] & 0xffffu) << 16, a = hi;
        if (!((hi >= 0x80000000u && hi < 0x80200000u) || (hi >= 0xa0000000u && hi < 0xa0200000u) ||
              (module_kuseg && hi < 0x00200000u))) continue;
        for (uint32_t j = i + 1u; j < words && j <= i + 6u; ++j) {
            uint32_t x = w[j], op = x >> 26, rs = (x >> 21) & 31u;
            if (rs == rt && (op == 0x09u || (op >= 0x20u && op <= 0x2eu))) { a = hi + (uint32_t)(int32_t)(int16_t)(x & 0xffffu); break; }
            if (rs == rt && op == 0x0du) { a = hi | (x & 0xffffu); break; }
        }
        a = 0x80000000u | (a & 0x1fffffffu);
        if (a >= 0x80010000u && a < below && (!found || a < found)) found = a;
    }
    return found;
}

/* ---- shared boot resident: boot side ---- */
/* Kernel RAM, plus the boot's dead libcd code outside every module's memory;
 * never the stack window. */
static uint32_t share_reserve(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    (void)ctx;
    for (uint32_t i = 0; i < n; ++i) {
        if (r[i].start < 0x80010000u) { if (r[i].end > 0x80010000u) r[i].end = 0x80010000u; continue; }
        if (r[i].start == share_window.start && r[i].end == share_window.end) { r[i].start = r[i].end; continue; }
        for (uint32_t m = 0; m < module_text_count; ++m) {
            uint32_t lo = module_forbid[m].start, hi = module_forbid[m].end;
            if (hi <= r[i].start || lo >= r[i].end) continue;
            if (lo > r[i].start && hi < r[i].end && n < cap) { r[n].start = hi; r[n].end = r[i].end; ++n; r[i].end = lo; }
            else if (lo > r[i].start) r[i].end = lo;
            else r[i].start = hi < r[i].end ? hi : r[i].end;
        }
    }
    return n;
}
static int write_all(uint8_t fd, const uint8_t *data, uint32_t bytes);
/* Trampoline words: in the boot EXE re-read buffer (free once the EXE is verified). */
#define share_words ((uint32_t *)(uintptr_t)reread)
_Static_assert((SHARE_NAMES * (SHARE_SLOT / 4u) + 2u) * 4u <= sizeof reread, "share_words");
#define share_check ((uint32_t *)(uintptr_t)(reread + 2048u))   /* 64 words after share_words */
/* Trampoline words of one image for this placement into share_words; the
 * word count, or 0 if a hook is not placed. */
static uint32_t share_build(const struct pv2_payload *payload, const struct shared_module *s, uint32_t thunk) {
    uint32_t rc = pv2_payload_address(&payload->reset_callback, needed, chunk_addr);
    uint32_t gp = pv2_payload_address(&payload->game_gp, needed, chunk_addr), n = 0, cb = s->reset_cb;
    for (uint32_t k = 0; k < s->count; ++k) {
        uint32_t hook = 0;
        for (uint32_t h = 0; h < payload->hook_count && !hook; ++h)
            if (payload->hooks[h].name == s->names[k]) hook = pv2_payload_address(&payload->hooks[h].ref, needed, chunk_addr);
        if (!hook) return 0;
        share_words[n++] = rc ? 0x3c080000u | ((cb + 0x8000u) >> 16) : 0;   /* lui t0 */
        share_words[n++] = rc ? 0x25080000u | (cb & 0xffffu) : 0;           /* addiu t0,t0 */
        share_words[n++] = rc ? 0x3c090000u | ((rc + 0x8000u) >> 16) : 0;   /* lui t1 */
        share_words[n++] = rc ? 0xad280000u | (rc & 0xffffu) : 0;           /* sw t0,(t1) */
        share_words[n++] = gp ? 0x3c090000u | ((gp + 0x8000u) >> 16) : 0;   /* lui t1 */
        share_words[n++] = 0x08000000u | ((hook >> 2) & 0x03ffffffu);       /* j hook */
        share_words[n++] = gp ? 0xad3c0000u | (gp & 0xffffu) : 0;           /* sw gp,(t1) */
    }
    if (s->idle) {
        share_words[n++] = thunk ? 0x08000000u | ((thunk >> 2) & 0x03ffffffu) : 0x03e00008u;
        share_words[n++] = thunk ? 0 : 0x8fa20010u;
    }
    return n;
}
/* Fill every shared module's trampolines in the pack for this boot placement:
 * written only where they differ, then read back. */
static const char *share_fixup(const struct pv2_payload *payload, uint32_t thunk) {
    uint8_t wfd = 0xff, result = 0xff;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < redirect.count && i < PV2_REDIRECTS; ++i) {
            const struct shared_module *s = &shared[i];
            if (!s->count) continue;
            uint32_t n = share_build(payload, s, thunk);
            if (!n) return "SHARED HOOK NOT PLACED";
            struct file pf = {g.bus, g.slot, pass == 0 && wfd != 0xff ? wfd : (uint8_t)g.pack_fd};
            uint32_t same = 1;
            for (uint32_t at = 0; at < n && same; at += 64u) {
                uint32_t part = n - at < 64u ? n - at : 64u;
                if (read_file(&pf, s->file_off + 4u * at, share_check, 4u * part)) return "PACK READ FAILED (SHARED)";
                for (uint32_t w = 0; w < part; ++w) if (share_check[w] != share_words[at + w]) same = 0;
            }
            if (same) continue;
            if (pass) return "PACK TRAMPOLINE WRITE NOT VERIFIED";
            if (wfd == 0xff) {
                if (close_file(&pf)) return "PACK CLOSE FAILED";
                g.pack_fd = 0xff;
                if (open_blob("PV2P", MMCE_FS_BLOB_UPDATE, &wfd))
                    return "PACK OPEN FOR WRITE FAILED";
            }
            uint64_t pos;
            if (mmce_fs_seek_file(g.bus, g.slot, wfd, s->file_off, 0, &pos, &result) || result || pos != s->file_off ||
                write_all(wfd, (const uint8_t *)share_words, 4u * n))
                return "PACK TRAMPOLINE WRITE FAILED";
        }
        if (wfd == 0xff) break;
        if (pass == 0) {
            uint8_t fd = 0;
            if (mmce_fs_close_file(g.bus, g.slot, wfd, &result) || result) return "PACK CLOSE FAILED";
            if (open_blob("PV2P", PACK_OPEN, &fd)) return "PACK OPEN FAILED";
            g.pack_fd = fd;
            message("SHARED TRAMPOLINES WRITTEN");
        }
    }
    return 0;
}

/* Analyse, place, install and configure one image. For the boot EXE the call
 * retargets are left in `plan` for the guarded commit; for modules they are
 * applied to the scratch copy. Returns NULL or a refusal reason. */
/* patch_target's result for an image that passes the layout check but calls
 * no libcd function: a refusal for the boot EXE, while a module (a stage
 * overlay using the boot EXE's code, Jumping Flash!) needs no patch and is
 * served unchanged. Its calls into the boot EXE's replaced libcd functions
 * land on their entry jumps; own CD hardware access fails the layout check. */
static const char no_libcd_calls[] = "NO LIBCD CALLS";
/* Launcher-only mode bit (payload functions ignore it): retry of a target
 * whose resident did not fit with the subchannel table. */
enum { MODE_NO_SUBQ = 0x4000 };
static const char *patch_target(struct pv2_target *t, int mode) {
    const int mode_in = mode;
    pv2_image text = {t->data, t->size, t->base};
    const struct pv2_payload *full = &pv2_payloads[PV2_PAYLOAD_VARIANTS - 1], *payload = 0;
    uint8_t hooked[PV2_LIBCD_NAMES] = {0};
    pv2_libcd_detect(&text, &detect_ws, &detected);
    if (detected.status != PV2_LIBCD_OK) return "LIBCD DETECTION WORKSPACE EXHAUSTED";
    pv2_libcd_layout_kuseg(t->index < 0 ? boot_kuseg : module_kuseg);
    for (unsigned i = 0; i < full->hook_count; ++i) hooked[full->hooks[i].name] = 1;
    pv2_libcd_layout(&text, &detect_ws, &detected, hooked, &layout_ws, &layout);
    if (layout.status != PV2_LAYOUT_OK) {
        hex_message("LAYOUT REFUSAL ", layout.status);
        if (layout.detail_name < PV2_LIBCD_NAMES) message(pv2_libcd_name_text[layout.detail_name]);
        return "UNSUPPORTED LIBCD USE";
    }
    if (!layout.call_count) return no_libcd_calls;
    /* libetc ResetCallback for our CdInit (payload v2_sdk.c): the first
     * direct call in libcd's CD_initintr (else CD_init) that leaves libcd.
     * Read now: that code is dead and the resident overwrites it. */
    uint32_t reset_cb = 0;
    {
        static const uint16_t from[2] = {PV2_LIBCD_CD_initintr, PV2_LIBCD_CD_init};
        for (unsigned f = 0; f < 2 && !reset_cb; ++f) {
            uint32_t a = detected.count[from[f]] == 1 ? detected.address[from[f]] : 0;
            for (uint32_t k = 0; a && k < 16; ++k) {
                uint32_t pc = a + 4u * k, w;
                if (pc < t->base || pc + 4u > t->base + t->size) break;
                w = *(const uint32_t *)(uintptr_t)at_target(t, pc);
                if (w >> 26 != 3u) continue;
                uint32_t target = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2), inside = 0;
                for (uint32_t r = 0; r < layout.range_count; ++r)   /* not replaced libcd code */
                    if (target >= layout.ranges[r].start && target < layout.ranges[r].end) inside = 1;
                if (!inside) reset_cb = target;
                break;
            }
        }
        if (!reset_cb) message("NO LIBETC RESETCALLBACK FOUND FOR CDINIT");
    }

    payload = pv2_resident_hooks(pv2_payloads, PV2_PAYLOAD_VARIANTS, &layout, &detected, &resident_hooks);
    if (!payload) return "HOOK TABLE INCONSISTENT";
    high_window(t);
    kernel_ranges(t);
    if (t->module && t->index >= 0) {   /* the RAM this module may write (module_forbid) */
        struct pv2_crt0 c;
        uint32_t lo = t->base;
        if (pv2_crt0_analyse(t->data, t->base, t->size, t->entry, &c) || kuseg_fold(c.heap_base) < t->base) {
            /* no Psy-Q start-up: all of RAM, unless it runs as a subroutine
             * overlay of its loader (memory from the loader's heap) */
            const uint32_t *w = (const uint32_t *)(uintptr_t)(t->data + (t->entry - t->base));
            int overlay = t->entry >= t->base && t->entry + 16u <= t->base + t->size && !(t->entry & 3u) &&
                          (w[0] >> 16) == 0x3c1cu && (w[1] >> 16) == 0x279cu && (w[2] >> 26) == 2u && !w[3];
            if (!overlay) lo = 0x80010000u;
        }
        uint32_t below = lo > 0x80010000u ? module_low_ref(t, lo) : 0;
        if (below) lo = below & ~3u;
        module_forbid[t->index].start = lo; module_forbid[t->index].end = 0x80200000u;
    }
    if (t->module) cell_modules &= (uint32_t)kernel_cell;
    if (t->module) {   /* every module that may run must leave a shared resident alone */
        if (!share_kfree_known) {
            for (uint32_t i = 0; i < kernel_free_count; ++i) share_kfree[i] = kernel_free[i];
            share_kfree_count = kernel_free_count; share_kfree_known = 1;
        } else {
            share_kfree_count = range_and(share_kfree, share_kfree_count, kernel_free, kernel_free_count,
                                          sizeof share_kfree / sizeof share_kfree[0]);
        }
    }
    /* Module resident in kernel RAM: the boot EXE must leave it free too
     * (BIOS CD driver removed, no own accesses). */
    if (!t->module)
        for (uint32_t m = 0; m < module_text_count; ++m)
            for (uint32_t k = 0; k < MODULE_SEGS; ++k) {
                struct pv2_range a = module_seg[m][k];
                if (a.start >= a.end || a.start >= 0x80010000u) continue;
                uint32_t ok = 0;
                for (uint32_t i = 0; i < kernel_free_count; ++i)
                    if (a.start >= kernel_free[i].start && a.end <= kernel_free[i].end) ok = 1;
                if (!ok) {
                    hex_message("MODULE KERNEL PIECE ", a.start); hex_message("  END ", a.end);
                    if (boot_kfree_known) return REPACK;
                    for (uint32_t i = 0; i < kernel_free_count; ++i) boot_kfree[i] = kernel_free[i];
                    boot_kfree_count = kernel_free_count; boot_kfree_known = 1;
                    return REPACK;
                }
            }
    /* Shared boot resident: the hooks of every shared module too, wholly in
     * kernel RAM free for the boot EXE and every module, clear of the
     * kernel pieces of LoadExec-only modules. */
    const int sharing = !t->module && shared_count;
    int share_idle = 0;
    if (sharing) {
        for (uint32_t v = (uint32_t)(payload - pv2_payloads);; ++v) {
            int all = 1;
            for (uint32_t i = 0; i < redirect.count && i < PV2_REDIRECTS && all; ++i)
                for (uint32_t k = 0; k < shared[i].count && all; ++k) {
                    uint32_t h;
                    for (h = 0; h < payload->hook_count && payload->hooks[h].name != shared[i].names[k]; ++h) { }
                    if (h == payload->hook_count) all = 0;
                }
            if (all) break;
            if (v + 1u >= PV2_PAYLOAD_VARIANTS) return SHARE_FAILED;
            payload = pv2_resident_hooks(&pv2_payloads[v + 1u], 1, &layout, &detected, &resident_hooks);
            if (!payload) return SHARE_FAILED;
        }
        /* module names join the called names (never dropped as uncalled) */
        uint16_t merged[PV2_LAYOUT_MAX_CALLS];
        uint32_t m = 0;
        for (uint32_t k = 0; k < resident_hooks.called_count; ++k) merged[m++] = resident_hooks.names[k];
        for (uint32_t i = 0; i < redirect.count && i < PV2_REDIRECTS; ++i) {
            share_idle |= shared[i].idle;
            for (uint32_t k = 0; k < shared[i].count; ++k) {
                uint32_t j;
                for (j = 0; j < m && merged[j] != shared[i].names[k]; ++j) { }
                if (j == m) { if (m == PV2_LAYOUT_MAX_CALLS) return SHARE_FAILED; merged[m++] = shared[i].names[k]; }
            }
        }
        uint32_t called = m;
        for (uint32_t k = resident_hooks.called_count; k < resident_hooks.name_count; ++k) {
            uint32_t j;
            for (j = 0; j < m && merged[j] != resident_hooks.names[k]; ++j) { }
            if (j == m) { if (m == PV2_LAYOUT_MAX_CALLS) return SHARE_FAILED; merged[m++] = resident_hooks.names[k]; }
        }
        for (uint32_t k = 0; k < m; ++k) resident_hooks.names[k] = merged[k];
        resident_hooks.name_count = m; resident_hooks.called_count = called;
        kernel_free_count = share_kfree_known ? range_and(kernel_free, kernel_free_count, share_kfree, share_kfree_count,
                                                          sizeof kernel_free / sizeof kernel_free[0]) : 0;
        for (uint32_t i = 0; i < module_text_count; ++i)
            for (uint32_t k = 0; k < MODULE_SEGS; ++k)
                if (module_seg[i][k].end > module_seg[i][k].start) cut_exact(module_seg[i][k].start, module_seg[i][k].end);
        uint32_t room = 0;
        for (uint32_t i = 0; i < kernel_free_count; ++i) room += kernel_free[i].end - kernel_free[i].start;
        hex_message("SHARED RESIDENT: MODULES ", shared_count);
        hex_message("  KERNEL RAM FOR IT, BYTES ", room);
        for (uint32_t i = 0; i < module_text_count; ++i)
            if (module_forbid[i].end) { hex_message("  MODULE MEMORY FROM ", module_forbid[i].start); }
    }
    if (t->win.end) hex_message("HIGH WINDOW (STACK RESERVE) ", t->win.start);
#ifdef PV2_TEST_RESERVE_MODULES
    if (!t->module && module_text_count) {
        uint32_t sites = find_exec_sites(t, 0x43u);
        for (uint32_t i = 0; i < sites; ++i) hex_message("BIOS EXEC CALL AT ", load_exec_sites[i]);
    }
#endif
    uint32_t le_sites = (mode & PV2_NEED_REDIRECT) && module_text_count ? find_exec_sites(t, 0x51u) : 0;
#ifdef PV2_TEST_RETURN_EXEC
    uint32_t returning_sites = 0;
    struct pv2_exec_manifest exec_manifest;
    if (!t->module && redirect.count == 1 && redirect.e[0].flags == PV2_REDIRECT_RETURNING) {
        if (!le_sites && (mode & PV2_NEED_REDIRECT) && payload->returning_exec.chunk < payload->chunk_count &&
            !read_exec_manifest(&exec_manifest) && !open_swap(&exec_manifest))
            returning_sites = find_exec_sites(t, 0x43u);
        if (returning_sites) mode |= PV2_NEED_RETURN_EXEC;
        else {
            message("RETURNING EXEC METADATA OR CALL SITES REFUSED");
            redirect.e[0].flags = 2;
        }
    }
#endif
    uint16_t targets = named_modules(t);
    if (t->index >= 0) module_targets[t->index] = targets;
    /* Stream variant (CdReady / CdGetSector / ready callbacks): sectors come
     * from the raw image so 2340/2328-byte modes carry real headers: in disc
     * mode from the data track's own file. Its sector buffer is the extra
     * block placed with the resident. */
    /* IRQ_STACK: the VBlank worker's stack, game callbacks included. Deepest
     * use measured in Redux 2026-12-05: NFS III 720, Primal Rage 428, PO'ed /
     * Discworld 368 bytes (was 1536; 256 bytes mattered for Spyro YotD). */
    enum { STREAM_BUFFER = 2352u, IRQ_STACK = 1280u };
    int stream = payload->stream_config.chunk != 0xffffu;
    if (stream) {
        if (g.disc_mode && g.data_fd != 0xff) mode &= ~PV2_NEED_DISC;
        else if (g.disc_mode) message("STREAM: NO RAW DATA FILE, 2048-BYTE SECTORS ONLY");
        mode |= PV2_NEED_STREAM;
        if (!t->module) boot_stream = 1;
    }
    if (g.disc_mode && disc_subq_count && !(mode & MODE_NO_SUBQ) &&
        payload->subq_find.chunk < payload->chunk_count) mode |= PV2_NEED_SUBQ;
    uint32_t scratch_bytes = stream ? STREAM_BUFFER + IRQ_STACK : 0, scratch = 0;
    /* Sharing: the boot's own trampolines (its names) lead the extra block. */
    static struct shared_module boot_sm;
    uint32_t tramp_bytes = 0, tramp_at = 0;
    /* Only if the boot can run again after a module: some module that runs
     * leaves its text alone (Bushido Blade 2's movie overlay). A boot every
     * module loads over (Real Bout Fatal Fury) keeps the room (its idle poll). */
    int boot_returns = 0;
    for (uint32_t m = 0; sharing && m < module_text_count; ++m)
        if (module_forbid[m].end && (module_text[m].end <= t->base || module_text[m].start >= t->base + t->size))
            boot_returns = 1;
    if (sharing && boot_returns) {
        boot_sm.count = 0; boot_sm.idle = 0; boot_sm.reset_cb = reset_cb;
        for (uint32_t i = 0; i < layout.call_count + resident_hooks.entry_count; ++i) {
            uint16_t nm = i < layout.call_count ? layout.calls[i].name : resident_hooks.entry_names[i - layout.call_count];
            if (share_slot(&boot_sm, nm) != 0xffffffffu) continue;
            if (boot_sm.count >= SHARE_NAMES || nm >= 256u) return SHARE_FAILED;
            boot_sm.names[boot_sm.count++] = (uint8_t)nm;
        }
        tramp_bytes = SHARE_SLOT * boot_sm.count;
    }
    /* VSync wait idle pumping: optional, dropped first if it does not fit. */
    struct pv2_idle_site idle = {0, 0, 0};
    int idle_found = pv2_find_vsync_idle(t->data, t->base, t->size, &idle), use_idle = idle_found == 1;
#ifdef PV2_NO_IDLE
    use_idle = 0;
#endif
    if (idle_found < 0) message("VSYNC WAIT AMBIGUOUS - NO IDLE POLL");
    /* Module: 28 bytes at the end of a dead libcd range for an entry-install
     * stub (used only if its resident ends up needing segments). */
    t->stub_at = 0;
    for (uint32_t i = 0; t->module && i < layout.range_count && !t->stub_at; ++i) {
        uint32_t end = layout.ranges[i].end & ~3u, at = end - 28u, clash = 0;
        if (end < layout.ranges[i].start + 28u || at < t->base || end > t->base + t->size) continue;
        for (uint32_t e = 0; e < resident_hooks.entry_count; ++e)
            if (resident_hooks.entries[e] < end && resident_hooks.entries[e] + 8u > at) clash = 1;
        if (t->entry < end && t->entry + 8u > at) clash = 1;
        if (!clash) { t->stub_at = at; layout.ranges[i].end = at; }
    }
    _Static_assert(PV2_RESIDENT_RANGE_CAP == PV2_LAYOUT_MAX_RANGES + PV2_KERNEL_RANGES_MAX +
                   (1 + MODULE_SEGS) * PV2_REDIRECTS + 2 + PV2_RESIDENT_ENTRY_MAX, "resident placement range capacity");
    struct resident_context context = {t, targets};
    struct pv2_resident_request request = {
        .payload = payload, .layout = &layout, .names = resident_hooks.names,
        .name_count = resident_hooks.name_count, .called_count = resident_hooks.called_count,
        .entries = resident_hooks.entries, .entry_count = resident_hooks.entry_count,
        .kernel = kernel_free, .kernel_count = kernel_free_count,
        .window = t->win, .mode = mode, .use_idle = use_idle || share_idle, .load_exec = le_sites != 0,
        .allow_window = !t->module || t->hi_data, .scratch_bytes = scratch_bytes + tramp_bytes,
        .exclude_modules = resident_exclude_modules, .notify = resident_notice, .context = &context
    };
#ifdef PV2_TEST_RESERVE_MODULES
    if (!t->module && module_text_count) {
        request.reserve_live = resident_reserve_modules;
#ifdef PV2_TEST_RETURN_EXEC
        if (returning_sites) {
            request.reserve_live = resident_reserve_texts;
            request.keep_root = &payload->returning_exec;
            request.exclude_keep = resident_reserve_modules;
            message("RETURNING EXEC: HANDOFF CLEAR OF THE MODULE, REST SWAPPED");
        } else
#endif
        message("RESERVING MODULE MEMORY FOR BOOT PLACEMENT");
    }
#endif
    if (sharing) { request.reserve_live = share_reserve; share_window = t->win; }
    struct pv2_resident_result placement;
#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PLACEMENT)
    if (!t->module) log_placement_inputs(&request);
#endif
    int placed;
    int stubs = 0;
    if (!t->module) { ki_boot = 0; stub_boot.start = t->base; stub_boot.end = t->base + t->size; }
    for (uint32_t i = 0; !t->module && i < redirect.count && i < PV2_REDIRECTS; ++i)
        if (redirect.e[i].flags & REDIRECT_STUB) stubs = 1;
    placed = pv2_resident_place(&request, needed, chunk_addr, &placement);
    if (!placed && stubs && kernel_cell && cell_modules) {
        /* Stub modules: the boot resident keeps the kernel installer's RAM free
         * (the launcher writes it), clear of the stub modules' texts and
         * segments if possible (they may return to it), else of their texts
         * (chain loaders); only if that drops nothing more than the plain
         * placement (idle poll, LoadExec hook). */
        int idle0 = placement.use_idle, le0 = placement.load_exec;
        uint32_t (*live)(void *, struct pv2_range *, uint32_t, uint32_t) = request.reserve_live;
        boot_live = live; request.reserve_live = boot_reserve;
        boot_strict = 0;   /* clear of the stub modules' texts; the installer traps their return */
        placed = pv2_resident_place(&request, needed, chunk_addr, &placement);
        if (!placed && placement.use_idle == idle0 && placement.load_exec == le0) ki_boot = 1;
        request.reserve_live = live;
        if (!ki_boot) placed = pv2_resident_place(&request, needed, chunk_addr, &placement);
        else message("RESIDENT CLEAR OF STUB MODULE TEXTS");
    }
#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PLACEMENT)
    if (!t->module) log_placement_result(&request, &placement, placed);
#endif
    if (placed == -1) return "HOOK TABLE INCONSISTENT";
    if (placed && sharing) {
        hex_message("SHARED RESIDENT BYTES NEEDED ", placement.need_bytes + scratch_bytes + tramp_bytes);
        hex_message("  VARIANT ", (uint32_t)(payload - pv2_payloads));
        for (uint32_t i = 0; i < kernel_free_count; ++i)
            if (kernel_free[i].end > kernel_free[i].start) { hex_message("  KERNEL ", kernel_free[i].start); hex_message("    TO ", kernel_free[i].end); }
        return SHARE_FAILED;
    }
    /* A module whose resident needs room outside its own text (or finds none)
     * calls the boot resident instead, when sharing is on. Only without the
     * stream variant: that resident (~26 KB with its buffers) never fits in
     * reclaimed kernel RAM (~20 KB), so trying would only cost a repack. */
    /* A stream resident never fits in kernel RAM alone: share it only while
     * every analysed module leaves RAM below its text alone (boot libcd room). */
    uint32_t low = 0x80200000u;
    for (uint32_t m = 0; m < module_text_count; ++m)
        if (module_forbid[m].end && module_forbid[m].start < low) low = module_forbid[m].start;
    /* ... and only while it can still fit: no earlier module keeps segments of
     * its own (they take kernel RAM: NHL 98), and without boot libcd room the
     * common kernel RAM holds at least this module's resident (Namco Museum 3). */
    uint32_t rival = 0, kroom = 0;
    for (uint32_t i = 0; i + 1u < redirect.count; ++i) rival |= redirect.e[i].flags & 2u;
    for (uint32_t i = 0; i < share_kfree_count; ++i) kroom += share_kfree[i].end - share_kfree[i].start;
    if (t->module && !share_off && (!stream || low > 0x80010000u) && !rival &&
        (low > 0x80010000u || kroom >= placement.need_bytes + scratch_bytes)) {
        int outside = placed != 0;
        for (uint32_t c = 0; !placed && c <= payload->chunk_count; ++c) {
            uint32_t a = c < payload->chunk_count ? chunk_addr[c] : placement.scratch;
            uint32_t size = c < payload->chunk_count ? (needed[c] ? payload->chunks[c].size : 0u) : scratch_bytes;
            if (size && (a < t->base || a + size > t->base + t->size)) outside = 1;
        }
        if (outside) {
            const char *why = share_module(t, use_idle ? &idle : 0, reset_cb);
            if (!why) return 0;
            message(why);
        }
    }
    if (placed) {
        uint32_t lib = 0, ker = 0;
        for (uint32_t i = 0; i < layout.range_count; ++i) lib += layout.ranges[i].end - layout.ranges[i].start;
        for (uint32_t i = 0; i < kernel_free_count; ++i) ker += kernel_free[i].end - kernel_free[i].start;
        hex_message("RESIDENT BYTES NEEDED ", placement.need_bytes + scratch_bytes);
        hex_message("  FREE IN DEAD LIBCD ", lib);
        hex_message("  FREE IN KERNEL RAM ", ker);
        hex_message("  STACK WINDOW ", t->win.end - t->win.start);
        if (mode & PV2_NEED_SUBQ) {   /* the game runs as without an SBI file rather than not at all */
            message("SUBCHANNEL OVERRIDES: NO ROOM, LIBCRYPT CHECKS WILL FAIL");
            return patch_target(t, (mode_in & ~PV2_NEED_SUBQ) | MODE_NO_SUBQ);
        }
        return "NO ROOM FOR RESIDENT";
    }
    /* Module with segments: clear of the kernel installer's RAM (it may then
     * be a stub module, started after a CdRead load), even at the cost of its
     * idle poll and uncalled hooks (NHL Powerplay 98's FRONT.EXE: otherwise no
     * CdRead load of it can start at all); not at the cost of LoadExec. Else
     * it stays LoadExec-only and no stub module can be used on the disc. */
    t->installer = 0;
    if (t->module && kernel_cell && !request.reserve_live) {
        int idle0 = placement.use_idle, le0 = placement.load_exec;
        request.reserve_live = ki_reserve;
        placed = pv2_resident_place(&request, needed, chunk_addr, &placement);
        request.reserve_live = 0;
        (void)idle0;
        if (!placed && placement.load_exec == le0) t->installer = 1;
        else if (pv2_resident_place(&request, needed, chunk_addr, &placement)) {
            if (mode & PV2_NEED_SUBQ) {
                message("SUBCHANNEL OVERRIDES: NO ROOM, LIBCRYPT CHECKS WILL FAIL");
                return patch_target(t, (mode_in & ~PV2_NEED_SUBQ) | MODE_NO_SUBQ);
            }
            return "NO ROOM FOR RESIDENT";
        }
        else placed = 0;
    }
    t->in_libcd = placement.in_libcd;
    use_idle = use_idle && placement.use_idle;   /* the boot's own VSync wait (sharing may need the thunk only) */
    if (!placement.load_exec) le_sites = 0;
    scratch = placement.scratch;
    if (tramp_bytes) { tramp_at = scratch; scratch = scratch_bytes ? scratch + tramp_bytes : 0; }
    /* Which stub modules this boot resident may serve (it keeps running until
     * the game jumps into the module): every placed piece clear of the
     * module's text and segments, and the cell free for every image. */
    for (uint32_t i = 0; !t->module && i < redirect.count && i < PV2_REDIRECTS; ++i) {
        redirect.e[i].flags &= ~(LOADER_BOOT | LOADER_BOOT_RELAXED);
        if (!boot_may_serve(i) || !ki_boot) continue;
        /* every piece clear of the module's text (the module may not return:
         * the kernel installer traps that) */
        int clear = 1;
        uint32_t m = entry_module[i];
        for (uint32_t c = 0; c <= payload->chunk_count && clear; ++c) {
            uint32_t a = c < payload->chunk_count ? chunk_addr[c] : placement.scratch;
            uint32_t size = c < payload->chunk_count ? (needed[c] ? payload->chunks[c].size : 0u) : scratch_bytes + tramp_bytes;
            if (size && a < module_text[m].end && a + size > module_text[m].start) clear = 0;
        }
        if (clear) { redirect.e[i].flags |= LOADER_BOOT; hex_message("BOOT MAY START STUB MODULE, ENTRY ", i); }
    }
    /* Fail closed: no two placed pieces (chunks, extra block) may overlap. */
    for (uint32_t c = 0; c <= payload->chunk_count; ++c) {
        uint32_t a = c < payload->chunk_count ? chunk_addr[c] : scratch;
        uint32_t sa = c < payload->chunk_count ? (needed[c] ? payload->chunks[c].size : 0u) : scratch_bytes;
        for (uint32_t k = c + 1; sa && k <= payload->chunk_count; ++k) {
            uint32_t b = k < payload->chunk_count ? chunk_addr[k] : scratch;
            uint32_t sb = k < payload->chunk_count ? (needed[k] ? payload->chunks[k].size : 0u) : scratch_bytes;
            if (sb && a < b + sb && b < a + sa) {
                hex_message("OVERLAP A ", a); hex_message("  SIZE ", sa); hex_message("  CHUNK ", c);
                hex_message("OVERLAP B ", b); hex_message("  SIZE ", sb); hex_message("  CHUNK ", k);
                return "RESIDENT PLACEMENT OVERLAP";
            }
        }
    }
#if defined(PV2_TEST_CUE) && !defined(PV2_TRACE_PLACEMENT)   /* test builds: every placed piece (serial log) */
    for (uint32_t c = 0; c <= payload->chunk_count; ++c) {
        uint32_t a = c < payload->chunk_count ? chunk_addr[c] : scratch;
        uint32_t sz = c < payload->chunk_count ? (needed[c] ? payload->chunks[c].size : 0u) : scratch_bytes;
        if (sz) { hex_message("PIECE AT ", a); hex_message("  BYTES ", sz); }
    }
#endif
    uint32_t lo = 0xffffffffu, hi = 0;
    for (uint32_t c = 0; c < payload->chunk_count; ++c) {
        if (!needed[c]) continue;
        if (chunk_addr[c] < lo) lo = chunk_addr[c];
        if (chunk_addr[c] + payload->chunks[c].size > hi) hi = chunk_addr[c] + payload->chunks[c].size;
    }
    /* Span of the pieces in the high window (a module stores it in the pack). */
    t->hi_lo = 0xffffffffu; t->hi_hi = 0;
    for (uint32_t c = 0; c <= payload->chunk_count; ++c) {
        uint32_t a = c < payload->chunk_count ? chunk_addr[c] : scratch;
        uint32_t size = c < payload->chunk_count ? (needed[c] ? payload->chunks[c].size : 0u) : scratch_bytes;
        if (!size || a < t->win.start || a >= t->win.end) continue;
        if (a < t->hi_lo) t->hi_lo = a;
        if (a + size > t->hi_hi) t->hi_hi = a + size;
    }
    if (t->hi_hi <= t->hi_lo) t->hi_lo = t->hi_hi = 0;
    if (t->hi_hi) hex_message("RESIDENT IN STACK RESERVE, BYTES ", t->hi_hi - t->hi_lo);
    /* Module: pieces outside its text, one segment per free range used. */
    t->seg_count = 0;
    if (t->module) {
        struct pv2_range in[MODULE_SEGS];
        for (uint32_t c = 0; c <= payload->chunk_count; ++c) {
            uint32_t a = c < payload->chunk_count ? chunk_addr[c] : scratch;
            uint32_t size = c < payload->chunk_count ? (needed[c] ? payload->chunks[c].size : 0u) : scratch_bytes;
            if (!size || (a >= t->base && a + size <= t->base + t->size)) continue;
            struct pv2_range r = {0, 0};
            for (uint32_t i = 0; i < kernel_free_count; ++i)
                if (a >= kernel_free[i].start && a + size <= kernel_free[i].end) r = kernel_free[i];
            if (a >= t->win.start && a + size <= t->win.end) r = t->win;
            if (!r.end) return "RESIDENT PIECE OUTSIDE KNOWN RANGES";
            uint32_t k;
            for (k = 0; k < t->seg_count && in[k].start != r.start; ++k) { }
            if (k == t->seg_count) {
                if (k == MODULE_SEGS) return "TOO MANY RESIDENT SEGMENTS";
                in[k] = r; t->seg[k].start = a; t->seg[k].end = a + size; ++t->seg_count;
            }
            if (a < t->seg[k].start) t->seg[k].start = a;
            if (a + size > t->seg[k].end) t->seg[k].end = a + size;
        }
    }
    patch_image words = {t->base, t->size / 4u, (const uint32_t *)(uintptr_t)t->data, 1};
    plan.count = 0;
    plan.required_dependencies = plan.resolved_dependencies = 1;
    if (tramp_bytes) {
        if (tramp_at < lo) lo = tramp_at;
        if (tramp_at + tramp_bytes > hi) hi = tramp_at + tramp_bytes;
    }
    plan.jump_base = lo; plan.jump_words = (hi - lo + 3u) / 4u;
    for (uint32_t i = 0; i < layout.call_count; ++i) {
        uint32_t target = 0;
        for (uint32_t k = 0; k < payload->hook_count; ++k)
            if (payload->hooks[k].name == layout.calls[i].name)
                target = pv2_payload_address(&payload->hooks[k].ref, needed, chunk_addr);
        if (tramp_bytes && target) target = tramp_at + SHARE_SLOT * share_slot(&boot_sm, layout.calls[i].name);
        if (!target || plan.count >= PATCH_PLAN_MAX_ENTRIES) return "HOOK TABLE INCONSISTENT";
        patch_entry *e = &plan.entries[plan.count++];
        e->address = layout.calls[i].pc; e->expected = *(const uint32_t *)(uintptr_t)at_target(t, layout.calls[i].pc);
        e->replacement = target; e->binding_origin = layout.calls[i].pc; e->dependencies = 1;
        e->kind = PATCH_RETARGET;
    }
    if (le_sites) {
        uint32_t target = pv2_payload_address(&payload->load_exec, needed, chunk_addr);
        uint32_t cd_init = pv2_payload_address(&payload->bios_cd_init, needed, chunk_addr);
        if (!target || !cd_init || plan.count + le_sites > PATCH_PLAN_MAX_ENTRIES) return "HOOK TABLE INCONSISTENT";
        for (uint32_t i = 0; i < le_sites; ++i) {
            patch_entry *e = &plan.entries[plan.count++];
            e->address = load_exec_sites[i]; e->expected = *(const uint32_t *)(uintptr_t)at_target(t, load_exec_sites[i]);
            e->replacement = load_exec_fn[i] == 0x51u ? target : cd_init; e->binding_origin = load_exec_sites[i]; e->dependencies = 1;
            e->kind = PATCH_RETARGET;
        }
        hex_message("BIOS LOADEXEC/CD-INIT CALLS HOOKED ", le_sites);
    }
#ifdef PV2_TEST_RETURN_EXEC
    if (returning_sites) {
        uint32_t target = pv2_payload_address(&payload->returning_exec, needed, chunk_addr);
        if (!target || plan.count + returning_sites > PATCH_PLAN_MAX_ENTRIES) return "RETURNING EXEC HOOK DOES NOT FIT";
        for (uint32_t i = 0; i < returning_sites; ++i) {
            uint32_t pc = load_exec_sites[i];
            struct pv2_range call = {pc, pc + 12u};
            if (avoid_modules(t, 0xffffu, &call, 1, 1) != 1 || call.start != pc || call.end != pc + 12u)
                return "RETURNING EXEC CALL CONFLICTS WITH MODULE";
            patch_entry *e = &plan.entries[plan.count++];
            e->address = pc; e->expected = *(const uint32_t *)(uintptr_t)at_target(t, pc);
            e->replacement = target; e->binding_origin = pc; e->dependencies = 1; e->kind = PATCH_RETARGET;
        }
        hex_message("RETURNING EXEC CALLS HOOKED ", returning_sites);
    }
    if (t->module) module_irq_entry = pv2_payload_address(&payload->irq_entry, needed, chunk_addr);
#endif
    if (use_idle) {
        uint32_t thunk = pv2_payload_address(&payload->idle_thunk, needed, chunk_addr);
        if (!thunk || plan.count >= PATCH_PLAN_MAX_ENTRIES) return "HOOK TABLE INCONSISTENT";
        patch_entry *e = &plan.entries[plan.count++];
        e->address = idle.hook; e->expected = *(const uint32_t *)(uintptr_t)at_target(t, idle.hook);
        e->replacement = thunk; e->binding_origin = idle.hook; e->dependencies = 1; e->kind = PATCH_JAL;
        if (patch_plan_validate(&words, &plan, 0) != PATCH_OK) {
            --plan.count; use_idle = 0; message("VSYNC IDLE POLL REFUSED BY PLAN CHECK");
        }
    }
    t->idle = use_idle;
    if (use_idle) hex_message("VSYNC IDLE POLL HOOKED AT ", idle.hook);
    patch_result pr = patch_plan_validate(&words, &plan, 0);
    if (pr != PATCH_OK) { hex_message("PLAN REJECTED ", pr); return "PLAN VALIDATION FAILED"; }
    for (uint32_t i = 0; i < plan.count; ++i) {
        uint32_t a = plan.entries[i].address;
        for (uint32_t c = 0; c < payload->chunk_count; ++c)
            if (needed[c] && a + 4u > chunk_addr[c] && a < chunk_addr[c] + payload->chunks[c].size)
                return "CALL SITE INSIDE RESIDENT RANGE";
        if (scratch && a + 4u > scratch && a < scratch + scratch_bytes) return "CALL SITE INSIDE RESIDENT RANGE";
        if (tramp_bytes && a + 4u > tramp_at && a < tramp_at + tramp_bytes) return "CALL SITE INSIDE RESIDENT RANGE";
    }
    if (sharing) {
        const char *why = share_fixup(payload, placement.use_idle ? pv2_payload_address(&payload->idle_thunk, needed, chunk_addr) : 0);
        if (why) return why;
        if (tramp_bytes) {
            uint32_t n = share_build(payload, &boot_sm, 0);
            if (!n || 4u * n != tramp_bytes) return SHARE_FAILED;
            for (uint32_t w = 0; w < n; ++w) tput32(t, tramp_at + 4u * w, share_words[w]);
        }
        boot_shared = 1;
    }
    struct file pf = {payload_bus, payload_slot, 0}; uint8_t pres = 0xff;
    if (!payload_bus || mmce_fs_open_file(payload_bus, payload_slot, 0, payload_name, &pf.fd, &pres) || pres)
        return "PV2PAYLD.BIN OPEN FAILED";
    int rel = pv2_payload_install(payload, needed, chunk_addr, at_target, t, fetch_payload, &pf);
    if (close_file(&pf) && !rel) rel = -8;
    if (rel) { hex_message("RELOCATION ERROR ", (uint32_t)-rel); return "PAYLOAD RELOCATION FAILED"; }
#ifdef PV2_TEST_RETURN_EXEC
    if (returning_sites) {
        uint32_t at = pv2_payload_address(&payload->exec_manifest, needed, chunk_addr);
        if (!at) return "RETURNING EXEC MANIFEST NOT PLACED";
        uint8_t *to = at_target(t, at);
        for (uint32_t i = 0; i < sizeof exec_manifest; ++i) to[i] = ((const uint8_t *)&exec_manifest)[i];
    }
#endif
    for (uint32_t e = 0; e < resident_hooks.entry_count; ++e) {
        uint32_t target = 0;
        for (uint32_t k = 0; k < payload->hook_count && !target; ++k)
            if (payload->hooks[k].name == resident_hooks.entry_names[e]) target = pv2_payload_address(&payload->hooks[k].ref, needed, chunk_addr);
        if (tramp_bytes && target) target = tramp_at + SHARE_SLOT * share_slot(&boot_sm, resident_hooks.entry_names[e]);
        if (target && ((resident_hooks.entries[e] + 4u) & 0xf0000000u) == (target & 0xf0000000u)) {
            tput32(t, resident_hooks.entries[e], 0x08000000u | ((target >> 2) & 0x03ffffffu)); tput32(t, resident_hooks.entries[e] + 4u, 0);
        } else {
            tput32(t, resident_hooks.entries[e], 0x03e00008u); tput32(t, resident_hooks.entries[e] + 4u, 0x00001021u);   /* jr ra; move v0,zero */
        }
    }
    if (resident_hooks.entry_count) hex_message("LIBCD ENTRY JUMPS ", resident_hooks.entry_count);
    if (stream) {
        uint32_t sc = pv2_payload_address(&payload->stream_config, needed, chunk_addr);
        uint32_t irq = pv2_payload_address(&payload->vblank, needed, chunk_addr);
        if (!sc || !scratch || !irq) return "PAYLOAD STREAM CONFIG MISSING";
        tput32(t, sc + 4, scratch); tput32(t, sc + 8, STREAM_BUFFER);    /* buffer, capacity */
        /* CdRead2_95 (1995-era CdRead2, replaced) installs the game's kept
         * stream library callbacks: refuse a game that calls it without them. */
        {
            uint32_t drc = detected.count[PV2_LIBCD_data_ready_callback] == 1 ? detected.address[PV2_LIBCD_data_ready_callback] : 0;
            uint32_t sti = detected.count[PV2_LIBCD_StCdInterrupt] == 1 ? detected.address[PV2_LIBCD_StCdInterrupt] : 0;
            for (uint32_t k = 0; k < layout.call_count; ++k)
                if (layout.calls[k].name == PV2_LIBCD_CdRead2_95 && (!drc || !sti)) return "CDREAD2 WITHOUT STREAM LIBRARY";
            tput32(t, sc + 20, drc); tput32(t, sc + 24, sti);   /* st_data_ready, st_interrupt */
        }
        /* VBlank interrupt entry (payload v2_irq.S): its private stack is the
         * rest of the extra block. */
        tput32(t, irq, (scratch + scratch_bytes - 8u) & ~7u);
        /* reclaimed kernel RAM: a VBlank there interrupted the resident, not the BIOS */
        for (uint32_t i = 0, k = 0; i < kernel_free_count && k < 4u; ++i)
            if (kernel_free[i].end > kernel_free[i].start) {
                tput32(t, irq + 8u + 8u * k, kernel_free[i].start); tput32(t, irq + 12u + 8u * k, kernel_free[i].end); ++k;
            }
        if (!t->module) boot_vblank = 1;
    }
    {
        uint32_t rc_at = pv2_payload_address(&payload->reset_callback, needed, chunk_addr);
        if (rc_at) tput32(t, rc_at, reset_cb);
    }
    uint32_t config = pv2_payload_address(&payload->config, needed, chunk_addr);
    uint32_t session = pv2_payload_address(&payload->session, needed, chunk_addr);
    uint32_t impl_at = pv2_payload_address(&payload->read_impl, needed, chunk_addr);
    int sectors_path = (mode & PV2_NEED_DISC) != 0;
    uint32_t step = pv2_payload_address(sectors_path ? &payload->sector_step : &payload->file_step, needed, chunk_addr);
    if (!config || !session || !impl_at || !step) return "PAYLOAD CONFIG MISSING";
    int data_file = g.disc_mode && !sectors_path;
    tput32(t, config, 0x45434d4d); tput32(t, config + 4, g.slot); tput32(t, config + 8, data_file ? g.data_fd : g.fd);
    tput32(t, config + 12, data_file ? g.data_stride : g.stride); tput32(t, config + 16, data_file ? g.data_offset : g.offset);
    tput32(t, session, g.baud); tput32(t, session + 4, selected_ack); tput32(t, session + 8, g.pack_fd);
    t->config_at = config; t->session_at = session; t->redirect_at = 0;
    if (mode & PV2_NEED_REDIRECT) {
        uint32_t rstep = pv2_payload_address(&payload->redirect_step, needed, chunk_addr);
        uint32_t base_at = pv2_payload_address(&payload->base_impl, needed, chunk_addr);
        uint32_t table = pv2_payload_address(&payload->redirect, needed, chunk_addr);
        if (!rstep || !base_at || !table) return "PAYLOAD REDIRECT MISSING";
        tput32(t, impl_at, rstep); tput32(t, base_at, step);
        /* this resident's copy: the stub modules it may serve get flags 0 */
        for (uint32_t w = 0; w < sizeof redirect / 4u; ++w) tput32(t, table + 4u * w, ((uint32_t *)&redirect)[w]);
        for (uint32_t i = 0; !t->module && i < redirect.count; ++i)
            if (redirect.e[i].flags & LOADER_BOOT)
                tput32(t, table + 4u + i * sizeof redirect.e[0] + offsetof(struct pv2_redirect_entry, flags), 0);
        t->redirect_at = table;
    } else {
        tput32(t, impl_at, step);
    }
    uint32_t disc = pv2_payload_address(&payload->disc_config, needed, chunk_addr);
    if (disc) {
        uint32_t sectors = g.length / g.stride, count = 1, data_sectors = sectors;
        for (uint32_t i = 0; i < 99; ++i) tput32(t, disc + 20 + 4 * i, 0);
        if (g.disc_mode) {
            count = disc_tracks;
            for (uint32_t i = 1; i <= disc_tracks && i <= 99; ++i) {
                uint8_t type, unused; uint32_t lba;
                if (pv2_disc_toc(g.bus, g.slot, disc_handle, (uint8_t)i, &type, &unused, &lba)) return "MMCE DISC TOC FAILED";
                tput32(t, disc + 20 + 4 * (i - 1), lba);
                if (i == 2) data_sectors = lba;
            }
            sectors = disc_leadout;
        }
        tput32(t, disc + 0, 0x3144434du); tput32(t, disc + 4, count); tput32(t, disc + 8, sectors);
        tput32(t, disc + 12, data_sectors); tput32(t, disc + 16, boot_region(boot_name));
        tput32(t, disc + 416, scratch); tput32(t, disc + 420, scratch_bytes);
        uint32_t find = (mode & PV2_NEED_SUBQ) ? pv2_payload_address(&payload->subq_find, needed, chunk_addr) : 0;
        tput32(t, disc + 424, disc_subq_first); tput32(t, disc + 428, disc_subq_last);
        tput32(t, disc + 432, find);
        uint32_t n = find ? disc_subq_count : 0;
        if (n && !t->module) hex_message("SUBCHANNEL Q OVERRIDES ", n);
        for (uint32_t b = 0; b < scratch_bytes; b += 4) tput32(t, scratch + b, 0);
    }
    if (!t->module) {
        /* Kernel installer for stub modules (payload/kinstall.c): blob from the
         * payload file, its parameters, then the cell (0: no installer). */
        volatile uint32_t *cell = (volatile uint32_t *)(uintptr_t)PV2_CELL;
        cell[0] = cell[1] = 0;
        if (ki_boot) {
            struct file kf = {payload_bus, payload_slot, 0}; uint8_t kres = 0xff;
            if (mmce_fs_open_file(payload_bus, payload_slot, 0, payload_name, &kf.fd, &kres) || kres ||
                read_file(&kf, PV2_KI_FILE_OFFSET, (void *)(uintptr_t)PV2_KI_BASE, PV2_KI_SIZE) || close_file(&kf))
                return "KERNEL INSTALLER READ FAILED";
            volatile struct pv2_ki_params *kp = (volatile struct pv2_ki_params *)(uintptr_t)PV2_KI_PARAMS;
            kp->slot = g.slot; kp->pack_fd = g.pack_fd;
            for (uint32_t i = 0; i < 4; ++i) kp->vector[i] = *(volatile uint32_t *)(uintptr_t)(0x80000080u + 4u * i);
            for (uint32_t i = 0; i < 5; ++i) kp->config[i] = *(const uint32_t *)(uintptr_t)at_target(t, config + 4u * i);
            for (uint32_t i = 0; i < 4; ++i) kp->session[i] = *(const uint32_t *)(uintptr_t)at_target(t, session + 4u * i);
            for (uint32_t i = 0; i < redirect.count && i < PV2_KI_ENTRIES; ++i)
                if (redirect.e[i].flags & REDIRECT_STUB) {
                    kp->e[i].pack_offset = redirect.e[i].pack_offset;
                    kp->e[i].config_off = redirect.e[i].config_off; kp->e[i].session_off = redirect.e[i].session_off;
                }
            cell[0] = PV2_KI_BASE;
            message("KERNEL INSTALLER FOR STUB MODULES");
        }
    }
    if (t->module)
        for (uint32_t i = 0; i < plan.count; ++i) tput32(t, plan.entries[i].address, patch_plan_word(&plan.entries[i]));
    return 0;
}

static int read_mode(int redirecting) {
    if (!g.disc_mode) return 0;
    return redirecting && g.data_fd != 0xff ? 0 : PV2_NEED_DISC;
}
/* Raw sectors for the stream reader: the image's sector data as a view
 * (SECT: offset 0 is LBA 0). Track 1 must be data and start at LBA 0. */
static void open_data_track(void) {
    uint8_t type = 0, unused, fd = 0xff; uint32_t lba = 1, size = 0;
    g.data_fd = 0xff;
    if (pv2_disc_toc(g.bus, g.slot, disc_handle, 1, &type, &unused, &lba) || lba || !type) return;
    int e = open_blob("SECT", MMCE_FS_BLOB_READ, &fd);
    if (e == 1) { no_blob_views = 1; message("MMCE HAS NO BLOB VIEWS: NO MODULE PACK, NO RAW STREAM"); }
    if (e) return;
    struct file f = {g.bus, g.slot, fd};
    uint32_t stride = 0;
    if (!file_size(&f, &size) && disc_leadout) stride = size / disc_leadout;
    if ((stride != 2048 && stride != 2352) || size % disc_leadout) { (void)close_file(&f); return; }
    g.data_fd = fd; g.data_stride = stride; g.data_offset = stride == 2048 ? 0 : type == 1 ? 16 : 24;
}
/* ---- module pack: every other PS-X EXE on the disc, patched on the PS1 ---- */
#define MODULE_SCRATCH 0x80010000u  /* free until the boot EXE is loaded */
#define MODULE_LIMIT 0x801c0000u
/* The ISO walk runs before any module or the boot EXE is read, so its two
 * sector buffers use the top of the (still free) module scratch area. */
#define dir_buffer ((uint8_t *)(uintptr_t)(MODULE_LIMIT - 4096u))
#define exe_head ((uint8_t *)(uintptr_t)(MODULE_LIMIT - 2048u))
struct module { uint32_t lba, size, hash; };
static struct module modules[PV2_REDIRECTS];
static uint32_t module_count;

static int read_sectors(uint32_t lba, uint32_t bytes, uint8_t *dst) {
    struct extent e = {lba, bytes};
    return iso_read(&disc, e, 0, dst, bytes);
}
/* Bounded breadth walk of the ISO tree collecting PS-X EXE files. */
/* FNV-1a over "DIR\\NAME.EXT" (upper case, no ";1"), as pv2_load_exec. */
static uint32_t hash_name(uint32_t h, const uint8_t *name, uint32_t len) {
    for (uint32_t i = 0; i < len && name[i] != ';'; ++i) {
        uint8_t c = name[i];
        if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32);
        h = (h ^ c) * 16777619u;
    }
    return h;
}
/* A disc copy of the boot EXE (Metal Gear Solid: the same file twice) is
 * the boot program itself, not a module: packing it reserved its resident
 * room twice (kernel RAM for the "module", the boot resident pushed into the
 * unverified high window, overwritten by the game's data). Same size, same
 * first sector and same samples at 1/4, 1/2, 3/4 and the last sector. */
static int boot_copy(uint32_t elba, uint32_t esize, uint32_t boot_lba, uint32_t boot_size) {
    uint8_t *a = (uint8_t *)(uintptr_t)MODULE_SCRATCH, *b = a + 2048;
    uint32_t n = (esize + 2047u) / 2048u;
    if (n != (boot_size + 2047u) / 2048u || !n) return 0;
    uint32_t at[5] = {0, n / 4u, n / 2u, 3u * n / 4u, n - 1u};
    for (uint32_t k = 0; k < 5; ++k) {
        if (read_sectors(elba + at[k], 2048, a) || read_sectors(boot_lba + at[k], 2048, b)) return 0;
        for (uint32_t i = 0; i < 2048; ++i) if (a[i] != b[i]) return 0;
    }
    return 1;
}
/* Directory walk: every file record that may be a module, and a hash of
 * every directory sector read (the key of the GAME.PVI module list cache:
 * the 466 header reads of Need for Speed III took 16 s). */
struct candidate { uint32_t lba, size, hash; };
#define CANDIDATES ((struct candidate *)(uintptr_t)(MODULE_SCRATCH + 8192u))
#define CANDIDATE_MAX 2048u
static uint32_t candidate_count, dir_hash[2];
static void dir_hash_add(uint32_t lba, const uint8_t *p) {
    uint32_t h1 = dir_hash[0], h2 = dir_hash[1];
    h1 = (h1 ^ lba) * 16777619u; h2 ^= lba; h2 *= 0x5bd1e995u; h2 ^= h2 >> 15;
    for (uint32_t i = 0; i < 2048u; i += 4u) {
        uint32_t w = le32(p + i);
        h1 = (h1 ^ w) * 16777619u; h1 ^= h1 >> 13;
        h2 ^= w; h2 *= 0x5bd1e995u; h2 ^= h2 >> 15;
    }
    dir_hash[0] = h1; dir_hash[1] = h2;
}
static void walk_directories(void) {
    static uint32_t queue_lba[32], queue_size[32], queue_hash[32];
    uint32_t head = 0, tail = 0, seen = 0;
    candidate_count = 0; dir_hash[0] = 2166136261u; dir_hash[1] = 0x9747b28cu;
    if (read_sectors(16, 2048, dir_buffer) || dir_buffer[1] != 'C') die("ISO VOLUME DESCRIPTOR READ FAILED");
    queue_lba[tail] = le32(dir_buffer + 156 + 2); queue_size[tail] = le32(dir_buffer + 156 + 10);
    queue_hash[tail++] = 2166136261u;
    while (head < tail && seen < 2048) {
        uint32_t lba = queue_lba[head], size = queue_size[head], prefix = queue_hash[head++];
        for (uint32_t s = 0; s * 2048u < size && s < 64; ++s) {
            if (read_sectors(lba + s, 2048, dir_buffer)) die("ISO DIRECTORY READ FAILED");
            dir_hash_add(lba + s, dir_buffer);
            for (uint32_t pos = 0; pos < 2048 && dir_buffer[pos]; pos += dir_buffer[pos], ++seen) {
                const uint8_t *r = dir_buffer + pos;
                uint32_t elba = le32(r + 2), esize = le32(r + 10);
                if (r[32] == 1 && (r[33] == 0 || r[33] == 1)) continue;
                if (r[25] & 2) {
                    if (tail < 32) {
                        queue_lba[tail] = elba; queue_size[tail] = esize;
                        queue_hash[tail++] = (hash_name(prefix, r + 33, r[32]) ^ '\\') * 16777619u;
                    }
                    continue;
                }
                if (esize < 4096 || candidate_count >= CANDIDATE_MAX) continue;
                CANDIDATES[candidate_count++] = (struct candidate){elba, esize, hash_name(prefix, r + 33, r[32])};
            }
        }
    }
}
/* Header read of every candidate: the PS-X EXE files are the modules. */
/* 1 if disc sector `lba` holds data: inside the disc and not on an audio
 * track (disc mode: device TOC; file mode: inside the single-track image).
 * A directory entry may name CD-DA (Castlevania SotN: /SD/CD1.DA on track 2);
 * such a file cannot be a PS-X EXE and its sectors are not readable as data. */
static int data_sector(uint32_t lba) {
    if (!g.disc_mode) return (uint64_t)lba * disc.stride + disc.offset + 2048u <= disc.image.size;
    if (lba >= disc_leadout) return 0;
    uint8_t type = 1, kind = 0, unused;
    uint32_t start = 0, best = 0;
    for (uint32_t t = 1; t <= disc_tracks && t <= 99; ++t) {
        if (pv2_disc_toc(g.bus, g.slot, disc_handle, (uint8_t)t, &kind, &unused, &start)) return 1;  /* unknown: read it */
        if (start <= lba && start >= best) { best = start; type = kind; }
    }
    return type != 0;
}
static void find_modules(uint32_t boot_lba) {
    uint32_t boot_size = 0;
    module_count = module_text_count = 0;
    if (!read_sectors(boot_lba, 2048, exe_head) && exe_head[0] == 'P' && exe_head[1] == 'S' && exe_head[2] == '-')
        boot_size = 2048u + le32(exe_head + 0x1c);   /* file size as the directory states it (whole sectors) */
    for (uint32_t c = 0; c < candidate_count; ++c) {
        struct candidate k = CANDIDATES[c];
        if (k.lba == boot_lba) continue;
        if (boot_size && boot_copy(k.lba, k.size, boot_lba, boot_size)) {
            hex_message("BOOT EXE COPY, NOT A MODULE, AT LBA ", k.lba);
            continue;
        }
        if (!data_sector(k.lba)) continue;   /* CD-DA or beyond the disc: not a module */
        /* Only PS-X EXE files count toward the module limit. */
        const uint8_t *head = exe_head;
        if (read_sectors(k.lba, 2048, exe_head)) {
            hex_message("FILE HEADER READ FAILED AT LBA ", k.lba);
            die("ISO FILE HEADER READ FAILED");
        }
        if (head[0] != 'P' || head[1] != 'S' || head[2] != '-' ||
            head[3] != 'X' || head[5] != 'E' || head[6] != 'X' || head[7] != 'E')
            continue;
        /* An EXE beyond the limit would be read unpatched from the
         * disc: say so (it is not served from the pack). */
        if (module_count >= PV2_REDIRECTS) { hex_message("MODULE NOT PACKED (LIMIT) AT LBA ", k.lba); continue; }
        modules[module_count].lba = k.lba; modules[module_count].size = k.size;
        modules[module_count].hash = module_hash[module_count] = k.hash;
        module_text[module_count].start = kuseg_fold(le32(head + 0x18));
        module_text[module_count].end = kuseg_fold(le32(head + 0x18)) + le32(head + 0x1c);
        module_text_count = ++module_count;
    }
}
static uint32_t write_fail;   /* error << 16 | result << 8 | written & 0xff of the last failed write */
static int write_all(uint8_t fd, const uint8_t *data, uint32_t bytes) {
    while (bytes) {
        uint32_t n = bytes > 4096 ? 4096 : bytes, written = 0; uint8_t result = 0xff;
        int e = mmce_fs_write_file(g.bus, g.slot, fd, data, n, &written, &result);
        if (e || result || written != n) {
            write_fail = ((uint32_t)(e & 0xffff) << 16) | ((uint32_t)result << 8) | (written & 0xffu);
            return -1;
        }
        data += n; bytes -= n;
    }
    return 0;
}
/* GAME.PVI caches the module list and the redirect table of a finished
 * GAME.PV2. It is reused only when the disc's directory sectors (hash), the
 * boot EXE, the read mode and the launcher build (hash of its code, constant
 * tables and payload) all match; it is truncated before a rebuild and written
 * last. A file that became a PS-X EXE without any directory change would be
 * missed: the record carries size and date. */
/* Lives below the directory buffer, above the module staging limit (the
 * calibration buffers there are done by then): only build_pack uses it. */
struct pv2_pack_index {
    uint32_t magic, build, disc_mode, boot_lba, dir_hash[2], kernel_key;
    uint32_t module_count;
    struct module modules[PV2_REDIRECTS];
    struct pv2_range text[PV2_REDIRECTS], forbid[PV2_REDIRECTS];
    uint32_t table[sizeof redirect / 4u];
    struct pv2_range segs[PV2_REDIRECTS][MODULE_SEGS];   /* module_seg of the cached pack */
    uint32_t share_count, share_kfree_known, share_kfree_count;   /* shared boot resident */
    struct pv2_range share_kfree[sizeof share_kfree / sizeof share_kfree[0]];
    struct shared_module shared[PV2_REDIRECTS];
    uint32_t cell_modules;                      /* every module leaves the install cell free */
    uint8_t entry_module[PV2_REDIRECTS];        /* redirect entry -> module index */
};
#define pack_index (*(struct pv2_pack_index *)(uintptr_t)(MODULE_LIMIT - 8192u))
#define PACK_INDEX_KEY (offsetof(struct pv2_pack_index, module_count))
extern const uint32_t __code_start[], __code_end[];
static uint32_t launcher_build_id(void) {
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < 32; ++i) h = (h ^ payload_sha[i]) * 16777619u;
    for (const uint32_t *w = __code_start; w < __code_end; ++w) { h = (h ^ *w) * 16777619u; h ^= h >> 13; }
    return h;
}
static int load_pack_index(void) {
    uint8_t *buf = dir_buffer; /* free again after the walk */
    _Static_assert(sizeof(struct pv2_pack_index) <= 4096u, "pack index buffer");
    struct file f = {g.bus, g.slot, 0};
    if (open_blob("PV2I", MMCE_FS_BLOB_READ, &f.fd)) return 0;
    int bad = read_file(&f, 0, buf, sizeof pack_index);
    close_file(&f);
    for (uint32_t i = 0; !bad && i < PACK_INDEX_KEY; ++i) if (buf[i] != ((uint8_t *)&pack_index)[i]) bad = 1;
    if (bad) return 0;
    for (uint32_t i = PACK_INDEX_KEY; i < sizeof pack_index; ++i) ((uint8_t *)&pack_index)[i] = buf[i];
    if (pack_index.module_count > PV2_REDIRECTS) return 0;
    for (uint32_t i = 0; i < sizeof redirect; ++i) ((uint8_t *)&redirect)[i] = ((const uint8_t *)pack_index.table)[i];
    if (redirect.count > PV2_REDIRECTS) return 0;
    for (uint32_t i = 0; i < sizeof module_seg; ++i) ((uint8_t *)module_seg)[i] = ((const uint8_t *)pack_index.segs)[i];
    if (pack_index.share_kfree_count > sizeof share_kfree / sizeof share_kfree[0]) return 0;
    cell_modules = pack_index.cell_modules;
    for (uint32_t i = 0; i < PV2_REDIRECTS; ++i) {
        entry_module[i] = pack_index.entry_module[i];
        if (entry_module[i] >= PV2_REDIRECTS) return 0;
    }
    shared_count = pack_index.share_count; share_kfree_known = pack_index.share_kfree_known;
    share_kfree_count = pack_index.share_kfree_count;
    for (uint32_t i = 0; i < share_kfree_count; ++i) share_kfree[i] = pack_index.share_kfree[i];
    for (uint32_t i = 0; i < PV2_REDIRECTS; ++i) {
        shared[i] = pack_index.shared[i];
        if (shared[i].count > SHARE_NAMES) return 0;
    }
    module_count = module_text_count = pack_index.module_count;
    for (uint32_t m = 0; m < module_count; ++m) {
        modules[m] = pack_index.modules[m]; module_hash[m] = modules[m].hash; module_text[m] = pack_index.text[m];
        module_forbid[m] = pack_index.forbid[m];
    }
    return 1;
}
static void write_pack_index(int valid) {
    uint8_t fd = 0, result = 0xff;
    if (open_blob("PV2I", MMCE_FS_BLOB_REPLACE, &fd)) die("PACK INDEX WRITE FAILED");
    if (valid) {
        pack_index.module_count = module_count;
        for (uint32_t m = 0; m < module_count; ++m) { pack_index.modules[m] = modules[m]; pack_index.text[m] = module_text[m]; pack_index.forbid[m] = module_forbid[m]; }
        for (uint32_t w = 0; w < sizeof redirect / 4u; ++w) pack_index.table[w] = ((uint32_t *)&redirect)[w];
        for (uint32_t i = 0; i < sizeof module_seg; ++i) ((uint8_t *)pack_index.segs)[i] = ((const uint8_t *)module_seg)[i];
        pack_index.cell_modules = cell_modules;
        for (uint32_t i = 0; i < PV2_REDIRECTS; ++i) pack_index.entry_module[i] = entry_module[i];
        pack_index.share_count = shared_count; pack_index.share_kfree_known = share_kfree_known;
        pack_index.share_kfree_count = share_kfree_count;
        for (uint32_t i = 0; i < share_kfree_count; ++i) pack_index.share_kfree[i] = share_kfree[i];
        for (uint32_t i = 0; i < PV2_REDIRECTS; ++i) pack_index.shared[i] = shared[i];
        if (write_all(fd, (const uint8_t *)&pack_index, sizeof pack_index)) die("PACK INDEX WRITE FAILED");
    }
    if (mmce_fs_close_file(g.bus, g.slot, fd, &result) || result) die("PACK INDEX WRITE FAILED");
}
static void wput32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
/* Entry "lui gp,hi; addiu gp,gp,lo; j main; nop": no crt0 of its own. */
static int overlay_entry(const uint8_t *buf, uint32_t base, uint32_t tsize, uint32_t pc0) {
    if (pc0 < base || pc0 + 16u > base + tsize || (pc0 & 3u)) return 0;
    const uint8_t *w = buf + 2048u + (pc0 - base);
    return (le32(w) >> 16) == 0x3c1cu && (le32(w + 4) >> 16) == 0x279cu && (le32(w + 8) >> 26) == 2u && le32(w + 12) == 0;
}
/* Patch every candidate module into GAME.PV2 (or reuse the cached pack). */
static void build_pack(uint32_t boot_lba) {
    uint8_t fd = 0, result = 0xff; uint64_t pos;
    /* kernel table size for module kernel RAM: cnf_event/cnf_tcb (parse_game_conf) */
    walk_directories();
    redirect.count = 0;
    pack_index.magic = 0x49385650u;   /* format 8: + entry-install stubs, 40 shared names */ pack_index.build = launcher_build_id(); pack_index.disc_mode = (uint32_t)g.disc_mode | (g.data_fd != 0xff ? 2u : 0u);
    pack_index.boot_lba = boot_lba; pack_index.dir_hash[0] = dir_hash[0]; pack_index.dir_hash[1] = dir_hash[1];
#ifdef PV2_NO_KERNEL_RAM
    pack_index.kernel_key = 0;
#else
    pack_index.kernel_key = kernel_key();
#endif
    if (no_blob_views) {   /* nowhere to keep a pack: only discs without modules run */
        find_modules(boot_lba);
        if (module_count) die("MODULES NEED A PACK: MMCE FIRMWARE WITHOUT BLOB VIEWS");
        return;
    }
    if (!boot_kfree_known && !share_off && load_pack_index()) {
        hex_message("MODULE LIST CACHED, MODULES ", module_count);
        if (redirect.count) {
            if (open_blob("PV2P", PACK_OPEN, &fd)) die("PACK OPEN FAILED");
            g.pack_fd = fd;
            hex_message("MODULE PACK CACHED, ENTRIES ", redirect.count);
        }
        return;
    }
    redirect.count = 0;
    for (uint32_t i = 0; i < sizeof module_seg; ++i) ((uint8_t *)module_seg)[i] = 0;
    for (uint32_t i = 0; i < sizeof shared; ++i) ((uint8_t *)shared)[i] = 0;
    for (uint32_t m = 0; m < PV2_REDIRECTS; ++m) module_forbid[m].start = module_forbid[m].end = 0;
    shared_count = share_kfree_known = share_kfree_count = 0; cell_modules = 1;
    write_pack_index(0);
    find_modules(boot_lba);
    hex_message("DIRECTORY SCANNED, MODULES ", module_count);
    if (!module_count) { write_pack_index(1); return; }
    uint32_t pack_off = 0, kept = 0;
    for (uint32_t m = 0; m < module_count; ++m) {
        uint8_t *buf = (uint8_t *)(uintptr_t)MODULE_SCRATCH;
        uint32_t base, tsize, total;
        if (read_sectors(modules[m].lba, 2048, buf) || buf[0] != 'P' || buf[1] != 'S' || buf[2] != '-') continue;
        /* KUSEG-linked modules (0x00010000-0x001fffff) are analysed at
         * their KSEG0 alias like the boot EXE; the pack keeps the header. */
        base = le32(buf + 0x18); tsize = le32(buf + 0x1c); total = 2048 + tsize;
        module_kuseg = base >= 0x00010000u && base < 0x00200000u;
        base = kuseg_fold(base);
        /* A file shorter than its header's text (Jumping Flash! stages: the
         * game reads the file, not t_size) is analysed as far as it goes; it
         * may only be served unchanged (no libcd calls), never patched. */
        int truncated = tsize < 0x80200000u && total > modules[m].size + 2047u && modules[m].size > 2048u;
        if (truncated) { tsize = (modules[m].size - 2048u) & ~3u; total = 2048 + tsize; }
        uint32_t staged = (total + 2047u) & ~2047u;
        if (!kept) {
            if (open_blob("PV2P", MMCE_FS_BLOB_REPLACE, &fd))
                die("PACK CREATE FAILED");
        }
        struct pv2_redirect_entry *e = &redirect.e[redirect.count++];
        e->lba = modules[m].lba; e->count = (total + 2047u) / 2048u; e->pack_offset = pack_off;
        e->config_off = e->session_off = 0; e->flags = 1; /* refused until patched */
        e->name_hash = modules[m].hash; e->hi_addr = e->hi_size = 0;
        entry_module[redirect.count - 1] = (uint8_t)m;
        redirect_table_off[redirect.count - 1] = 0;
        ++kept;
        if (base < 0x80010000u || base >= 0x80200000u || tsize > 0x80200000u - base || (tsize & 3u) ||
            total > modules[m].size + 2047u || staged + 2u * (HI_STAGE + K_STAGE) + 2048u > MODULE_LIMIT - 8192u - MODULE_SCRATCH) {
            /* Not patchable: a refused entry (no pack data) so the game's
             * reads of it fail instead of loading it unpatched from the disc. */
            e->count = (modules[m].size + 2047u) / 2048u;
            hex_message("MODULE AT LBA ", modules[m].lba);
            message("MODULE REFUSED: HEADER (READS WILL FAIL)");
            continue;
        }
        hex_message("MODULE AT LBA ", modules[m].lba);
        if (read_sectors(modules[m].lba, total, buf)) die("MODULE READ FAILED");
#ifdef PV2_TEST_RESERVE_MODULES
        pv2_exec_descriptor descriptor = {
            le32(buf+16), le32(buf+20), base, tsize, le32(buf+32), le32(buf+36),
            le32(buf+40), le32(buf+44), le32(buf+48), le32(buf+52)
        };
        if (pv2_exec_shape(&descriptor)) hex_message("BIOS EXEC MODULE ENTRY ", descriptor.entry);
#endif
#ifdef PV2_TEST_RETURN_EXEC
        int returning_candidate = module_count == 1 && tsize != 0 && pv2_exec_shape(&descriptor);
        module_irq_entry = 0;
#endif
        /* A module resident that does not fit its libcd area may use reclaimed
         * kernel RAM and the high window; such a module can then only be
         * started through LoadExec. Staging (window, then kernel RAM) sits
         * above the room the segment blob needs after the text. */
        uint8_t *hi = buf + staged + ((SEG_HEADER + HI_STAGE + K_STAGE + 2047u) & ~2047u);
        for (uint32_t b = 0; b < HI_STAGE + K_STAGE; ++b) hi[b] = 0;
        uint32_t pc0 = module_kuseg ? kuseg_fold(le32(buf + 0x10)) : le32(buf + 0x10), eo = 2048u + (pc0 - base);
        struct pv2_target t = {base, tsize, buf + 2048, 1, 0, 0, 0, 0, hi, 0, 0, (int)m, pc0, {0, 0}, 0, {{0, 0}}, 0, 0, 0, 0};
        const char *why = patch_target(&t, read_mode(1));
        if (why == no_libcd_calls) { message("MODULE UNCHANGED: NO LIBCD CALLS"); why = 0; }
        else if (truncated && !why) why = "MODULE SHORTER THAN ITS HEADER";
        if (why && overlay_entry(buf, base, tsize, pc0)) {
            /* A module without start-up code (lui gp; addiu gp; j main) runs
             * as a subroutine of the program that loaded it (BIOS Exec
             * returns when main does). Unpatched it would drive the CD
             * hardware; with its entry returning at once nothing of it runs
             * and the caller just continues (typically: a video is skipped). */
            message(why); message("MODULE SKIPPED: ENTRY RETURNS AT ONCE");
            wput32(buf + eo, 0x03e00008u); wput32(buf + eo + 4u, 0x00001021u);   /* jr ra; move v0,zero */
            e->flags = 0;
        } else if (why) {
            message(why); message("MODULE REFUSED (READS WILL FAIL)");
        } else if (t.shared) {
            /* text only: its trampolines are filled in after the boot placement */
            e->flags = 0;
            shared[redirect.count - 1] = share_tmp;
            shared[redirect.count - 1].file_off = pack_off + 2048u + (share_tmp.block - base);
            ++shared_count;
        } else {
            e->flags = 0;
            if (t.seg_count) {
                /* blob: count, (address, bytes) x MODULE_SEGS, segment bytes */
                e->flags = 2; /* LoadExec only */
                uint8_t *out = buf + total;
                for (uint32_t b = 0; b < SEG_HEADER; ++b) out[b] = 0;
                wput32(out, t.seg_count);
                uint32_t at = SEG_HEADER;
                for (uint32_t k = 0; k < t.seg_count; ++k) {
                    uint32_t len = t.seg[k].end - t.seg[k].start;
                    const uint8_t *from = at_target(&t, t.seg[k].start);
                    wput32(out + 4u + 8u * k, t.seg[k].start); wput32(out + 8u + 8u * k, len);
                    for (uint32_t b = 0; b < len; ++b) out[at + b] = from[b];
                    at += len;
                    module_seg[m][k] = t.seg[k];
                    hex_message(t.seg[k].start < 0x80010000u ? "MODULE RESIDENT KERNEL RAM " : "MODULE RESIDENT HIGH RAM ",
                                t.seg[k].start);
                }
                e->hi_addr = 0; e->hi_size = at;
                /* Entry-install stub: CdRead loads of this module install its
                 * segments when it starts (payload pv2_entry_install). */
                if (!t.installer) cell_modules = 0;   /* its segments may take the installer's RAM */
                if (t.stub_at && t.installer && t.seg_count < MODULE_SEGS && pc0 >= base && pc0 + 8u <= base + tsize &&
                    !(pc0 & 3u) && (pc0 + 8u <= t.stub_at || pc0 >= t.stub_at + 28u)) {
                    uint8_t *stub = buf + 2048u + (t.stub_at - base);
                    wput32(out + 4u + 8u * (MODULE_SEGS - 1u), le32(buf + eo));        /* original entry words */
                    wput32(out + 8u + 8u * (MODULE_SEGS - 1u), le32(buf + eo + 4u));
                    wput32(stub, 0x3c190000u | ((PV2_CELL + 0x8000u) >> 16));          /* lui t9,hi(cell) */
                    wput32(stub + 4u, 0x8f390000u | (PV2_CELL & 0xffffu));             /* lw t9,lo(cell)(t9) */
                    wput32(stub + 8u, 0x34180000u | (redirect.count - 1u));            /* ori t8,zero,entry */
                    wput32(stub + 12u, 0x1320ffffu); wput32(stub + 16u, 0);            /* no installer: halt here */
                    wput32(stub + 20u, 0x03200008u); wput32(stub + 24u, 0);            /* jr t9; nop */
                    wput32(buf + eo, 0x08000000u | ((t.stub_at >> 2) & 0x03ffffffu)); wput32(buf + eo + 4u, 0);
                    e->flags |= REDIRECT_STUB;
                    message("MODULE ENTRY INSTALLS ITS SEGMENTS (CDREAD LOADS)");
                }
#ifdef PV2_TEST_RETURN_EXEC
                for (uint32_t k = 0; k < t.seg_count; ++k)
                    if (t.seg[k].end > 0x80010000u) returning_candidate = 0;
                if (returning_candidate && module_irq_entry && t.seg_count <= MODULE_SEGS - 1u) {
                    e->flags = PV2_REDIRECT_RETURNING;
                    wput32(out + SEG_HEADER - 8u, le32(buf + eo));
                    wput32(out + SEG_HEADER - 4u, module_irq_entry);
                    wput32(buf + eo, PV2_EXEC_UNARMED);
                    message("RETURNING EXEC MODULE IN PACK");
                }
#endif
                total += at;
            }
            e->config_off = module_file_off(&t, t.config_at);
            e->session_off = module_file_off(&t, t.session_at);
            redirect_table_off[redirect.count - 1] = module_file_off(&t, t.redirect_at);
#ifdef PV2_TEST_RETURN_EXEC
            if (e->flags == PV2_REDIRECT_RETURNING)
                e->hi_addr = pv2_exec_fingerprint(buf + 2048u, tsize, e->config_off, e->session_off);
#endif
        }
        uint32_t padded = (total + 2047u) & ~2047u;
        for (uint32_t b = total; b < padded; ++b) buf[b] = 0;
        if (write_all(fd, buf, padded)) die("PACK WRITE FAILED");
        pack_off += padded;
    }
    if (!kept) { write_pack_index(1); return; }
#ifdef PV2_TEST_RETURN_EXEC
    if (redirect.count == 1 && redirect.e[0].flags == PV2_REDIRECT_RETURNING) {   /* swap area (open_swap) */
        uint32_t n = swap_bytes(&redirect.e[0]);
        if (write_all(fd, (const uint8_t *)(uintptr_t)0x80010000u, n)) die("PACK WRITE FAILED");   /* contents irrelevant */
        pack_off += n;
    }
#endif
    /* Which module residents may start each stub module (always relaxed: the
     * installer, in the loader's own text, survives; the module must not
     * return): a loader carrying the installer whose text and segments miss
     * the module's text, and whose text the module's segments miss. Shared
     * modules are served by the boot resident (bit set per launch). */
    for (uint32_t i = 0; i < redirect.count; ++i) {
        if (!(redirect.e[i].flags & REDIRECT_STUB) || !cell_modules) continue;
        uint32_t mi = entry_module[i];
        for (uint32_t j = 0; j < redirect.count; ++j) {
            uint32_t mj = entry_module[j];
            int ok = j != i && !(redirect.e[j].flags & 1u) && !shared[j].count &&
                (module_text[mj].end <= module_text[mi].start || module_text[mj].start >= module_text[mi].end);
            for (uint32_t k = 0; ok && k < MODULE_SEGS; ++k) {
                struct pv2_range a = module_seg[mj][k], b = module_seg[mi][k];
                if (a.end > a.start && a.start < module_text[mi].end && a.end > module_text[mi].start) ok = 0;
                if (b.end > b.start && b.start < module_text[mj].end && b.end > module_text[mj].start) ok = 0;
            }
            if (ok) redirect.e[i].flags |= 1u << (16u + j);
        }
        hex_message("STUB MODULE LOADERS (BIT 16+K) ", redirect.e[i].flags);
    }
    /* Final redirect table into every patched module copy. */
    for (uint32_t i = 0; i < redirect.count; ++i) {
        if (!redirect_table_off[i]) continue;
        uint32_t at = redirect.e[i].pack_offset + redirect_table_off[i];
        int se = mmce_fs_seek_file(g.bus, g.slot, fd, at, 0, &pos, &result);
        if (se || result || pos != at) {
            hex_message("PACK TABLE SEEK TO ", at);
            hex_message("  ERROR / RESULT ", ((uint32_t)(se & 0xffff) << 16) | result);
            die("PACK TABLE SEEK FAILED");
        }
        /* module i's copy: the stub modules it may serve (bit 16 + i) get flags 0 */
        static __typeof__(redirect) copy;
        copy = redirect;
        for (uint32_t k = 0; k < copy.count; ++k) if ((copy.e[k].flags >> (16u + i)) & 1u) copy.e[k].flags = 0;
        if (write_all(fd, (const uint8_t *)&copy, sizeof copy)) {
            hex_message("PACK TABLE WRITE ERROR ", write_fail);
            die("PACK TABLE WRITE FAILED");
        }
    }
    if (mmce_fs_close_file(g.bus, g.slot, fd, &result) || result) die("PACK CLOSE FAILED");
    write_pack_index(1);
    if (open_blob("PV2P", PACK_OPEN, &fd)) die("PACK OPEN FAILED");
    g.pack_fd = fd;
    hex_message("MODULES PACKED ", redirect.count);
}

/* Mount the single-file image (ps1-mmce-image.md) on the device
 * (ps1-mmce-disc.md); sector reads by LBA. There is no file mode: firmware
 * without the (experimental) disc image commands is refused. Dies on errors. Called again after
 * a game-ID card switch, which closes every MMCE handle. */
/* The device's subchannel Q overrides (the image's Q table, sorted by LBA):
 * the resident asks the device (GET_SUBQ_AT) for a GetlocP between the first
 * and the last overridden LBA. Firmware without GET_SUBQ_AT: no overrides. */
static uint16_t load_subq(const sio_bus_t *bus, unsigned slot) {
    uint8_t q[10], result = 0xff; uint16_t count, c;
    if (pv2_disc_subq(bus, slot, disc_handle, 0, &disc_subq_first, q, &count) || !count ||
        pv2_disc_subq(bus, slot, disc_handle, (uint16_t)(count - 1u), &disc_subq_last, q, &c)) return 0;
    if (mmce_fs_get_subq_at(bus, slot, disc_handle, disc_subq_first, q, &result) || result) {
        message("SUBCHANNEL OVERRIDES IGNORED: FIRMWARE WITHOUT GET_SUBQ_AT");
        return 0;
    }
    return count;
}

static int mount_image(const sio_bus_t *bus, unsigned slot, struct file *image, struct cue_image *cue_layout,
                       uint32_t *length) {
    image->bus = bus; image->slot = slot;
    int de = pv2_disc_open(bus, slot, image_name, &disc_handle);
    if (de == PV2_DISC_UNSUPPORTED) die("MMCE FIRMWARE HAS NO DISC IMAGE SUPPORT");
    if (de) {
        hex_message("MMCE DISC OPEN ERROR ", (uint32_t)de);
        die(de == (0x100 | MMCE_FS_RESULT_UNSUPPORTED) ? "NOT A .MMCD IMAGE OR UNSUPPORTED VERSION" : "MMCE DISC OPEN FAILED");
    }
    uint8_t first, last; uint32_t leadout;
    if (pv2_disc_toc(bus, slot, disc_handle, 0, &first, &last, &leadout) || !leadout || first != 1)
        die("MMCE DISC TOC FAILED");
    disc_tracks = last; disc_leadout = leadout;
    disc_reader = (struct pv2_disc_reader){bus, slot, disc_handle};
    *length = leadout * 2048u; image->fd = disc_handle;
    cue_layout->stride = 2048; cue_layout->offset = 0;
    disc.image = (struct reader){pv2_disc_reader_read, &disc_reader, *length};
    disc.stride = 2048; disc.offset = 0;
    hex_message("MMCE DISC MOUNTED, TRACKS ", last);
    disc_subq_count = load_subq(bus, slot);
    return 1;
}

void launcher_main(void) {
    unsigned request_slot = 1;
    int requested = take_request(&request_slot);   /* before 0x801f8000 is reused */
    *(volatile uint16_t *)0xbf801074 = 0;
    *(volatile uint32_t *)0xbf8010f0 = 0;
    for (unsigned i = 0; i < 7; ++i) *(volatile uint32_t *)(0xbf801088u + i * 16) = 0;
    *(volatile uint16_t *)0xbf801daa = 0;
    screen_init();
    message("GENERIC MMCE LAUNCHER (PATCHER V2)");
    message("ORIGINAL EXE - PS1-SIDE LIBCD DETECTION");
    uint16_t timer_count = *(volatile uint16_t *)0xbf801120, timer_mode = *(volatile uint16_t *)0xbf801124,
             timer_target = *(volatile uint16_t *)0xbf801128;
    uint16_t sio_mode = *(volatile uint16_t *)0xbf801048, sio_ctrl = *(volatile uint16_t *)0xbf80104a,
             sio_baud = *(volatile uint16_t *)0xbf80104e;
    util_time_init(); sio_init();
#ifdef PV2_TEST_CUE
    serial_ready = 1;
#endif
    mmce_fs_set_read_ack(0, SIO_BLOCK_ACK_LAST); mmce_fs_set_read_ack(1, SIO_BLOCK_ACK_LAST);
    const sio_bus_t *bus = sio_bus_default(); unsigned slot = requested > 0 ? request_slot : 1;
    if (requested < 0 || (requested && !is_image(image_name))) die("INVALID LAUNCH REQUEST");
    launched_by_suite = requested > 0;
    if (requested) message("IMAGE FROM LAUNCH REQUEST");
    else {
        int found = find_image(bus, slot);
        if (!found) { slot = 0; found = find_image(bus, slot); }
        if (found == -2) die("MULTIPLE IMAGES - NAME ONE GAME.MMCD");
        if (found < 0) die("MMCE ROOT DIRECTORY READ FAILED");
        if (!found) die("NO .MMCD AT EITHER MMCE ROOT");
    }
    hex_message("MMCE CONNECTOR INDEX ", slot); message(image_name);
    release_stale_handles(bus, slot);
    check_payload_file(bus, slot);
    struct file image = {bus, slot, 0}; uint32_t length;
    struct cue_image cue_layout;
    int disc_mode = mount_image(bus, slot, &image, &cue_layout, &length);
    struct extent cnf, exe;
    if (iso_find(&disc, "SYSTEM.CNF;1", &cnf) || cnf.size >= CNF_TEXT_BYTES || iso_read(&disc, cnf, 0, cnf_text, cnf.size))
        die("ISO SYSTEM.CNF READ FAILED");
    cnf_text[cnf.size] = 0;
    parse_game_conf();
    /* Game ID as the transmission protocol specifies it: the whole BOOT value
       ("cdrom:\\SLUS_000.03;1"); devices derive the title ID themselves. */
    if (mmce_game_id_from_cnf(cnf_text, game_id, sizeof game_id))
        for (unsigned i = 0; (game_id[i] = boot_name[i]) != 0 && i + 1 < sizeof game_id; ++i) { }
    if (boot_parse(cnf_text, boot_name, sizeof boot_name) || iso_find(&disc, boot_name, &exe)) die("ISO BOOT EXE NOT FOUND");
    message(boot_name);
    /* Game ID now: a resulting memory-card switch closes every MMCE handle
     * (firmware ps1_mmce_fs_reset), so remount before anything else opens. */
#ifdef PV2_NO_GAME_ID
    if (1) message("GAME ID DISABLED (BUILD)");
#else
    if (pv2_set_game_id(bus, slot, game_id)) message("GAME ID NOT SENT");
#endif
    else {
        unsigned waited = 0;
        uint8_t a8, b8; uint32_t l32;
        for (; waited < 40; ++waited) {   /* switch detection window: 2 s */
            if (bus->wait_us) bus->wait_us(bus->ctx, 50000);
            int alive = disc_mode ? !pv2_disc_toc(bus, slot, disc_handle, 0, &a8, &b8, &l32) : !file_size(&image, &l32);
            if (!alive) break;
        }
        if (waited < 40) {
            unsigned pings = 0;
            while (pv2_ping(bus, slot) && pings < 500) { if (bus->wait_us) bus->wait_us(bus->ctx, 10000); ++pings; }
            if (pings >= 500) die("MMCE DID NOT RETURN AFTER GAME ID");
            if (bus->wait_us) bus->wait_us(bus->ctx, 300000);
            disc_mode = mount_image(bus, slot, &image, &cue_layout, &length);
            message(game_id_state = "GAME ID: CARD SWITCHED, IMAGE REMOUNTED");
        } else {
            message(game_id_state = "GAME ID: SENT, NO CARD SWITCH");
        }
    }
    uint32_t baud = calibrate(&image, cue_layout, exe);
    g.disc_mode = disc_mode; g.slot = slot; g.fd = image.fd; g.stride = cue_layout.stride;
    g.offset = cue_layout.offset; g.baud = baud; g.length = length; g.bus = bus; g.pack_fd = 0xff; g.data_fd = 0xff;
    open_data_track();
    /* SetConf before the module scan: it rebuilds the kernel tables, and the
     * module residents' kernel RAM must be judged on that state like the
     * boot EXE's (Dead or Alive, EVENT 16h: module placed at 0x8000e900,
     * which the boot check after SetConf no longer saw free). */
    apply_game_conf();
    struct iso_file boot = {&disc, exe}; struct reader source = {read_iso, &boot, exe.size};
    struct exe_header h; uint8_t hash[32];
    struct pv2_target boot_target; const char *why;
    int kfree_repacked = 0;
    for (unsigned pass = 0;; ++pass) {
        if (pass) {   /* REPACK: modules again, inside the boot EXE's kernel RAM */
            if (g.pack_fd != 0xff) { struct file pf = {g.bus, g.slot, g.pack_fd}; (void)close_file(&pf); g.pack_fd = 0xff; }
            message(share_off && !boot_kfree_known ? "REPACKING MODULES WITHOUT SHARING" : "REPACKING MODULES INSIDE THE BOOT EXE'S KERNEL RAM");
        }
        build_pack(exe.lba);

        for (;;) {
            int loaded = hash_source(&source, &h, hash, 1);
            if (loaded == -2) die("BOOT EXE LAYOUT UNSUPPORTED (BAD HEADER OR ABOVE 801F8000)");
            if (!loaded && !reread_matches(&source, &h)) break;
            uint32_t next = next_read_baud(baud);
            if (!next) {
                die("EXE READ NOT REPRODUCIBLE - REFUSING");
            }
            message("READ MISMATCH - RETRY SLOWER PIPELINE");
            mmce_fs_set_baud(slot, 0x88);
            if (mmce_fs_abort(bus, slot)) die("MMCE READ RECOVERY FAILED");
            baud = next; mmce_fs_set_baud(slot, (uint16_t)baud); mmce_fs_set_read_ack(slot, SIO_BLOCK_ACK_LAST);
            hex_message("RETRY BAUD RELOAD ", baud);
        }
        digest_message("EXE SHA256", hash);
#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PLACEMENT)
        for (unsigned i = 0; i < 32; i += 4)
            placement_hex("PV2 EXE SHA WORD ", (uint32_t)hash[i] << 24 | (uint32_t)hash[i + 1] << 16 |
                          (uint32_t)hash[i + 2] << 8 | hash[i + 3]);
#endif
        message("EXE LOADED, 16 KIB RE-READ EQUAL");
        if (exe_load == h.base) for (uint32_t i = 0; i < h.bss_size; ++i) *(uint8_t *)(uintptr_t)(h.bss + i) = 0;
        else hex_message("BOOT EXE STAGED AT ", exe_load);

        /* --- PS1-side detection, hook set and resident placement --- */
        g.baud = baud;
        boot_target = (struct pv2_target){h.base, h.size, (uint8_t *)(uintptr_t)exe_load, 0, 0, 0, 0, 0, 0, 0, 0, -1, h.entry, {0, 0}, 0, {{0, 0}}, 0, 0, 0, 0};
        why = patch_target(&boot_target, read_mode(redirect.count != 0) |
                                                         (redirect.count ? PV2_NEED_REDIRECT : 0));
        if (why == REPACK && !kfree_repacked) { kfree_repacked = 1; continue; }
        if (why == SHARE_FAILED && !share_off) {
            message(why);
            share_off = 1;   /* modules again with their own residents (LoadExec only where they need more) */
            continue;
        }
        break;
    }
    if (why) die(why);
    if (boot_shared) {
        message("RESIDENT: SHARED WITH MODULES");
    } else if (!boot_target.in_libcd) {
        if (h.bss_size && h.bss + h.bss_size > boot_target.win.start) die("NO ROOM: BSS REACHES THE STACK RESERVE");
        message("RESIDENT: LIBCD CODE + PSY-Q STACK RESERVE");
    } else {
        message("RESIDENT: REPLACED LIBCD CODE");
    }
    patch_image words = {h.base, h.size / 4u, (const uint32_t *)(uintptr_t)exe_load, 1};
    enum p2_commit_result cr = p2_guarded_commit(&words, &plan, &record, &commit_ops);
    if (cr != P2_COMMIT_OK) { hex_message("COMMIT RESULT ", cr); die("GUARDED COMMIT FAILED"); }
    hex_message("LIVE IMAGE FD ", image.fd);
    /* Summary: stays readable for 4 s instead of scrolling away. */
    screen_clear();
    message("PATCHED IN RAM - SUMMARY");
    message(boot_name);
    message(disc_mode ? "READS: MMCE DISC MOUNT (SECTOR READS)" : "READS: IMAGE FILE (BYTE READS)");
    hex_message("SIO BAUD RELOAD ", baud);
    message(boot_shared ? "RESIDENT: SHARED WITH MODULES" :
            boot_target.in_libcd ? "RESIDENT: REPLACED LIBCD CODE" : "RESIDENT: LIBCD CODE + PSY-Q STACK RESERVE");
    message(boot_target.idle ? "VSYNC IDLE POLL: ON" : "VSYNC IDLE POLL: OFF (NO KNOWN VSYNC WAIT)");
    if (boot_stream) message(boot_vblank ? "STREAMING: ON (VBLANK IRQ + IDLE)" : "STREAMING: ON (IDLE/POLL ONLY)");
    hex_message("KERNEL RAM AVAILABLE, BYTES ", kernel_bytes);
    hex_message("MODULES IN PACK ", redirect.count);
    message(game_id_state);
    message("STARTING GAME IN 4 S");
    for (unsigned i = 0; i < 80 && bus->wait_us; ++i) bus->wait_us(bus->ctx, 50000);
    *(volatile uint16_t *)0xbf80104a = 0x10; *(volatile uint32_t *)0xbf801070 = ~128u;
    *(volatile uint16_t *)0xbf801048 = sio_mode; *(volatile uint16_t *)0xbf80104e = sio_baud;
    *(volatile uint16_t *)0xbf80104a = sio_ctrl & ~0x12u;
    *(volatile uint16_t *)0xbf801124 = timer_mode; *(volatile uint16_t *)0xbf801128 = timer_target;
    *(volatile uint16_t *)0xbf801120 = timer_count;
    /* The BIOS boot ignores the EXE header's stack fields: it starts the boot
     * EXE with $sp = SYSTEM.CNF STACK (default 0x801fff00). Rayman 2 (USA)
     * keeps that $sp (0x801f8600, just above its BSS) and crashed when started
     * at the header default 0x801ffff0. */
    h.stack = cnf_stack;
    if (exe_load != h.base) start_staged(&h);
    /* a KUSEG-linked game starts at its linked entry (its code runs there) */
    bios_flush_cache(); start_game(h.kuseg ? h.entry & 0x1fffffffu : h.entry, h.gp, h.stack);
    for (;;) { }
}
