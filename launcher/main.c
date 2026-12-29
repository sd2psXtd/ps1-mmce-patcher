/* MMCE Game Patcher: launcher.
 *
 * Adapted from the Crash 2 proof-of-concept launcher: same MMCE boot, calibration,
 * disc image (.mmcd), SYSTEM.CNF handling and hand-off. Instead of a per-SHA target
 * table, the PS1 itself detects Psy-Q libcd in the loaded original EXE,
 * decides the hook set and resident location, relocates the shared MMCE
 * payload, retargets every live direct call and commits under guard.
 * Anything unsupported stops before the game runs.
 */
#include "launcher.h"
#include "burst_probe.h"
#include "calibration.h"
#include "mmce/mmce.h"
#include "sio/sio.h"
#include "util/time.h"
#include "diagnostic/guarded_commit.h"
#include "mmce_disc.h"
#include "pv2_request.h"


struct session g;
struct iso disc = {.sector = (uint8_t *)(uintptr_t)DISC_SECTOR};
uint8_t disc_handle;
uint32_t selected_ack;
struct disc_about about;
struct disc_set discs;
int launched_by_suite;
char boot_name[NAME_CAP];
static char image_name[NAME_CAP], game_id[MMCE_GAME_ID_MAX + 1];
static const char *game_id_state = "GAME ID: NOT SENT";
/* SYSTEM.CNF text: only parsed before calibration, so it lives in the still
 * free game area below the calibration buffers (loader.ld, 0x801bb000). */
#define CNF_TEXT_BYTES 4097u
#define cnf_text ((char *)(uintptr_t)0x801b9000u)
static uint32_t header_sum[2];   /* of the boot EXE's header sector */

/* Launch request from a host menu (pv2_request.h); 1 taken, 0 none, -1 bad. */
EARLY static int take_request(unsigned *slot) {
    volatile struct pv2_request *r = (volatile struct pv2_request *)(uintptr_t)PV2_REQUEST_ADDRESS;
    _Static_assert(PV2_REQUEST_PATH == NAME_CAP, "request path size");
    if (r->magic != PV2_REQUEST_MAGIC || r->check != (~PV2_REQUEST_MAGIC ^ r->slot) || (r->slot & ~PV2_REQUEST_BAR) > 1) {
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
    *slot = r->slot & 1u;
    if (r->slot > 1u) screen_bar.look = *(const struct pv2_bar *)&r->bar;
    return 1;
}
/* When the launcher starts nothing may still hold an MMCE handle: the Suite
 * closed its files, everything else is left from an earlier session (a
 * patched game never closes its disc or raw data file, and a reset button
 * press does not reset the card). The device has four handle slots and one
 * disc mount (OPEN_DISC answers NO_HANDLES while a disc is mounted), so a
 * second boot after a reset failed with MMCE DISC OPEN ERROR 0000010C. */
EARLY static void release_stale_handles(const sio_bus_t *bus, unsigned slot) {
    unsigned closed = 0;
    /* A reset during a transfer can leave the device's filesystem side
     * mid-operation (further opens fail): abort it first. */
    (void)mmce_settle(bus, slot);
    for (uint8_t h = 1; h <= 4; ++h) {
        uint8_t r = 0xff;
        if (!pv2_disc_close(bus, slot, h)) ++closed;
        if (!mmce_fs_close_file(bus, slot, h, &r) && !r) ++closed;
        r = 0xff;
        if (!mmce_fs_close_dir(bus, slot, h, &r) && !r) ++closed;
    }
    if (closed) hex_message(ONCE("STALE MMCE HANDLES CLOSED "), closed);
}
/* A card that switches for the game ID does so once its bus is idle: 0.1 to 0.2 s
 * after the command. It does not if the game's card is in already, and that is every
 * second start of a game: 50 ms each. */
enum { SWITCH_WAIT = 12 };
EARLY static void find_bursts(const sio_bus_t *bus, unsigned slot, uint32_t lba) {
    pv2_disc_use_bursts(0, 0, 0);
    g.burst = 0;
#ifndef PV2_NO_BURST
    if (!pv2_disc_read(bus, slot, disc_handle, lba, 1, reread))
        g.burst = probe_burst(bus, slot, disc_handle, lba, 0x88, reread, reread + 2048, g.burst_ladder);
    pv2_disc_use_bursts(g.burst, g.burst_ladder, 0x88);
#endif
}
EARLY static uint32_t calibrate(struct file *image, struct sector_layout layout_, struct extent exe) {
    selected_ack = SIO_BLOCK_ACK_LAST;
    mmce_fs_set_read_ack(image->slot, SIO_BLOCK_ACK_LAST);
    uint8_t mode_fd = 0, result = 0xff;
    int mode_error = mmce_fs_open_file(image->bus, image->slot, 0, ONCE("MMCE.SLOW"), &mode_fd, &result);
    if (mode_error) die(ONCE("MMCE SPEED OPTION READ FAILED"));
    if (!result) {
        struct file mode = {image->bus, image->slot, mode_fd};
        if (close_file(&mode)) die(ONCE("MMCE SPEED OPTION CLOSE FAILED"));
#if defined(PV2_TEST_RELOAD) && PV2_TEST_RELOAD != 0x88
        die(ONCE("REMOVE MMCE.SLOW FOR FIXED RELOAD TEST"));
#endif
        message(ONCE("STANDARD MMCE SPEED REQUESTED"));
        return 0x88;
    }
    if (result != MMCE_FS_RESULT_NOT_FOUND) die(ONCE("MMCE SPEED OPTION ACCESS FAILED"));
    uint32_t positions[4] = {16, exe.lba, exe.lba + exe.size / 4096, exe.lba + (exe.size - 1) / 2048};
    for (unsigned i = 0; i < 4; ++i) {
        positions[i] = positions[i] * layout_.stride + layout_.offset;
        if (positions[i] > disc.image.size || 4096 > disc.image.size - positions[i])
            positions[i] = disc.image.size - 4096;
    }
    uint32_t best;
    /* Once more after a failure: the card switch of the game ID may come late. The disc stays mounted. */
    for (unsigned tries = 0; calibrate_image(&disc.image, image->bus, image->slot, positions, g.burst != 0, &best); ++tries) {
        mmce_fs_set_baud(image->slot, 0x88);
        if (tries || mmce_settle(image->bus, image->slot)) die(ONCE("MMCE CALIBRATION FAILED"));
        message(ONCE("CALIBRATION FAILED, AGAIN"));
        if (g.burst) find_bursts(image->bus, image->slot, exe.lba);
    }
#ifdef PV2_MIN_RELOAD   /* diagnostic: emulate the hardware's fastest reliable reload */
#ifdef PV2_TEST_RELOAD
#error Select either PV2_MIN_RELOAD or PV2_TEST_RELOAD
#endif
    if (best < PV2_MIN_RELOAD) best = PV2_MIN_RELOAD;
#endif
    hex_message(ONCE("SAMPLED MMCE BAUD RELOAD "), best);
    message(ONCE("READ MODE: PIPELINE WITH ACK"));
    return best;
}
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
EARLY static int same(const char *a, const char *b) {
    while (*a && upper(*a) == upper(*b)) { ++a; ++b; }
    return !*a && !*b;
}
/* 1: a single image, 2: a playlist (one image per line), 0: something else. */
EARLY static int is_image(const char *s) {
    unsigned n = 0; while (s[n]) ++n;
    return n >= 6 && same(s + n - 5, ".MMCD") ? 1 : n >= 5 && same(s + n - 4, ".M3U") ? 2 : 0;
}
/* Any root *.M3U or, without one, *.MMCD; GAME.M3U and GAME.MMCD win; several others are ambiguous. */
EARLY static int find_image(const sio_bus_t *bus, unsigned slot) {
    uint8_t handle = 0, result = 0xff; int found = 0, best = 0, failed = 0;
    if (mmce_fs_open_dir(bus, slot, "", &handle, &result) || result) return 0;
    for (unsigned count = 0; count < 4096; ++count) {
        char name[NAME_CAP]; mmce_fs_dir_entry_t ent;
        int e = mmce_fs_read_dir(bus, slot, handle, &ent, name, sizeof name, &result);
        if (!e && result == MMCE_FS_RESULT_EOF) break;
        if (e || result) { failed = 1; break; }
        const int kind = ent.type == MMCE_FS_TYPE_FILE ? is_image(name) : 0;
        const int rank = kind && (same(name, ONCE("GAME.MMCD")) || same(name, ONCE("GAME.M3U"))) ? kind + 2 : kind;
        if (rank && rank >= best) {
            found = rank > best ? 1 : found + 1; best = rank;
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
 * before the game starts. The text and BSS must
 * end below 0x801f8000 (request block, launcher stack, hi_copy): the
 * fallback window and the layout workspace below it are launcher-only until
 * the copy, and high_window() starts above the text (Breath of Fire III:
 * 0x80096800-0x801f7000). Larger and higher ones start from the pack
 * (pack.c load_packed). */
static uint32_t exe_load;
extern const uint32_t hi_copy[], hi_copy_end[];
#define HI_COPY_AT 0x801ff000u   /* above the launcher stack, below the game stack top */
static _Noreturn void leave(uint32_t at, const uint32_t block[START_WORDS]) {
    volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)at;
    uint32_t words = (uint32_t)(hi_copy_end - hi_copy);
    if (words > 0xc0u) for (;;) { }
    for (uint32_t i = 0; i < 0xc0u; ++i) dst[i] = i < words ? hi_copy[i] : 0;   /* over pack.c's VALUES */
    volatile uint32_t *arg = dst + 0xc0u;   /* parameter block at +0x300 */
    for (uint32_t i = 0; i < START_WORDS; ++i) arg[i] = block[i];
    bios_flush_cache();
    ((void (*)(volatile uint32_t *))(uintptr_t)at)(arg);
    for (;;) { }
}
/* The game finds zeros wherever neither its text nor the resident lies, not
 * what the launcher left there. Some depend on it without knowing: the programs of
 * Williams Arcade's Greatest Hits copy the code that starts the next one to
 * 0x801f0000, one instruction short, and run whatever is behind it. */
static _Noreturn void start_boot(const struct exe_header *h, struct pv2_range high) {
    const uint32_t end = (h->base + h->size + 3u) & ~3u;
    if (!high.end) high.start = high.end = HI_COPY_AT;
    const uint32_t block[START_WORDS] = {h->base, exe_load, h->size, h->bss, h->bss_size,
        h->kuseg ? h->entry & 0x1fffffffu : h->entry,   /* a KUSEG-linked game runs at its linked addresses */
        h->gp, h->stack,
        0x80010000u, h->base < 0x80010000u ? 0x80010000u : h->base, end, high.start & ~3u, (high.end + 3u) & ~3u, HI_COPY_AT, HI_COPY_AT + 0x400u, 0x80200000u, 0, 0,
        1};   /* a0: as BIOS Exec has it */
    leave(HI_COPY_AT, block);
}
/* Load header + text into RAM; the transfer check is reread_matches. Trace
 * builds also hash the whole file for the log (~2 s for 450 KB). */
#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PLACEMENT)
#define HASH_SOURCE 1
#else
#define HASH_SOURCE 0
#endif
static int load_source(const struct reader *source, struct exe_header *h, uint8_t hash[32]) {
    /* No upper limit: the directory may give the file the rest of the disc (Madden NFL 2004). The header tells. */
    if (source->size < 2048 || source->read(source->ctx, 0, reread, 2048)) return -1;
    sum_words(reread, 2048, header_sum);
    if (pv2_boot_header_parse(reread, source->size, h, &exe_load)) return -2;
    struct sha256 sha;
    if (HASH_SOURCE) { sha_init(&sha); sha_update(&sha, reread, 2048); }
    uint32_t pos = 0, end = HASH_SOURCE && source->size <= 0x200000u ? source->size - 2048u : h->size;
    take_payload_room((struct pv2_range){exe_load, exe_load + h->size});
    while (pos < end) {
        uint32_t n = end - pos;
        uint8_t *dst = reread;
        if (pos < h->size) {
            if (n > h->size - pos) n = h->size - pos;
            if (n > 65536) n = 65536;
            dst = (uint8_t *)(uintptr_t)(exe_load + pos);
        } else if (n > sizeof reread) n = sizeof reread;
        if (source->read(source->ctx, 2048 + pos, dst, n)) return -3;
        if (HASH_SOURCE) sha_update(&sha, dst, n);
        pos += n;
        if (pos <= h->size && (pos & 0xffff) == 0) hex_message("LOADED ", pos);
    }
    if (HASH_SOURCE) sha_final(&sha, hash);
    return 0;
}
/* The boot EXE is read once (1.1 MB took 21 s per pass for Need for Speed
 * III). Transfer stability: the header and seven text sectors spread over the
 * file (16 KiB) are read again at the same speed and compared byte for byte
 * with what was loaded; calibration already compared 16 KiB read five times. */
static int reread_matches(const struct reader *source, const struct exe_header *h) {
    if (source->read(source->ctx, 0, reread, 2048)) return -1;
    uint32_t sum[2];
    sum_words(reread, 2048, sum);
    if (sum[0] != header_sum[0] || sum[1] != header_sum[1]) return -1;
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

/* Bytes of a sector in the image, 0 if they are not what the residents can read; where the user data starts in one. */
EARLY static uint32_t sector_layout(uint8_t fd, uint32_t *offset) {
    struct file f = {g.bus, g.slot, fd};
    uint32_t size = 0;
    const uint8_t type = about.track_type[0];
    if (!type || file_size(&f, &size) || size % about.leadout) return 0;
    const uint32_t stride = size / about.leadout;
    *offset = stride == 2048 ? 0 : type == 1 ? 16 : 24;
    return stride == 2048 || stride == 2352 ? stride : 0;
}
/* Raw sectors for the stream reader: the image's sector data as a view
 * (SECT: offset 0 is LBA 0). Track 1 must be data. */
static void open_data_track(void) {
    uint8_t fd = 0xff;
    g.data_fd = 0xff;
    if (!about.track_type[0]) return;
    int e = open_blob("SECT", MMCE_FS_BLOB_READ, &fd);
    if (e == 1) { no_blob_views = 1; message("MMCE HAS NO BLOB VIEWS: NO MODULE PACK, NO RAW STREAM"); }
    if (e) return;
    struct file f = {g.bus, g.slot, fd};
    g.data_stride = sector_layout(fd, &g.data_offset);
    if (g.data_stride) g.data_fd = fd; else (void)close_file(&f);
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
    if (pv2_disc_subq(bus, slot, disc_handle, 0, &about.subq_first, q, &count) || !count ||
        pv2_disc_subq(bus, slot, disc_handle, (uint16_t)(count - 1u), &about.subq_last, q, &c)) return 0;
    if (mmce_fs_get_subq_at(bus, slot, disc_handle, about.subq_first, q, &result) || result) {
        warn(WARN_SUBQ_FIRMWARE);
        return 0;
    }
    return count;
}

/* `about`, and what iso_read goes by, for the disc that is mounted now. */
static int read_about(const sio_bus_t *bus, unsigned slot) {
    uint8_t first, last, unused;
    uint32_t before = 0;
    for (uint32_t i = 0; i < sizeof about; ++i) ((uint8_t *)&about)[i] = 0;
    if (pv2_disc_toc(bus, slot, disc_handle, 0, &first, &last, &about.leadout) || !about.leadout || first != 1 || !last || last > 99) return -1;
    about.tracks = last; about.data_sectors = about.leadout;
    for (uint8_t i = 0; i < last; ++i) {   /* ascending from 0: the payload relies on it */
        uint32_t lba = 0;
        if (pv2_disc_toc(bus, slot, disc_handle, (uint8_t)(i + 1u), &about.track_type[i], &unused, &lba) ||
            (i ? lba <= before : lba != 0) || lba >= about.leadout) return -1;
        about.track_lba[i] = before = lba;
        if (i == 1) about.data_sectors = lba;
    }
    about.region = boot_region(boot_name);
    about.subq = load_subq(bus, slot);
    disc.image.size = about.leadout * 2048u;
    return 0;
}

static struct pv2_disc_reader disc_reader;
EARLY static int mount_image(const sio_bus_t *bus, unsigned slot, struct file *image, struct sector_layout *sectors,
                       uint32_t *length) {
    image->bus = bus; image->slot = slot;
    int de = pv2_disc_open(bus, slot, image_name, &disc_handle);
    /* no answer, or a wrong one (seen once, after a controller was pulled out of the running console): once more */
    for (unsigned tries = 0; de < 0 && tries < 3; ++tries) {
        hex_message(ONCE("MMCE DISC OPEN AGAIN "), (uint32_t)de);
        if (bus->wait_us) bus->wait_us(bus->ctx, 200000);
        release_stale_handles(bus, slot);
        de = pv2_disc_open(bus, slot, image_name, &disc_handle);
    }
    if (de == PV2_DISC_UNSUPPORTED) die(ONCE("MMCE FIRMWARE HAS NO DISC IMAGE SUPPORT"));
    if (de) {
        hex_message(ONCE("MMCE DISC OPEN ERROR "), (uint32_t)de);
        die(de != (0x100 | MMCE_FS_RESULT_UNSUPPORTED) ? ONCE("MMCE DISC OPEN FAILED")
            : is_image(image_name) == 2 ? ONCE("MMCE FIRMWARE HAS NO PLAYLISTS (.M3U)") : ONCE("NOT A .MMCD IMAGE OR UNSUPPORTED VERSION"));
    }
    disc_reader = (struct pv2_disc_reader){bus, slot, disc_handle, disc.sector};   /* iso_read asks for whole ones */
    disc.image = (struct reader){pv2_disc_reader_read, &disc_reader, 0};
    disc.stride = 2048; disc.offset = 0;
    if (read_about(bus, slot)) die(ONCE("MMCE DISC TOC FAILED"));
    *length = disc.image.size; image->fd = disc_handle;
    sectors->stride = 2048; sectors->offset = 0;
    hex_message(ONCE("MMCE DISC MOUNTED, TRACKS "), about.tracks);
    return 1;
}

/* ---- a playlist ---- */
static int change_disc(unsigned number) {
    const int e = pv2_disc_change(g.bus, g.slot, disc_handle, (uint8_t)number);
    return e ? e : read_about(g.bus, g.slot);
}
uint32_t disc_number;      /* the one in use */
static void go_to_disc(unsigned number) {
    disc_number = number;
    if (several_discs() && change_disc(number)) { hex_message("DISC ", number); die("MMCE DISC CHANGE FAILED"); }
}
/* Which discs of the list can take part: images of the same kind, that the device can mount. */
EARLY static void look_at_discs(void) {
    discs = (struct disc_set){2u, about.tracks, about.subq != 0};
    if (is_image(image_name) != 2) return;
    uint32_t usable = 2u, tracks = discs.tracks, offset;
    int subq = discs.subq, wrong = 0;
    for (unsigned n = 2; n <= DISCS; ++n) {
        const int e = change_disc(n);
        if (e == (0x100 | MMCE_FS_RESULT_RANGE)) break;
        if (e || !g.overlay || sector_layout(g.data_fd, &offset) != g.data_stride || offset != g.data_offset) {
            hex_message(ONCE("CANNOT USE DISC "), n); wrong = 1;
            continue;
        }
        usable |= 1u << n;
        if (about.tracks > tracks) tracks = about.tracks;
        subq |= about.subq != 0;
    }
    if (change_disc(1)) die("MMCE DISC CHANGE FAILED");
    discs = (struct disc_set){usable, tracks, subq};
    if (wrong) warn(WARN_DISCS);
}
/* SYSTEM.CNF of the mounted disc. Without one (betas, unlicensed discs, KazMania) the BIOS starts PSX.EXE: an empty text. */
static int read_cnf(char *text, uint32_t bytes) {
    struct extent cnf;
    const int e = iso_find(&disc, "SYSTEM.CNF;1", &cnf);
    text[0] = 0;
    if (e == ISO_ABSENT) return 0;
    if (e || cnf.size >= bytes || iso_read(&disc, cnf, 0, text, cnf.size)) return -1;
    text[cnf.size] = 0;
    return 0;
}
/* The boot EXE of the mounted disc, size 0: there is none. */
static struct extent boot_extent(void) {
    struct extent exe = {0, 0};
    char name[NAME_CAP], *text = (char *)reread;
    if (read_cnf(text, sizeof reread) || boot_parse(text, name, sizeof name) || iso_find(&disc, name, &exe)) exe = (struct extent){0, 0};
    return exe;
}

/* What the start needs of a further disc. The boot EXE's resident has to be at the same places whatever disc is in;
 * loading and patching that EXE once for every disc would take seconds each. Two cases tell without it (ASSUMED), if
 * the first disc turns out to agree: a disc that was prepared for this boot EXE before, and one without modules. */
enum { ASSUMED = 1, PLAIN = 2 };
static struct { struct pv2_disc_seal seal; uint32_t room, how; } prepared[DISCS + 1u];
static uint32_t boot_id[2];
EARLY static void identify_boot(struct extent exe) {
    uint32_t sum[2][2];
    if (iso_read(&disc, exe, 0, reread, 2048)) die(ONCE("EXE HEADER READ FAILED"));
    sum_words(reread, 2048, sum[0]);
    if (iso_read(&disc, (struct extent){16, 2048}, 0, reread, 2048)) die(ONCE("ISO VOLUME DESCRIPTOR READ FAILED"));   /* made when? */
    sum_words(reread, 2048, sum[1]);
    boot_id[0] = sum[0][0] ^ sum[1][1] ^ exe.lba; boot_id[1] = (sum[0][1] ^ sum[1][0] ^ (uint32_t)launched_by_suite << 31) | 1u;
}
static int already_prepared(unsigned number) {
    struct pv2_disc_seal *s = &prepared[number].seal;
    read_disc_seal(s);
    if (s->boot[0] != boot_id[0] || s->boot[1] != boot_id[1]) {
        *s = (struct pv2_disc_seal){{0, 0}, 0, 0};
        if (redirect.count) return 0;
    }
    prepared[number].how = redirect.count ? ASSUMED : ASSUMED | PLAIN;
    boot_places = s->places;
    return 1;
}

/* The modules of the mounted disc into its pack, and beside them the boot EXE of the first disc, loaded and patched
 * (or in the pack itself: *packed). Returns NULL or why not. */
static const char *patch_disc(unsigned number, struct extent exe, const struct reader *source, struct exe_header *h,
                              struct pv2_target *boot_target, uint32_t *packed, uint32_t *baud, int assume) {
    const char *why = 0;
    int kfree_repacked = 0;
    uint8_t hash[32];
    share_off = 0; boot_kfree_known = boot_kfree_count = 0;
    for (unsigned pass = 0;; ++pass) {
        if (g.pack_fd != 0xff) { struct file pf = {g.bus, g.slot, g.pack_fd}; (void)close_file(&pf); g.pack_fd = 0xff; }
        if (pass)   /* REPACK: modules again, inside the boot EXE's kernel RAM */
            message(share_off && !boot_kfree_known ? "REPACKING MODULES WITHOUT SHARING" : "REPACKING MODULES INSIDE THE BOOT EXE'S KERNEL RAM");
        build_pack(exe);
        if (several_discs() && !g.overlay) die("PATCHED SECTORS REFUSED BY THE MMCE");
        *packed = packed_boot();
        prepared[number].how = 0;
        if (*packed < redirect.count || (number > 1 && assume && already_prepared(number))) return 0;

        if (number > 1) go_to_disc(1);
        stage("Loading the game");
        for (;;) {
            int loaded = load_source(source, h, hash);
            if (loaded == -2) return "BOOT EXE LAYOUT UNSUPPORTED";
            if (!loaded && !reread_matches(source, h)) break;
            uint32_t next = next_read_baud(*baud);
            if (!next) {
                die("EXE READ NOT REPRODUCIBLE - REFUSING");
            }
            message("READ MISMATCH - RETRY SLOWER PIPELINE");
            pv2_disc_use_bursts(0, 0, 0);
            mmce_fs_set_baud(g.slot, 0x88);
            if (mmce_settle(g.bus, g.slot)) die("MMCE READ RECOVERY FAILED");
            *baud = next; mmce_fs_set_baud(g.slot, (uint16_t)next); mmce_fs_set_read_ack(g.slot, SIO_BLOCK_ACK_LAST);
            hex_message("RETRY BAUD RELOAD ", next);
        }
        if (number > 1) go_to_disc(number);
#if HASH_SOURCE
        digest_message("EXE SHA256", hash);
        for (unsigned i = 0; i < 32; i += 4)
            placement_hex("PV2 EXE SHA WORD ", (uint32_t)hash[i] << 24 | (uint32_t)hash[i + 1] << 16 |
                          (uint32_t)hash[i + 2] << 8 | hash[i + 3]);
#endif
        message("EXE LOADED, 16 KIB RE-READ EQUAL");
        if (exe_load != h->base) hex_message("BOOT EXE STAGED AT ", exe_load);

        /* --- PS1-side detection, hook set and resident placement --- */
        g.baud = *baud;
        *boot_target = (struct pv2_target){.base = h->base, .size = h->size, .data = (uint8_t *)(uintptr_t)exe_load,
                                          .kuseg = (int)h->kuseg, .index = -1, .entry = h->entry,
                                          .bss_end = h->bss_size ? h->bss + h->bss_size : 0};
        warnings &= ~(1u << WARN_SUBQ_BOOT | 1u << WARN_MODULE_ROOM);
        stage("Patching the game");
        why = patch_target(boot_target, read_mode(redirect.count != 0) | (redirect.count && !g.overlay ? PV2_NEED_REDIRECT : 0));
        if (why == REPACK && !kfree_repacked) { kfree_repacked = 1; continue; }
        if (why == SHARE_FAILED && !share_off) {
            message(why);
            share_off = 1;   /* modules again with their own residents (LoadExec only where they need more) */
            continue;
        }
        if (number > 1) clear_kernel_ram();
        return why;
    }
}
/* Every disc's record names the next one that the running program can change to, after the last one the first. */
static void link_discs(uint32_t usable) {
    uint32_t linked = 2u;
    for (unsigned n = 2; n <= DISCS; ++n) {
        if (!(usable >> n & 1u)) continue;
        if (prepared[n].seal.places == prepared[1].seal.places) linked |= 1u << n;
        else { hex_message("NO COMMON PLACE FOR THE RESIDENT, DISC ", n); warn(WARN_DISCS); }
    }
    for (unsigned n = DISCS; n; --n) {
        unsigned next = n;
        if (!(linked >> n & 1u)) continue;
        do next = next % DISCS + 1u; while (!(linked >> next & 1u));
        go_to_disc(n);
        if (n > 1) keep_boot_image(prepared[n].room);
        write_disc_record(next, &prepared[n].seal);
        hex_message("DISC ", n); hex_message("  THEN DISC ", next);
    }
}

/* The drive's controller can play sound sectors that the CPU gives it (cd_stream_sound). It says at once that there is
 * room for one if it is asked to; emulators do not have this. Its interrupts stay off, the volumes are as libcd sets them,
 * and its own Mute, if anything left it on, is taken back. */
EARLY static int find_sound_map(void) {
    volatile uint8_t *cd = (volatile uint8_t *)(uintptr_t)0xbf801800u;
    enum { READY = 0x10, CLEAR = 0x3f };
    cd[0] = 1; cd[2] = 0; cd[3] = CLEAR;
    cd[0] = 0; cd[3] = 0; cd[3] = 0x20;
    util_delay_us(50);
    cd[0] = 1;
    const int found = (cd[3] & READY) != 0;
    cd[3] = CLEAR;
    cd[0] = 0; cd[3] = 0;
    if (!found) return 0;
    *(volatile uint16_t *)0xbf80105eu = 0x88;   /* the serial port's baud timer: the clock that cd_stream_sound needs */
    cd[0] = 2; cd[2] = 0x80; cd[3] = 0;
    cd[0] = 3; cd[1] = 0x80; cd[2] = 0; cd[3] = 0x20;
    cd[0] = 0; cd[1] = 0x0c;   /* Demute */
    cd[0] = 1;
    for (uint32_t n = 0; n < 1000u && !(cd[3] & 7u); ++n) util_delay_us(100);
    cd[3] = 0x1f; cd[0] = 0;
    return 1;
}

/* The sound's clock counts lines (cd_stream_sound), in 1/16 and rounded up. How many the 53.3 ms of a sector have is known, but for
 * the pictures of the other region: old consoles have the video clock of their own one only, and draw the others 0.9 % too slowly
 * or too fast. Those that have both go on with the first for up to a second after screen_mode, and lose some 100 lines with the change:
 * so the right rate twice in a row counts, and the wrong one only if it stays. */
EARLY static uint32_t sector_lines(uint32_t pal) {
    volatile uint16_t *const lines = (volatile uint16_t *)0xbf801110u;
    const uint16_t mode = lines[2];
    uint32_t found = LINES_USUAL;
    if (pal == european()) return found;
    lines[2] = 0x100;
    for (unsigned n = 28, good = 0; good < 2u; --n) {
        if (!n) { found = pal ? LINES_50_NTSC << 16 | LINES_60 : LINES_50 << 16 | LINES_60_PAL; break; }
        const uint16_t line = lines[0]; const uint32_t start = util_ticks32();
        while (util_ticks32() - start < 1806336u / 8u) { }
        good = (uint16_t)(lines[0] - line) - (pal ? 832u : 838u) < 5u ? good + 1u : 0;
    }
    lines[2] = mode;
    return found;
}

static const char RESIDENT_SHARED[] = "RESIDENT: SHARED WITH MODULES", RESIDENT_LIBCD[] = "RESIDENT: REPLACED LIBCD CODE",
                  RESIDENT_WINDOW[] = "RESIDENT: LIBCD CODE + PSY-Q STACK RESERVE";
struct console_registers { uint16_t timer_count, timer_mode, timer_target, sio_mode, sio_ctrl, sio_baud; };
/* Everything up to the first look at a program. Leaves its results in g, about and the names; returns the boot program's place. */
EARLY static struct extent open_disc(struct console_registers *was) {
    unsigned request_slot = 1;
    int requested = take_request(&request_slot);   /* before 0x801f8000 is reused */
    *(volatile uint16_t *)0xbf801074 = 0;
    *(volatile uint32_t *)0xbf8010f0 = 0;
    for (unsigned i = 0; i < 7; ++i) *(volatile uint32_t *)(0xbf801088u + i * 16) = 0;
    *(volatile uint16_t *)0xbf801daa = 0;
    if (!BAR) screen_init();
    screen_bar_part(4);
    message(ONCE("MMCE GAME PATCHER"));
    stage(ONCE("Opening the disc"));
    was->timer_count = *(volatile uint16_t *)0xbf801120; was->timer_mode = *(volatile uint16_t *)0xbf801124;
    was->timer_target = *(volatile uint16_t *)0xbf801128;
    was->sio_mode = *(volatile uint16_t *)0xbf801048; was->sio_ctrl = *(volatile uint16_t *)0xbf80104a;
    was->sio_baud = *(volatile uint16_t *)0xbf80104e;
    util_time_init(); sio_init();
#ifdef PV2_TEST_CUE
    serial_ready = 1;
#endif
    mmce_fs_set_read_ack(0, SIO_BLOCK_ACK_LAST); mmce_fs_set_read_ack(1, SIO_BLOCK_ACK_LAST);
    const sio_bus_t *bus = sio_bus_default(); unsigned slot = requested > 0 ? request_slot : 1;
    if (requested < 0 || (requested && !is_image(image_name))) die(ONCE("INVALID LAUNCH REQUEST"));
    launched_by_suite = requested > 0;
    if (requested) message(ONCE("IMAGE FROM LAUNCH REQUEST"));
    else {
        int found = find_image(bus, slot);
        if (!found) { slot = 0; found = find_image(bus, slot); }
        if (found == -2) die(ONCE("MULTIPLE IMAGES - NAME ONE GAME.MMCD"));
        if (found < 0) die(ONCE("MMCE ROOT DIRECTORY READ FAILED"));
        if (!found) die(ONCE("NO .MMCD AT EITHER MMCE ROOT"));
    }
    hex_message(ONCE("MMCE CONNECTOR INDEX "), slot); message(image_name);
    release_stale_handles(bus, slot);
    struct file image = {bus, slot, 0}; uint32_t length;
    struct sector_layout sectors;
    int disc_mode = mount_image(bus, slot, &image, &sectors, &length);
    struct extent exe;
    if (read_cnf(cnf_text, CNF_TEXT_BYTES)) die(ONCE("ISO SYSTEM.CNF READ FAILED"));
    parse_game_conf(cnf_text);
    /* Game ID as the transmission protocol specifies it: the whole BOOT value
       ("cdrom:\\SLUS_000.03;1"); devices derive the title ID themselves. */
    if (mmce_game_id_from_cnf(cnf_text, game_id, sizeof game_id)) game_id[0] = 0;
    if (boot_parse(cnf_text, boot_name, sizeof boot_name) || iso_find(&disc, boot_name, &exe)) die(ONCE("ISO BOOT EXE NOT FOUND"));
    about.region = boot_region(boot_name);
    const uint32_t pal = about.region == 0x45454353u;   /* "SCEE" */
    screen_mode(pal);      /* early: the clock may need a second, and a TV finds the game's picture sooner */
    message(boot_name);
    /* Game ID now: a resulting memory-card switch interrupts the card and, on
     * firmware before protocol 1.0, closes every MMCE handle, so remount before
     * anything else opens. */
#ifdef PV2_NO_GAME_ID
    if (1) message(ONCE("GAME ID DISABLED (BUILD)"));
#else
    stage(ONCE("Choosing the memory card"));
    if (!game_id[0]) message(game_id_state = "GAME ID: THE DISC HAS NONE");
    else if (pv2_set_game_id(bus, slot, game_id)) warn(WARN_GAME_ID);
#endif
    else {
        unsigned waited = 0;
        uint8_t a8, b8; uint32_t l32;
        for (; waited < SWITCH_WAIT; ++waited) {
            if (bus->wait_us) bus->wait_us(bus->ctx, 50000);
            int alive = disc_mode ? !pv2_disc_toc(bus, slot, disc_handle, 0, &a8, &b8, &l32) : !file_size(&image, &l32);
            if (!alive) break;
        }
        if (waited < SWITCH_WAIT) {
            unsigned pings = 0;
            while (pv2_ping(bus, slot) && pings < 500) { if (bus->wait_us) bus->wait_us(bus->ctx, 10000); ++pings; }
            if (pings >= 500) die(ONCE("MMCE DID NOT RETURN AFTER GAME ID"));
            if (bus->wait_us) bus->wait_us(bus->ctx, 300000);
            release_stale_handles(bus, slot);   /* since protocol 1.0 the disc stays mounted over the switch */
            disc_mode = mount_image(bus, slot, &image, &sectors, &length);
            message(game_id_state = "GAME ID: CARD SWITCHED, IMAGE REMOUNTED");
        } else {
            message(game_id_state = "GAME ID: SENT, NO CARD SWITCH");
        }
    }
    stage(ONCE("Measuring the card's speed"));
    if (disc_mode) find_bursts(bus, slot, exe.lba);   /* first: with them the reference data of the calibration comes at once */
    uint32_t baud = calibrate(&image, sectors, exe);
    pv2_disc_use_bursts(g.burst, g.burst_ladder, (uint16_t)baud);
    check_payload_file(bus, slot);
    g.disc_mode = disc_mode; g.slot = slot; g.fd = image.fd; g.stride = sectors.stride;
    g.offset = sectors.offset; g.baud = baud; g.length = length; g.bus = bus; g.pack_fd = 0xff; g.data_fd = 0xff;
    open_data_track();
#ifndef PV2_NO_OVERLAY
    g.overlay = g.data_fd != 0xff && !no_overlay();
#endif
    g.sound_map = find_sound_map();
    g.music = g.sound_map && g.burst && burst_sound(bus, slot, g.burst, g.burst_ladder, (uint16_t)baud, reread + 2048);
    message(!g.sound_map ? ONCE("DISC SOUND: SILENT, NO SOUND MAP") : g.music ? ONCE("DISC SOUND: PLAYED BY THE CD CONTROLLER") :
            ONCE("DISC SOUND: PLAYED BY THE CD CONTROLLER, NO AUDIO TRACKS"));
    g.sector_lines = sector_lines(pal);
    if (g.sector_lines != LINES_USUAL) hex_message(ONCE("LINES IN A SOUND SECTOR "), g.sector_lines);
    message(g.overlay ? ONCE("PATCHED SECTORS: SERVED BY THE MMCE") : ONCE("PATCHED SECTORS: REDIRECTED ON THE PS1"));
    hex_message(ONCE("DISC BURST PROBE "), g.burst);
    for (uint32_t i = 0; i < LADDER_WORDS; ++i) hex_message(ONCE("DISC BURST RATES "), ladder_word(i));
    /* SetConf before the module scan: it rebuilds the kernel tables, and the
     * module residents' kernel RAM must be judged on that state like the
     * boot EXE's (Dead or Alive, EVENT 16h: module placed at 0x8000e900,
     * which the boot check after SetConf no longer saw free). */
    apply_game_conf();
    look_at_discs();
    if (several_discs()) identify_boot(exe);
    return exe;
}
void launcher_main(void) {
    struct console_registers was;
    struct extent exe = open_disc(&was);
    __builtin_memset(__early_start, 0, (size_t)(__plan_end - __early_start));   /* the EARLY functions are gone */
    const sio_bus_t *bus = g.bus; uint32_t baud = g.baud;
    const struct reader source = {read_program, &exe, program_size(exe)};
    struct exe_header h;
    struct pv2_target boot_target; const char *why = 0;
    uint32_t packed = 0, all_warnings = 0, new_warnings = 0, usable = 0;
    const uint32_t early_warnings = warnings;
    for (int assume = 1, wrong = 1; wrong; assume = 0) {
        /* Disc 1 last: its program is the one that runs. */
        all_warnings = new_warnings = usable = wrong = 0;
        for (unsigned number = several_discs() ? DISCS : 1u; number; --number) {
            if (!(discs.usable >> number & 1u)) continue;
            go_to_disc(number);
            if (several_discs()) hex_message("PREPARING DISC ", number);
            warnings = early_warnings; known_warnings = 0;
            why = patch_disc(number, number == 1 ? exe : boot_extent(), &source, &h, &boot_target, &packed, &baud, assume);
            if (why && number > 1) { message(why); continue; }
            const uint32_t guard = prepared[number].how & ASSUMED ? prepared[number].seal.guard : guarded_modules();
            prepared[number].seal = (struct pv2_disc_seal){{boot_id[0], boot_id[1]}, boot_places, guard};
            prepared[number].room = boot_room;
            if (number > 1) start_pack(guard);
            usable |= 1u << number;
            all_warnings |= warnings; new_warnings |= warnings & ~known_warnings;
        }
        for (unsigned n = 2; n <= DISCS && !why; ++n) {
            if (!(usable >> n & 1u) || !(prepared[n].how & ASSUMED)) continue;
            if ((prepared[n].how & PLAIN) && !redirect.count) prepared[n].seal.places = boot_places;
            if (prepared[n].seal.places != boot_places) wrong = 1;
        }
        if (wrong) { message("FURTHER DISCS AGAIN, WITH THE BOOT EXE"); clear_kernel_ram(); }
    }
    warnings = all_warnings;
    if (why) die(why);
    const int from_pack = packed < redirect.count;
    uint32_t start_at = 0, start_block[START_WORDS];
    if (!from_pack) {
        message(boot_target.shared ? RESIDENT_SHARED : boot_target.in_libcd ? RESIDENT_LIBCD : RESIDENT_WINDOW);
        patch_image words = {h.base, h.size / 4u, (const uint32_t *)(uintptr_t)exe_load, 1, 0, 0};
        enum p2_commit_result cr = p2_guarded_commit(&words, &plan, commit_record(), &commit_ops);
        if (cr != P2_COMMIT_OK) { hex_message("COMMIT RESULT ", cr); die("GUARDED COMMIT FAILED"); }
    }
    hex_message("LIVE IMAGE FD ", g.fd);
    if (redirect.count || several_discs()) { start_pack(prepared[1].seal.guard); keep_boot_image(boot_room); }
    if (several_discs()) link_discs(usable);
    if (from_pack) start_at = load_packed(packed, start_block);
    /* Summary. The game starts at once unless there is a warning to read. */
    screen_clear();
    message("PATCHED IN RAM - SUMMARY");
    message(boot_name);
    message(g.disc_mode ? "READS: MMCE DISC MOUNT (SECTOR READS)" : "READS: IMAGE FILE (BYTE READS)");
    hex_message("SIO BAUD RELOAD ", baud);
    if (from_pack) message("LARGE BOOT EXE: STARTS FROM THE PACK");
    else {
        if (g.burst) message(boot_target.burst ? "DISC BURSTS: ON" : "DISC BURSTS: NO ROOM");
        message(boot_target.shared ? RESIDENT_SHARED : boot_target.in_libcd ? RESIDENT_LIBCD : RESIDENT_WINDOW);
        message(boot_target.idle ? "VSYNC IDLE POLL: ON" : "VSYNC IDLE POLL: OFF (NO KNOWN VSYNC WAIT)");
        if (boot_target.stream) message("STREAMING: ON (VBLANK IRQ + IDLE)");
        hex_message("KERNEL RAM AVAILABLE, BYTES ", kernel_bytes);
    }
    hex_message("MODULES IN PACK ", redirect.count);
    message(game_id_state);
    for (unsigned i = 0; i < WARN_COUNT; ++i) if (warnings >> i & 1u) message(warning_text[i]);
    new_warnings |= warnings & ~all_warnings;
    const unsigned pause = BAR ? 0 : new_warnings ? 4 : warnings ? 1 : 0;
    screen_bar.now = screen_bar.limit = SCREEN_BAR;
    stage(BAR ? "Starting the game" : pause == 4 ? "STARTING GAME IN 4 S - SEE WARNING" : "STARTING GAME");
    for (unsigned i = 0; i < 20u * pause && bus->wait_us; ++i) bus->wait_us(bus->ctx, 50000);
    *(volatile uint16_t *)0xbf80104a = 0x10; *(volatile uint32_t *)0xbf801070 = ~128u;
    *(volatile uint16_t *)0xbf801048 = was.sio_mode; *(volatile uint16_t *)0xbf80104e = was.sio_baud;
    *(volatile uint16_t *)0xbf80104a = was.sio_ctrl & ~0x12u;
    *(volatile uint16_t *)0xbf801124 = was.timer_mode; *(volatile uint16_t *)0xbf801128 = was.timer_target;
    *(volatile uint16_t *)0xbf801120 = was.timer_count;
    /* The BIOS boot ignores the EXE header's stack fields: it starts the boot
     * EXE with $sp = SYSTEM.CNF STACK (default 0x801fff00), pv2_boot_header_parse does not
     * look at them. Rayman 2 (USA)
     * keeps that $sp (0x801f8600, just above its BSS) and crashed when started
     * at the header default 0x801ffff0. */
    /* Games follow null pointers. On a console the first word of RAM is 3 by then: the kernel puts a
     * copy of its exception vector there, and the BIOS' CD functions write over it. Dead or Alive
     * takes the word for a pointer to a list, wherever a costume has none: at 3 is a zero,
     * at 0x3c1a0000 nothing. */
    *(volatile uint32_t *)0xa0000000 = 3u;
    if (from_pack) leave(start_at, start_block);
    h.stack = cnf_stack;
    start_boot(&h, boot_target.high);
}
