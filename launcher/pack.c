/* The module pack: every other PS-X EXE of the disc, patched on the PS1 and kept in the disc image (blob PV2P), with
 * an index that lets a later start use it again (blob PV2I).
 *
 * The pack is a disc overlay (ps1-mmce-disc.md, SET_DISC_OVERLAY): a table of runs of sectors, the modules by name,
 * the module starter, then those sectors and each module's record. With firmware that serves overlays it holds only
 * the sectors that patching changed, and every read of the disc sees them. Other firmware ignores the table: every
 * sector of a module is stored, and the residents redirect their reads to the pack.
 *
 * A boot EXE that the launcher cannot load beside itself is started from the pack too (BOOT_PACKED). */
#include "launcher.h"
#include "mmce_disc.h"
#include "calibration.h"
struct pv2_redirect redirect;
uint8_t entry_module[PV2_MODULES] __attribute__((aligned(4)));   /* words of the index */
struct module modules[PV2_MODULES];
uint32_t module_count;
enum { PROGRAMS_MAX = 255 };
uint32_t module_seg[PV2_MODULES][PV2_SEGMENTS];
#define value_at VALUES.at
#define value_behind VALUES.behind
static uint32_t pack_warnings;   /* those of the pack in use (WARN_PACK_BITS) */
uint32_t known_warnings;
uint32_t boot_room;       /* pack offset of BOOT_ROOM bytes for the boot_image, 0: no module may return */
static struct pv2_range boot_zeros;   /* BOOT_PACKED: sectors of its text that were not in memory, all zeros */
#define BOOT_ROOM 32768u
static struct pv2_range boot_text;
static uint32_t beside_count;                 /* modules without libcd calls that leave the boot EXE's text alone */

#define MODULE_SCRATCH 0x80010000u  /* free until the boot EXE is loaded */
#define MODULE_LIMIT 0x801c0000u
/* The ISO walk runs before any module or the boot EXE is read, so its two
 * sector buffers use the top of the (still free) module scratch area. */
#define dir_buffer ((uint8_t *)(uintptr_t)(MODULE_LIMIT - 4096u))
#define exe_head ((uint8_t *)(uintptr_t)(MODULE_LIMIT - 2048u))

/* Below the two buffers: the head of the pack, and a mark or
 * sum for every sector of the module being patched. */
/* What the residents of the pack must hold on a start: handles, speed, the exception vector. */
struct start_values { struct mmce_config config; uint32_t session[PV2_SESSION_BYTES / 4u], vector[4]; };
#define START_VALUES (sizeof(struct start_values) / 4u)
struct pack_run { uint32_t first; uint16_t count, data; };
#define RUNS 254u              /* the table is one sector */
#define MODULE_RUNS 24u        /* the most for one module: every piece makes its loading a little slower */
/* Groups of sectors: each program with segments its own (they are shared out again if there are more, and
 * a guard is then for all of a group), refused ones, and what is never guarded: the head and whole programs. */
#define SEGMENT_GROUPS 30u
#define REFUSED_GROUP 30u
#define HEAD_GROUP 31u
#define NO_DATA 0xffffu
#define OVERLAY_CONFLICT UINT32_MAX
struct pack_head { uint8_t magic[4]; uint32_t runs, data, crc; struct pack_run run[RUNS]; struct start_values values; uint32_t zero[(PV2_PACK_IMAGES - 16u - 8u * RUNS) / 4u - START_VALUES];
                   struct pv2_resident_image image[PV2_IMAGES]; struct pv2_disc_record disc; struct pv2_module_names names;
                   struct pv2_module_start starts[PV2_MODULES]; };
#define head_buffer (*(struct pack_head *)(uintptr_t)(MODULE_LIMIT - 12288u))
_Static_assert(sizeof(struct pack_head) == PV2_PACK_HEAD && PV2_PACK_HEAD <= PV2_PACK_STARTER && offsetof(struct pack_head, names) == PV2_PACK_NAMES &&
               offsetof(struct pack_head, starts) == PV2_PACK_STARTS && PV2_PACK_WINDOW <= PV2_PACK_DISC &&
               offsetof(struct pack_head, image) == PV2_PACK_IMAGES && offsetof(struct pack_head, disc) == PV2_PACK_DISC, "pack head");
_Static_assert(sizeof(struct pack_head) <= 8192u && offsetof(struct pack_head, values) == 2048u, "pack buffers");
#define sector_sum ((uint32_t (*)[2])(uintptr_t)(MODULE_LIMIT - 20480u))
#define STAGE_LIMIT PACK_BUFFERS
_Static_assert(STAGE_LIMIT == MODULE_LIMIT - 20480u, "pack buffers");
static uint32_t run_count, segment_groups;

static int read_sectors(uint32_t lba, uint32_t bytes, uint8_t *dst) {
    struct extent e = {lba, bytes};
    return iso_read(&disc, e, 0, dst, bytes);
}
static int set_overlay(const char tag[4], uint32_t guard) {
    uint8_t result = 0xff;
    return mmce_fs_set_disc_overlay(g.bus, g.slot, disc_handle, tag, guard, &result) || result ? -1 : 0;
}
#define HANDED_TAG "EEXE"
/* Some boot programs unpack the real one and jump to it. The PC has done that for the image, and the blob UEXE has
 * what was inside (ps1-mmce-image.md): that is analysed, patched and started. 1: the program at sector `lba` is one,
 * `inside` is its entry, `f` the open blob. */
static struct { uint32_t lba, at, bytes, crc; } inside;
static int find_inside(uint32_t lba, struct file *f) {
    uint32_t count = 0;
    *f = (struct file){g.bus, g.slot, 0};
    if (HANDED(lba)) {   /* the blob EEXE: at is the sector where the overlay of that name shows it */
        if (open_blob(HANDED_TAG, MMCE_FS_BLOB_READ, &f->fd)) return 0;
        if (read_file(f, 1024u + 16u * (lba - FIRST_HANDED), &inside, sizeof inside) || close_file(f)) goto bad;
        return inside.bytes != 0;
    }
    if (open_blob("UEXE", MMCE_FS_BLOB_READ, &f->fd)) return 0;
    if (read_file(f, 0, &count, 4) || count > PROGRAMS_MAX) goto bad;
    for (uint32_t i = 0; i < count; ++i) {
        if (read_file(f, 4u + 16u * i, &inside, sizeof inside)) goto bad;
        if (inside.lba == lba) return 1;
    }
    close_file(f);
    return 0;
bad:
    die("UNPACKED PROGRAMS UNREADABLE");
}
/* Programs without a PS-X EXE header, which another program loads and jumps to: the PC has found them, their places
 * and their start-up code (0: a part of a program), and the blob REXE lists them (ps1-mmce-image.md). Here each of
 * them begins with a header like any other, in place of the sector before the file: nothing else must touch that one. */
struct raw_program { uint32_t lba, bytes, to, entry; };
#define RAW_MAX ((2048u - 4u) / sizeof(struct raw_program))
static uint32_t raw_count;
static __attribute__((noinline)) int find_raw(uint32_t lba, struct raw_program *raw) {
    struct file f = {g.bus, g.slot, 0};
    int found = 0;
    if (!raw_count) return 0;
    if (open_blob("REXE", MMCE_FS_BLOB_READ, &f.fd)) die("PROGRAM LIST UNREADABLE");
    for (uint32_t i = 0; i < raw_count && !found; ++i) {
        if (read_file(&f, 4u + sizeof *raw * i, raw, sizeof *raw)) die("PROGRAM LIST UNREADABLE");
        found = raw->lba == lba + 1u;
    }
    close_file(&f);
    return found;
}
/* Reads from a program of the disc, header included (struct reader). */
int read_program(void *extent, uint32_t at, void *dst, uint32_t bytes) {
    struct extent *e = extent;
    struct file f;
    struct raw_program raw;
    if (!at && bytes >= 2048u && find_raw(e->lba, &raw)) {
        uint32_t *w = dst;
        __builtin_memset(w, 0, 2048u);
        w[0] = 0x582d5350u; w[1] = 0x45584520u;       /* "PS-X EXE" */
        w[4] = raw.entry; w[6] = raw.to; w[7] = raw.bytes & ~3u;
        at = 2048; dst = w + 512; bytes -= 2048u;
        if (!bytes) return 0;
    }
    if (!find_inside(e->lba, &f)) return iso_read(&disc, *e, at, dst, bytes);
    if (HANDED(e->lba)) {
        const int bad = set_overlay(HANDED_TAG, 0) || iso_read(&disc, (struct extent){inside.at, inside.bytes}, at, dst, bytes);
        return no_overlay() || bad;
    }
    const int bad = read_file(&f, inside.at + at, dst, bytes);
    return close_file(&f) || bad;
}
uint32_t program_size(struct extent e) {
    struct file f;
    if (!find_inside(e.lba, &f)) return e.size;
    close_file(&f);
    hex_message("PROGRAM UNPACKED ON THE PC, LBA ", e.lba);
    return inside.bytes;
}
/* pv2_name_hash over a directory record's name. */
static uint32_t hash_name(uint32_t h, const uint8_t *name, uint32_t len) {
    for (uint32_t i = 0; i < len && name[i] != ';'; ++i) h = pv2_name_hash(h, name[i]);
    return h;
}
/* A copy of the boot EXE on the disc (PSX.EXE of many demo discs): same size, same first sector, same samples at 1/4,
 * 1/2, 3/4 and the last sector. */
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
/* Directory walk: every file that may be a module, and a hash of every directory sector read. The hash is the key of
 * the module list in the index, which spares reading all the headers again (16 s for the 466 files of Need for Speed
 * III). */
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
/* 1 if sector `lba` holds data: inside the disc and not on an audio track. A directory may name a file on an audio
 * track (Castlevania SotN); it cannot be read as data and is no PS-X EXE. */
static int data_sector(uint32_t lba) {
    uint32_t t = 0;
    while (t + 1u < about.tracks && about.track_lba[t + 1u] <= lba) ++t;
    return lba < about.leadout && about.track_type[t] != 0;
}
/* Bounded breadth walk of the ISO tree collecting files that may be PS-X EXEs. Some directories are said to be longer
 * than they are, and what follows is of any kind (All Star Racing 2, Truck Racing, MLB 2005): directories in there may lie outside the disc. */
#define QUEUE 32u
#define queue ((struct candidate *)(uintptr_t)MODULE_SCRATCH)
static void walk_directories(void) {
    uint32_t head = 0, tail = 0, seen = 0;
    candidate_count = 0; dir_hash[0] = 2166136261u; dir_hash[1] = 0x9747b28cu;
    if (read_sectors(16, 2048, dir_buffer) || dir_buffer[1] != 'C') die("ISO VOLUME DESCRIPTOR READ FAILED");
    queue[tail++] = (struct candidate){le32(dir_buffer + 156 + 2), le32(dir_buffer + 156 + 10), PV2_NAME_HASH_START};
    while (head < tail && seen < 2048) {
        const uint32_t lba = queue[head].lba, size = queue[head].size, prefix = queue[head].hash;
        ++head;
        for (uint32_t s = 0; s * 2048u < size && s < 64 && data_sector(lba + s); ++s) {
            if (read_sectors(lba + s, 2048, dir_buffer)) die("ISO DIRECTORY READ FAILED");
            dir_hash_add(lba + s, dir_buffer);
            for (uint32_t pos = 0; pos < 2048 && dir_buffer[pos]; pos += dir_buffer[pos], ++seen) {
                const uint8_t *r = dir_buffer + pos;
                uint32_t elba = le32(r + 2), esize = le32(r + 10);
                if (r[32] == 1 && (r[33] == 0 || r[33] == 1)) continue;
                if (r[25] & 2) {
                    if (tail < QUEUE)
                        queue[tail++] = (struct candidate){elba, esize, pv2_name_hash(hash_name(prefix, r + 33, r[32]), '\\')};
                    continue;
                }
                if (esize < 4096 || candidate_count >= CANDIDATE_MAX) continue;
                CANDIDATES[candidate_count++] = (struct candidate){elba, esize, hash_name(prefix, r + 33, r[32])};
            }
        }
    }
}
/* The image's list of all programs (blob PEXE, ps1-mmce-image.md; older images have none). It has those that no
 * directory names, as games keep some in archive files (Dead or Alive). And the header of a file that is not in the
 * list need not be read. */
#define programs ((uint32_t *)(uintptr_t)(MODULE_SCRATCH + 4096u))   /* count, then LBA and bytes of each */
static uint32_t program_count;
#define raw_list ((uint32_t *)(uintptr_t)(MODULE_SCRATCH + 6144u))   /* count, then a struct raw_program each */
static uint32_t listed_program(uint32_t lba) {   /* how often; the boot program is twice in the list if it starts itself again */
    uint32_t n = 0;
    for (uint32_t i = 0; i < program_count; ++i) n += programs[1u + 2u * i] == lba;
    return n;
}
static void read_programs(void) {
    struct file f = {g.bus, g.slot, 0};
    uint32_t hidden = 0;
    program_count = raw_count = 0;
    if (!open_blob("UEXE", MMCE_FS_BLOB_READ, &f.fd)) {
        if (read_file(&f, 0, dir_buffer, 2048) || close_file(&f)) die("UNPACKED PROGRAMS UNREADABLE");
        dir_hash_add(0, dir_buffer);
    }
    if (g.overlay && !open_blob("REXE", MMCE_FS_BLOB_READ, &f.fd)) {
        if (read_file(&f, 0, raw_list, 2048) || close_file(&f) || raw_list[0] > RAW_MAX) die("PROGRAM LIST UNREADABLE");
        dir_hash_add(1, (const uint8_t *)raw_list);
        raw_count = raw_list[0];
        if (raw_count) hex_message("PROGRAMS WITHOUT A HEADER ", raw_count);
    }
    if (open_blob("PEXE", MMCE_FS_BLOB_READ, &f.fd)) return;
    const int bad = read_file(&f, 0, programs, 4) || programs[0] > PROGRAMS_MAX || read_file(&f, 4, programs + 1, 8u * programs[0]);
    close_file(&f);
    if (bad) { message("PROGRAM LIST UNREADABLE"); return; }
    for (uint32_t i = 0; i < programs[0]; ++i) {
        const uint32_t lba = programs[1u + 2u * i], size = programs[2u + 2u * i];
        uint32_t c = 0;
        dir_hash[0] = ((dir_hash[0] ^ lba) * 16777619u ^ size) * 16777619u; dir_hash[1] += lba * 0x5bd1e995u ^ size;
        while (c < candidate_count && CANDIDATES[c].lba != lba) ++c;
        if (c < candidate_count || c == CANDIDATE_MAX || !size) continue;   /* size 0: no program's addresses */
        CANDIDATES[candidate_count++] = (struct candidate){lba, size, 0};
        ++hidden;
    }
    if (programs[0] < PROGRAMS_MAX) program_count = programs[0];   /* complete */
    if (hidden) hex_message("PROGRAMS THAT NO DIRECTORY NAMES ", hidden);
}
static struct pv2_range text_of(const uint8_t *head) {
    const uint32_t to = pv2_kuseg_fold(le32(head + 0x18));
    return (struct pv2_range){to, to + le32(head + 0x1c)};
}
/* Its header is in exe_head, as the disc has it. */
static void add_module(const struct candidate *k, uint32_t boot, uint32_t limit) {
    /* An EXE beyond the limit would be read unpatched from the
     * disc: say so (it is not served from the pack). */
    if (module_count >= limit) { hex_message("LBA ", k->lba); warn(WARN_LIMIT); return; }
    modules[module_count] = (struct module){k->lba, k->size, k->hash, boot};
    struct pv2_range *text = &module_text[module_count++];
    struct extent e = {k->lba, k->size};
    *text = text_of(exe_head);
    /* What is inside a packed one goes elsewhere, but both must have room. */
    if (read_program(&e, 0, exe_head, 2048)) die("ISO FILE HEADER READ FAILED");
    const struct pv2_range in = text_of(exe_head);
    if (in.start < text->start) text->start = in.start;
    if (in.end > text->end) text->end = in.end;
}
/* Reads the header of every candidate: the PS-X EXE files are the modules. On a disc that has some, the boot EXE and
 * its copies are modules too, as a program may start it again (the menu of a demo disc). They come last, the boot EXE
 * at the very end. On a disc without others it is one only if it starts itself (Jade Cocoon). */
static void find_modules(struct extent boot) {
    enum { COPIES = 3 };
    const uint32_t boot_lba = boot.lba;
    struct candidate again[COPIES], self = {boot.lba, boot.size, 0};
    uint32_t boot_size = 0, copies = 0, others = 0, packed = 0, listed = 0;
    module_count = 0; boot_again = 0; beside_count = 0;
    boot_text = (struct pv2_range){0, 0};
    if (!read_sectors(boot_lba, 2048, exe_head) && exe_head[0] == 'P' && exe_head[1] == 'S' && exe_head[2] == '-') {
        boot_size = 2048u + le32(exe_head + 0x1c);   /* file size as the directory states it (whole sectors) */
        struct exe_header h; uint32_t load;
        if (read_program(&boot, 0, exe_head, 2048)) die("ISO FILE HEADER READ FAILED");
        boot_text = text_of(exe_head);
        packed = pv2_boot_header_parse(exe_head, program_size(boot), &h, &load) != 0;
#ifdef PV2_FORCE_PACKED_BOOT   /* test builds: exercise that start with any EXE */
        packed = 1;
#endif
    }
    const uint32_t most = g.overlay ? PV2_MODULES : PV2_REDIRECTS, limit = most - packed;
    for (uint32_t c = 0; c < candidate_count; ++c) {
        struct candidate k = CANDIDATES[c];
        if (k.lba == boot_lba) { self = k; listed = 1; continue; }
        if (program_count && !listed_program(k.lba)) continue;
        if (boot_size && boot_copy(k.lba, k.size, boot_lba, boot_size)) {
            ++others;
            if (copies < COPIES) again[copies++] = k;
            else warn(WARN_LIMIT);
            continue;
        }
        if (!data_sector(k.lba)) continue;   /* CD-DA or beyond the disc: not a module */
        /* Only PS-X EXE files count toward the module limit. */
        const uint8_t *head = exe_head;
        if (pv2_disc_read(g.bus, g.slot, disc_handle, k.lba, 0, exe_head) && read_sectors(k.lba, 2048, exe_head)) {   /* 256 bytes are enough */
            hex_message("FILE HEADER READ FAILED AT LBA ", k.lba);
            die("ISO FILE HEADER READ FAILED");
        }
        if (head[0] != 'P' || head[1] != 'S' || head[2] != '-' ||
            head[3] != 'X' || head[5] != 'E' || head[6] != 'X' || head[7] != 'E')
            continue;
        add_module(&k, 0, limit); ++others;
    }
    for (uint32_t i = 0; i < raw_count; ++i, ++others) {
        struct candidate k = {raw_list[1u + 4u * i] - 1u, 2048u + raw_list[2u + 4u * i], 0};
        struct extent e = {k.lba, k.size};
        if (read_program(&e, 0, exe_head, 2048)) die("ISO FILE HEADER READ FAILED");
        add_module(&k, 0, limit);
    }
    struct file f;
    for (struct extent e = {FIRST_HANDED, 0}; g.overlay && find_inside(e.lba, &f); ++e.lba) {
        const struct candidate k = {e.lba, inside.bytes, inside.crc};
        if (read_program(&e, 0, exe_head, 2048)) die("UNPACKED PROGRAMS UNREADABLE");
        add_module(&k, 0, limit);
    }
    const uint32_t itself = listed_program(boot_lba) >= 2u;
    if (!(others | packed | itself)) return;
    if (!boot_size) return;
    for (uint32_t c = 0; c <= copies; ++c) {
        if (c == copies && !(listed | packed)) break;
        if (read_sectors(boot_lba, 2048, exe_head)) die("ISO FILE HEADER READ FAILED");
        if (c < copies) add_module(&again[c], BOOT_AGAIN, limit);
        else { add_module(&self, packed ? BOOT_PACKED : BOOT_AGAIN, most); boot_again = itself ? 2 : 1; }
    }
}
/* The index keeps the module list and the redirect table of a finished pack. It counts only if the directory sectors
 * (hash), the boot EXE, the read mode and the launcher build (hash of its code, tables and payload) are the same. It
 * is emptied before a pack is built and written last. A file that became a PS-X EXE without a change of its directory
 * record would be missed; the record has size and date. */
#define INDEX_STATE(X) \
    X(module_count) X(modules) X(redirect) X(entry_module) X(VALUES) X(module_seg) \
    X(pack_warnings) X(boot_room) X(boot_zeros) X(shared_count) X(shared) X(share_kfree_known) X(share_kfree_count) X(share_kfree) X(boot_places) X(kernel_moved)
static struct pv2_pack_index { uint32_t magic, build, console, boot_lba, dir_hash[2], kernel_key, sum[2]; } pack_index;   /* sum: of the state behind it */
enum { PACK_OVERLAY = 8u, PACK_OVERLAY_CONFLICT = 1u << 19 };
#define PART(x) {&x, sizeof x},
static const struct { void *at; uint32_t bytes; } index_part[] = {INDEX_STATE(PART)};
#undef PART
#define INDEX_PARTS (sizeof index_part / sizeof index_part[0])
extern const uint32_t __code_start[], __code_end[];
uint32_t launcher_build_id(void) {
    static uint32_t h;
    if (h) return h;
    h = 2166136261u;
    h = (h ^ payload_sum[0]) * 16777619u; h = (h ^ payload_sum[1]) * 16777619u;
    for (const uint32_t *w = __code_start; w < __code_end; ++w) { h = (h ^ *w) * 16777619u; h ^= h >> 13; }
    return h;
}
static int load_pack_index(void) {
    struct file f = {g.bus, g.slot, 0};
    struct pv2_pack_index is;
    uint32_t sum[2] = SUM_START(0), at = sizeof is;
    if (open_blob("PV2I", MMCE_FS_BLOB_READ, &f.fd)) return 0;
    int bad = read_file(&f, 0, &is, sizeof is);
    if (bad) { close_file(&f); return 0; }
    const int fallback = (pack_index.console & PACK_OVERLAY) &&
        is.console == ((pack_index.console & ~PACK_OVERLAY) | PACK_OVERLAY_CONFLICT);
    if (fallback) is.console = pack_index.console;
    for (uint32_t i = 0; i < offsetof(struct pv2_pack_index, sum) / 4u; ++i) if (((uint32_t *)&is)[i] != ((uint32_t *)&pack_index)[i]) bad = 1;
    if (bad) { close_file(&f); return 0; }
    for (uint32_t p = 0; p < INDEX_PARTS && !bad; at += index_part[p++].bytes) {
        bad = read_file(&f, at, index_part[p].at, index_part[p].bytes);
        sum_more(index_part[p].at, index_part[p].bytes, sum);
    }
    close_file(&f);
    if (!bad && sum[0] == is.sum[0] && sum[1] == is.sum[1]) {
        if (fallback) { g.overlay = 0; raw_count = 0; }
        warnings |= known_warnings = pack_warnings;
        return 1;
    }
    for (uint32_t p = 0; p < INDEX_PARTS; ++p)   /* as at the start */
        __builtin_memset(index_part[p].at, 0, index_part[p].bytes);
    return 0;
}
static void write_pack_index(int valid) {
    struct file f = {g.bus, g.slot, 0};
    int bad = open_blob("PV2I", MMCE_FS_BLOB_REPLACE, &f.fd);
    if (!bad && valid) {
        const uint32_t start[2] = SUM_START(0);
        pack_warnings = warnings & WARN_PACK_BITS;
        pack_index.sum[0] = start[0]; pack_index.sum[1] = start[1];
        for (uint32_t p = 0; p < INDEX_PARTS; ++p) sum_more(index_part[p].at, index_part[p].bytes, pack_index.sum);
        bad = write_all(f.fd, (const uint8_t *)&pack_index, sizeof pack_index);
        for (uint32_t p = 0; p < INDEX_PARTS && !bad; ++p) bad = write_all(f.fd, index_part[p].at, index_part[p].bytes);
    }
    if (bad || close_file(&f)) die("PACK INDEX WRITE FAILED");
}
static void wput32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void index_key(uint32_t boot_lba) {
    pack_index.magic = 0x49415650u;   /* the launcher build is part of the key */
    pack_index.build = launcher_build_id();
    pack_index.console = (g.data_fd != 0xff ? 2u : 0u) | (g.burst ? 4u : 0u) | (g.overlay ? PACK_OVERLAY : 0u) |
                          (several_discs() ? 16u : 0u) | (discs.subq ? 32u : 0u) | (g.sound_map ? 64u : 0u) | (g.music ? 128u : 0u) | discs.tracks << 8 | european() << 18 |
                          (g.sector_lines != LINES_USUAL ? (g.sector_lines & 0xffffu) == (LINES_USUAL & 0xffffu) ? 1u << 16 : 2u << 16 : 0u);
    pack_index.boot_lba = boot_lba; pack_index.dir_hash[0] = dir_hash[0]; pack_index.dir_hash[1] = dir_hash[1];
    pack_index.kernel_key = kernel_key();
}
static void open_pack(void) {
    uint8_t fd = 0;
    if (open_blob("PV2P", PACK_OPEN, &fd)) die("PACK OPEN FAILED");
    g.pack_fd = fd;
}
void pack_put(uint8_t fd, uint32_t at, const void *data, uint32_t bytes) {
    uint8_t result = 0xff; uint64_t pos = 0;
    if (!mmce_fs_seek_file(g.bus, g.slot, fd, at, 0, &pos, &result) && !result && pos == at && !write_all(fd, data, bytes)) return;
    hex_message("PACK WRITE AT ", at);
    hex_message("  ERROR ", write_fail);
    die("PACK WRITE FAILED");
}
static void forget_modules(void) {
    redirect.count = 0;
    __builtin_memset(module_seg, 0, sizeof module_seg);
    __builtin_memset(shared, 0, sizeof shared);
    __builtin_memset(&VALUES, 0, sizeof VALUES);
    boot_room = shared_count = share_kfree_known = share_kfree_count = segment_groups = 0;
    boot_zeros.start = boot_zeros.end = 0;
    for (uint32_t i = 0; i < PV2_IMAGES; ++i) head_buffer.image[i] = (struct pv2_resident_image){.sum = PV2_NO_IMAGE};
    warnings &= ~WARN_PACK_BITS;
    known_warnings = 0;
}

/* Two programs that can be in RAM together: the first does not begin where the second does or below, over it. */
static int apart(struct pv2_range a, struct pv2_range b) { return b.end && (a.start > b.start || a.end <= b.start); }
/* The record of a module (payload/starter.h) into `out`; returns its bytes. text, bytes: where its text is (the file
 * the texts are in), its size. The entry of a module with segments leads to the starter in its text, as CdRead brings
 * only the text. */
static uint32_t make_record(struct pv2_target *t, struct pv2_redirect_entry *e, const uint8_t *head, uint32_t text,
                            uint32_t bytes, uint8_t *out) {
    struct pv2_module_record *r = (struct pv2_module_record *)(void *)out;
    uint32_t at = sizeof *r, bss = le32(head + 0x28), bss_bytes = le32(head + 0x2c), stack = le32(head + 0x30);
    if (pv2_kuseg_fold(bss) - 0x80010000u >= 0x1f0000u || bss_bytes > 0x80200000u - pv2_kuseg_fold(bss)) bss_bytes = 0;
    *r = (struct pv2_module_record){.text = text, .to = pv2_kuseg_fold(le32(head + 0x18)), .bytes = bytes, .count = t->seg_count,
                                .bss = bss & ~3u, .bss_end = bss_bytes ? bss + bss_bytes : 0, .gp = le32(head + 0x14),
                                .sp = stack ? stack + le32(head + 0x34) : 0, .entry = le32(head + 0x10)};
    head_buffer.starts[t->index] = (struct pv2_module_start){.text = r->text, .to = r->to, .bytes = r->bytes, .bss = r->bss, .bss_end = r->bss_end,
                                                              .gp = r->gp, .sp = r->sp, .entry = r->entry};
    r->halt = t->halt_at;
    if (t->inside) {   /* its text is not in the file: the first segment */
        r->seg[0].to = t->base; r->seg[0].bytes = t->size;
        ++r->count;
        e->flags |= MODULE_SEGMENTS | MODULE_ENTRY;   /* pack_wrapper */
    }
    if (!t->seg_count) return at;
    for (uint32_t k = 0; k < t->seg_count; ++k) {
        uint32_t len = t->seg[k].end - t->seg[k].start;
        const uint8_t *from = at_target(t, t->seg[k].start);
        r->seg[k + (t->inside != 0)].to = t->seg[k].start; r->seg[k + (t->inside != 0)].bytes = len;
        for (uint32_t b = 0; b < len; ++b) out[at + b] = from[b];
        at += len;
        if (t->seg[k].start != K_LOAD_EXEC) module_seg[t->index][k] = seg_pack(t->seg[k]);   /* the BIOS's own word */
        hex_message(t->seg[k].start < 0x80010000u ? "MODULE RESIDENT KERNEL RAM " : "MODULE RESIDENT HIGH RAM ", t->seg[k].start);
    }
    e->flags |= MODULE_SEGMENTS;
    if (!t->starter_at) return at;
    r->back = t->back; r->notes = t->notes;
    read_starter(at_target(t, t->starter_at));   /* what was there is in the record now */
    uint8_t *entry = at_target(t, t->entry);
    r->word[0] = le32(entry); r->word[1] = le32(entry + 4u); r->patched = 1;
    patch_staged_pair((uint32_t *)(void *)entry, t->entry, 0x08000000u | ((t->starter_at >> 2) & 0x03ffffffu), 0);
    e->flags |= MODULE_ENTRY;
    if (t->back && (t->called || apart(module_text[t->index], boot_text))) e->flags |= MODULE_BACK;
    return at;
}

/* ---- the sectors of a module ---- */
static void add_run(uint32_t lba, uint32_t count, uint32_t group, uint32_t data) {
    if (run_count < RUNS) head_buffer.run[run_count] = (struct pack_run){lba | group << 24, (uint16_t)count, (uint16_t)data};
    ++run_count;
}
/* Two runs can share sectors only when the guard and the backing sector agree.
 * NO_DATA has no backing sector. Never compare the synthetic Exec runs here. */
static int run_conflict(const struct pack_run *a, const struct pack_run *b) {
    const uint32_t first = a->first & 0xffffffu, other = b->first & 0xffffffu;
    return first < other + b->count && other < first + a->count &&
           ((a->first ^ b->first) >> 24 ||
            (a->data == NO_DATA || b->data == NO_DATA ? a->data != b->data : a->data + other != b->data + first));
}
static int runs_fit(uint32_t before) {
    if (run_count >= RUNS) return 0;   /* one entry is still needed for the pack head */
    for (uint32_t i = before; i < run_count; ++i) {
        const struct pack_run *r = &head_buffer.run[i];
        const uint32_t first = r->first & 0xffffffu;
        if (!r->count || first < (PV2_PACK_MODULES - PV2_PACK_WINDOW) / 2048u ||
            first + r->count > about.leadout) return 0;
        for (uint32_t j = 0; j < before; ++j)
            if (run_conflict(r, &head_buffer.run[j])) return 0;
    }
    return 1;
}
/* Nobody reads this program. */
static __attribute__((noinline)) void refuse_sectors(struct pv2_redirect_entry *e) {
    struct raw_program raw;
    e->flags = MODULE_REFUSED | REFUSED_GROUP << 24;
    if (!g.overlay || HANDED(e->lba)) return;
    const uint32_t first = (uint32_t)find_raw(e->lba, &raw);
    if (e->count - first > UINT16_MAX) { run_count = RUNS; return; }
    add_run(e->lba + first, e->count - first, REFUSED_GROUP, NO_DATA);
}
/* A program's group, once its flags are known. */
static void set_group(struct pv2_redirect_entry *e) {
    e->flags |= (e->flags & MODULE_SEGMENTS ? segment_groups++ % SEGMENT_GROUPS : HEAD_GROUP) << 24;
}
/* Runs for the marked sectors (sector_sum[s][0]) of redirect entry `index`, whose data starts at pack_off; the others
 * too if all of it must be guarded. More unmarked sectors are taken along until the module's share of the table is
 * enough (one entry is kept for the head). Each of them is written to the card at about 23 KiB/s, so we choose the
 * smallest gap that fits. */
static int make_runs(uint32_t index, uint32_t sectors, uint32_t pack_off, uint32_t table) {
    const struct pv2_redirect_entry *e = &redirect.e[index];
    while (sectors > e->count) if (sector_sum[--sectors][0]) die("BOOT EXE LAYOUT UNSUPPORTED");
    const uint32_t handed = HANDED(e->lba), before = run_count;
    if (before + table >= RUNS) return -1;
    const uint32_t remaining = handed ? 1u : module_count - entry_module[index];
    const uint32_t free = RUNS - 1u - before - table, share = free / remaining;
    const uint32_t limit = handed ? PV2_CHANGED : MODULE_RUNS, most = share < limit ? share : limit;
    struct raw_program raw;
    const uint32_t first = (uint32_t)find_raw(e->lba, &raw);
    if (g.overlay && !handed) {
        /* The second sum is no longer needed. Mark earlier runs so coalescing cannot
         * turn a harmless gap into a second backing for an already claimed sector. */
        for (uint32_t s = first; s < sectors; ++s) sector_sum[s][1] = 0;
        for (uint32_t i = 0; i < before; ++i) {
            const struct pack_run *r = &head_buffer.run[i];
            const uint32_t lba = r->first & 0xffffffu, end = lba + r->count;
            uint32_t at = e->lba + first > lba ? e->lba + first : lba;
            for (; at < end && at - e->lba < sectors; ++at) sector_sum[at - e->lba][1] = 1;
        }
    }
    /* A larger gap can only reduce the run count. Try the usual two-sector distance first,
     * then find the smallest workable distance. The final candidate can borrow unused quota
     * for the minimum number of runs, with one slot left for each remaining module. */
    const uint32_t extra = free >= remaining - 1u ? free - (remaining - 1u) : 0;
    for (uint32_t lo = 2, hi = sectors + 2u, gap = lo;; gap = lo + ((hi - lo) >> 1)) {
        const uint32_t budget = gap <= sectors ? most : extra < limit ? extra : limit;
        uint32_t data = pack_off / 2048u;
        run_count = before;
        for (uint32_t s = first, end; s < sectors; s = end) {
            uint32_t marked = sector_sum[s][0], last = s;
            for (end = s + 1u; end < sectors && end - last <= (marked ? gap : 1u); ++end) {
                if ((sector_sum[end][0] != 0) == (marked != 0)) last = end;
                else if (marked && g.overlay && !handed && sector_sum[end][1]) break;
            }
            end = last + 1u;
            if (marked) {
                data += handed && !((run_count - before) % PV2_SEGMENTS);   /* put_places */
                add_run(e->lba + s, end - s, MODULE_GROUP(e->flags), data); data += end - s;
            } else if (!handed && e->flags & MODULE_SEGMENTS) add_run(e->lba + s, end - s, MODULE_GROUP(e->flags), NO_DATA);
            if (run_count - before > budget) break;
        }
        if (run_count - before > budget) {
            if (gap == hi) return -1;
            lo = gap + 1u;
            continue;
        }
        if (gap != lo) { hi = gap; continue; }
        if (data > NO_DATA) return -1;
        if (table) {
            if (data >= NO_DATA) return -1;
            add_run(e->lba - 1u, 1, HEAD_GROUP, data);   /* reserve and check the archive checksum sector */
        }
        if (g.overlay && !handed && !runs_fit(before)) return -1;
        run_count -= table;   /* put_table emits the run after the module sectors */
        return 0;
    }
}
/* Pack offset of a module_file_off, 0: none. */
static uint32_t pack_offset(const struct pv2_redirect_entry *e, uint32_t off) {
    if (off & IN_RECORD) return e->record + (off & ~IN_RECORD);
    uint32_t lba = e->lba + off / 2048u;
    for (uint32_t i = 0; off && i < run_count; ++i) {
        const struct pack_run *r = &head_buffer.run[i];
        uint32_t s = lba - (r->first & 0xffffffu);
        if (s < r->count && r->data != NO_DATA) return (r->data + s) * 2048u + off % 2048u;
    }
    return 0;
}
/* These bytes are written again later: their sectors must be in the pack. */
static void mark(uint32_t off, uint32_t bytes) {
    if (!off || (off & IN_RECORD)) return;
    for (uint32_t s = off / 2048u; s <= (off + bytes - 1u) / 2048u; ++s) sector_sum[s][0] = 1;
}
static void start_values(struct start_values *v) {
    _Static_assert(LADDER_WORDS == 4 && sizeof v->session == 8u * 4u, "struct pv2_session");
    *v = (struct start_values){.config = {PV2_CONFIG_MAGIC, g.slot, g.data_fd, g.data_stride, g.data_offset},
                               .session = {g.baud, selected_ack, g.pack_fd, g.burst, ladder_word(0), ladder_word(1), ladder_word(2), ladder_word(3)}};
    for (uint32_t i = 0; i < 4; ++i) v->vector[i] = *(volatile uint32_t *)(uintptr_t)(0x80000080u + 4u * i);
}
/* The same for a module starter. */
void starter_params(struct pv2_starter_params *p, uint32_t record) {
    struct start_values v;
    start_values(&v);
    *p = (struct pv2_starter_params){.select = 0x1003u | (uint32_t)g.slot << 13, .baud = g.baud, .fd = {g.pack_fd, g.overlay ? g.data_fd : g.pack_fd},
                                     .gap = {0, g.overlay ? g.data_stride - 2048u : 0}, .vector = {v.vector[0], v.vector[1], v.vector[2], v.vector[3]}, .record = record};
}

/* Sectors of a program that fit below the pack's buffers, with its record and the staging of what its
 * resident has outside the text (pack_module). */
enum { RECORD_LEAST = 0x7000, HI_LEAST = 0x1000 };   /* a resident of some 22 KB and the starter's place; the usual stack reserve */
#define PROGRAM_ROOM ((STAGE_LIMIT - MODULE_SCRATCH - RECORD_LEAST - K_STAGE - HI_LEAST) / 2048u)
/* A file of up to 2 MB into buf, and the sums of all its sectors. If it has more than PROGRAM_ROOM, its longest run
 * of zero sectors stays out (*hole, sectors of the file): most of such a program is working memory that was linked as
 * zeros. HOLE_EDGE of them stay on each side, as the analysis looks over the edge (image.h) and the module starter
 * may lie at the end of the text. Nonzero: it does not fit. */
enum { HOLE_EDGE = 3 };
_Static_assert((HOLE_EDGE - 1) * 2048u >= PV2_HOLE_EDGE && (HOLE_EDGE - 1) * 2048u >= PV2_STARTER_MAX, "hole edge");
static int load_program(uint32_t lba, uint32_t sectors, uint8_t *buf, struct pv2_range *hole) {
    uint32_t zeros = 0, n;
    struct extent e = {lba, sectors * 2048u};
    *hole = (struct pv2_range){sectors, sectors};
    n = sectors < PROGRAM_ROOM ? sectors : PROGRAM_ROOM;
    take_payload_room((struct pv2_range){(uint32_t)(uintptr_t)buf, (uint32_t)(uintptr_t)buf + n * 2048u});
    for (uint32_t s = 0; s < sectors; s += n) {
        n = sectors - s < PROGRAM_ROOM ? sectors - s : PROGRAM_ROOM;
        if (read_program(&e, s * 2048u, buf, n * 2048u)) die("MODULE READ FAILED");
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t *w = (const uint32_t *)(const void *)(buf + 2048u * i);
            uint32_t k = 0;
            sum_words(w, 2048u, sector_sum[s + i]);
            while (k < 512u && !w[k]) ++k;
            zeros = k == 512u ? zeros + 1u : 0;
            if (zeros > hole->end - hole->start) { hole->end = s + i + 1u; hole->start = hole->end - zeros; }
        }
    }
    if (sectors <= PROGRAM_ROOM) { hole->start = hole->end = sectors; return 0; }
    if (hole->end - hole->start <= 2u * HOLE_EDGE) return -1;
    hole->start += HOLE_EDGE; hole->end -= HOLE_EDGE;
    if (sectors - (hole->end - hole->start) > PROGRAM_ROOM) return -1;
    if (read_program(&e, 0, buf, hole->start * 2048u) ||
        read_program(&e, hole->end * 2048u, buf + hole->start * 2048u, (sectors - hole->end) * 2048u)) die("MODULE READ FAILED");
    hex_message("  ZEROS NOT LOADED, BYTES ", (hole->end - hole->start) * 2048u);
    return 0;
}
/* Where sector s of it is; one of the hole: another one of zeros. */
static uint8_t *program_sector(uint8_t *buf, const struct pv2_range *hole, uint32_t s) {
    return buf + 2048u * (s < hole->start ? s : s < hole->end ? hole->start - 1u : s - (hole->end - hole->start));
}

static __attribute__((noinline)) uint32_t byte_sum(const uint8_t *p, uint32_t bytes) {
    uint32_t sum = 0;
    while (bytes--) sum += *p++;
    return sum;
}
/* The last word of a program's text may be the sum of all bytes before it, against read errors: Diablo's start program reads
 * the game again and again until it is. */
static __attribute__((noinline)) uint32_t text_sum(uint8_t *buf, const struct pv2_range *hole, uint32_t bytes) {
    uint32_t sum = 0;
    bytes -= 4u;
    for (uint32_t s = 1; bytes; ++s) {
        const uint32_t n = bytes < 2048u ? bytes : 2048u;
        sum += byte_sum(program_sector(buf, hole, s), n);
        bytes -= n;
    }
    return sum;
}
/* Some programs are read again until their checksums are right: two CRC-32 in the header, of the first 256 bytes and
 * of the text (Sheep Raider), or a CRC-16 at the end of the file: "CRCF", the 12 bytes of this trailer, the CRC of
 * all before it (NBA Live 96). */
enum { HEADER_CRC = 256, TEXT_CRC = 260, CRC16_TRAILER = 12, CRC16_START = 0xfbea };
#define CRC16 0x80000000u   /* in value_behind */
#define CRC_TABLE ((volatile uint32_t *)(uintptr_t)0x1f800000u)   /* the scratchpad */
static uint32_t crc_poly, crc_top;   /* the bit of x^0 */
static uint32_t crc_step(uint32_t c) { return (c >> 1) ^ (0u - (c & 1u) & crc_poly); }
static __attribute__((noinline)) void crc_begin(uint32_t crc16) {
    crc_poly = crc16 ? 0xa001u : 0xedb88320u; crc_top = crc16 ? 0x8000u : 0x80000000u;
    for (uint32_t i = 0; i < 256u; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = crc_step(c);
        CRC_TABLE[i] = c;
    }
}
static __attribute__((noinline)) uint32_t crc_words(uint32_t c, const uint32_t *w, uint32_t bytes) {
    for (const uint32_t *end = w + bytes / 4u; w < end;) {
        c ^= *w++;
        for (int k = 0; k < 4; ++k) c = CRC_TABLE[c & 255u] ^ (c >> 8);
    }
    return c;
}
static __attribute__((noinline)) uint32_t text_crc(uint8_t *buf, const struct pv2_range *hole, uint32_t bytes, uint32_t crc16) {
    uint32_t c = crc16 ? CRC16_START : ~0u;
    crc_begin(crc16);
    if (crc16) bytes -= CRC16_TRAILER;
    for (uint32_t s = 1, n; bytes; ++s, bytes -= n) {
        n = bytes < 2048u ? bytes : 2048u;
        c = crc_words(c, (const uint32_t *)(const void *)program_sector(buf, hole, s), n);
    }
    return c;
}
/* What a change makes of the CRC once `bytes` more have gone by: c times x to the power of 8 * bytes. */
static uint32_t crc_behind(uint32_t c, uint32_t bytes) {
    for (uint32_t power = crc_top >> 8; bytes; bytes >>= 1) {   /* x^8 */
        uint32_t product = 0, square = 0;
        for (uint32_t bit = crc_top, a = c, b = power; bit; bit >>= 1, a = crc_step(a), b = crc_step(b)) {
            if (power & bit) { product ^= a; square ^= b; }
        }
        if (bytes & 1u) c = product;
        power = square;
    }
    return c;
}
/* Or the sum is kept elsewhere: that of the file's bytes in the table of the archive which the program begins, the
 * sector before (Ark of Time); or that of its words in a short start program (Andretti Racing), for which the last
 * word of the header, used by nobody, makes up. The place in the table, WORD_SUM or 0. */
#define WORD_SUM 0x40000000u   /* in value_behind */
enum { SPARE_WORD = 2044, START_PROGRAM = 32u * 2048u };
static struct extent boot_file;
static __attribute__((noinline)) uint32_t file_sum(uint8_t *buf, const struct pv2_range *hole, uint32_t sectors, uint32_t words) {
    uint32_t sum = 0;
    for (uint32_t s = 0; s < sectors; ++s) {
        const uint8_t *p = program_sector(buf, hole, s);
        for (uint32_t i = 0; i < 2048u; ++i) sum += words ? (uint32_t)p[i] << (i & 3u) * 8u : p[i];
    }
    return sum;
}
static __attribute__((noinline)) uint32_t sum_elsewhere(uint32_t lba, uint8_t *buf, const struct pv2_range *hole, uint32_t sectors, uint32_t *room, uint32_t *sum) {
    if (!read_sectors(lba - 1u, 2048u, (uint8_t *)room)) {
        for (uint32_t i = 0; i < 511u; ++i) if (room[i] == sectors * 2048u && room[i + 1u] == (*sum = file_sum(buf, hole, sectors, 0))) return 4u * (i + 1u);
    }
    if (le32(buf + SPARE_WORD) || boot_file.size > START_PROGRAM || read_sectors(boot_file.lba, boot_file.size, (uint8_t *)room)) return 0;
    *sum = file_sum(buf, hole, sectors, 1);
    for (const uint32_t *w = room + 512, *end = room + boot_file.size / 4u - 6u; w < end; ++w) {
        if (*w >> 26 != 15u || (*w & 0xffffu) != *sum >> 16) continue;
        for (uint32_t k = 1; k < 6u; ++k) if (w[k] >> 26 == 13u && (w[k] & 0xffffu) == (*sum & 0xffffu)) return WORD_SUM;   /* lui; ori */
    }
    return 0;
}
static int apart_from_any(uint32_t m) {
    int any = apart(module_text[m], boot_text);
    for (uint32_t k = 0; k < module_count; ++k) any |= k != m && apart(module_text[m], module_text[k]);
    return any;
}
/* The file of a packed program: its entry leads to the module starter, a sector behind or two before it, which brings what
 * was inside. Nothing else of the file matters any more. Returns the new end of the pack, 0: no room for that. */
static uint32_t pack_wrapper(uint8_t fd, uint32_t m, struct pv2_redirect_entry *e, uint32_t pack_off) {
    const uint32_t index = (uint32_t)(e - redirect.e);
    uint8_t *buf = (uint8_t *)(uintptr_t)MODULE_SCRATCH;
    if (read_sectors(e->lba, 2048, buf)) die("MODULE READ FAILED");
    const uint32_t to = pv2_kuseg_fold(le32(buf + 0x18)), entry = 2048u + pv2_kuseg_fold(le32(buf + 0x10)) - to, end = 2048u + le32(buf + 0x1c);
    uint32_t first = entry / 2048u, starter = (first + 1u) * 2048u + 8u;
    if (starter + PV2_STARTER_MAX > end) { first -= 2u; starter = first * 2048u; }
    if (e->count < 4u || e->count > 1024u || (entry & 3u) || entry + 8u > end ||
        first - 1u >= e->count - 3u || end > e->count * 2048u || entry + 8u > (first + 3u) * 2048u) return 0;
    head_buffer.starts[m] = (struct pv2_module_start){.text = (e->lba + 0x80001u) * g.data_stride + g.data_offset, .to = to, .bytes = end - 2048u,
                                          .sp = head_buffer.starts[m].sp, .gp = head_buffer.starts[m].gp, .entry = to + entry - 2048u};
    for (uint32_t s = 0; s < e->count; ++s) sector_sum[s][0] = s - first < 3u;
    if (read_sectors(e->lba + first, 3u * 2048u, buf)) die("MODULE READ FAILED");
    uint8_t *file = buf - first * 2048u;
    struct pv2_starter_params *p = (void *)(file + starter + PV2_STARTER_PARAMS);
    read_starter(file + starter);
    starter_params(p, e->record);
    patch_staged_pair((uint32_t *)(void *)(file + entry), to + entry - 2048u,
                      0x08000000u | (((to + starter - 2048u) >> 2) & 0x03ffffffu), 0);
    value_at[index][2] = pack_off + starter + PV2_STARTER_PARAMS - first * 2048u;
    if (make_runs(index, e->count, pack_off, 0)) return OVERLAY_CONFLICT;
    if (write_all(fd, buf, 3u * 2048u)) die("PACK WRITE FAILED");
    return pack_off + 3u * 2048u;
}
/* The program that is being packed: the file in memory from its header on, and where the pack has got to. */
struct packing {
    uint8_t fd; uint32_t m, index, end;   /* its number, its redirect entry, the end of the pack */
    struct pv2_redirect_entry *e;
    uint8_t *buf; uint32_t sectors, of_file; struct pv2_range hole;   /* of what is analysed, of the file; load_program */
    uint32_t base, bytes;                 /* its text. KUSEG programs are analysed at their KSEG0 alias, the pack keeps the header */
    int kuseg, truncated, boot, first, packed;   /* packed: unpacks itself, this is what was inside */
    uint8_t *record;                      /* behind the text: what goes into the pack after its sectors */
    /* Sums: elsewhere: sum_elsewhere, which was `was`; summed: text_sum in the last word of the text; crc: in its header, or (crc16) at its end */
    uint32_t elsewhere, was; int summed, crc; uint32_t crc16;
};
/* The word so many bytes before the end of the text. */
static uint8_t *text_word(const struct packing *k, uint32_t before_end) {
    const uint32_t at = 2048u + k->bytes - before_end;
    return program_sector(k->buf, &k->hole, at / 2048u) + at % 2048u;
}
/* From the header, which is in buf. A file shorter than its header says is analysed as far as it goes and may only be
 * served unchanged (Jumping Flash! reads the file, not t_size). The BIOS loads the boot EXE by its header, though,
 * also past the end of the file: what follows is another file, which the game reads, so it is not patched (Sitting
 * Ducks). */
static void measure(struct packing *k) {
    const struct module *file = &modules[k->m];
    const uint32_t to = le32(k->buf + 0x18);
    uint32_t size = program_size((struct extent){file->lba, file->size});
    k->base = pv2_kuseg_fold(to); k->kuseg = k->base != to;
    k->bytes = le32(k->buf + 0x1c);
    k->packed = size != file->size; k->boot = file->boot != 0; k->first = file->boot == BOOT_PACKED;
    if (k->boot) size = 2048u + k->bytes;
    k->truncated = k->bytes < 0x80200000u && 2048u + k->bytes > size + 2047u && size > 2048u;
    if (k->truncated) k->bytes = (size - 2048u) & ~3u;
    k->sectors = (2048u + k->bytes + 2047u) / 2048u; k->of_file = (file->size + 2047u) / 2048u;
    if (2048u + k->bytes > size + 2047u) k->sectors = 0;   /* a header that is wrong */
}
/* The same file under another name. */
static int packed_before(const struct packing *k) {
    for (uint32_t i = 0; i < k->index; ++i) {
        const uint32_t other = entry_module[i];
        if (redirect.e[i].lba != modules[k->m].lba) continue;
        *k->e = redirect.e[i]; k->e->name_hash = modules[k->m].hash;
        for (uint32_t s = 0; s < PV2_SEGMENTS; ++s) module_seg[k->m][s] = module_seg[other][s];
        module_forbid[k->m] = module_forbid[other];
        return 1;
    }
    return 0;
}
/* The rest of the file. 0: it cannot be patched, and has no data in the pack. */
static int load_module(struct packing *k) {
    if (k->sectors && k->base >= PV2_PROGRAM_LOW && k->base < 0x80200000u && k->bytes <= 0x80200000u - k->base && !(k->bytes & 3u) && !(k->base & 3u) &&
        !(k->packed && (!g.overlay || (k->bytes & 2047u))) && !load_program(k->e->lba, k->sectors, k->buf, &k->hole)) return 1;
    if (k->first) die("BOOT EXE LAYOUT UNSUPPORTED");
    k->e->count = k->of_file;
    refuse_sectors(k->e);
    message("MODULE HEADER"); warn(WARN_REFUSED);
    return 0;
}
/* Which sums there are; `room` for sum_elsewhere, 0: none. */
static void find_sums(struct packing *k, uint32_t *room) {
    const uint32_t *header = (const uint32_t *)(const void *)k->buf;
    const int whole = !k->packed && !(k->bytes & 2047u);   /* the text ends with the file */
    if (g.overlay && whole && !k->boot && room) k->elsewhere = sum_elsewhere(k->e->lba, k->buf, &k->hole, k->sectors, room, &k->was);
    k->summed = raw_count && k->bytes > 4u && le32(text_word(k, 4)) == text_sum(k->buf, &k->hole, k->bytes);
    if (whole && header[HEADER_CRC / 4u]) {
        crc_begin(0);
        k->crc = header[HEADER_CRC / 4u] == crc_words(~0u, header, HEADER_CRC) && header[TEXT_CRC / 4u] == text_crc(k->buf, &k->hole, k->bytes, 0);
    }
    if (raw_count && k->bytes > CRC16_TRAILER && le32(text_word(k, 12)) == 0x46435243u && le32(text_word(k, 4)) == text_crc(k->buf, &k->hole, k->bytes, 1)) {
        k->crc16 = CRC16; k->crc = 1;
    }
}
/* The sums again, now that the program is patched. */
static void renew_sums(struct packing *k) {
    const uint32_t words = k->elsewhere & WORD_SUM;
    if (k->summed) wput32(text_word(k, 4), text_sum(k->buf, &k->hole, k->bytes));
    if (k->elsewhere) k->was -= file_sum(k->buf, &k->hole, k->sectors, words);
    if (words) wput32(k->buf + SPARE_WORD, k->was);
    if (k->crc) wput32(k->crc16 ? text_word(k, 4) : k->buf + TEXT_CRC, text_crc(k->buf, &k->hole, k->bytes, k->crc16));
}
/* A module resident that does not fit its libcd area may use reclaimed kernel RAM and the high window, which the module starter fills.
 * Staging (window, then kernel RAM) sits above the room the module's record needs after the text. */
static struct pv2_target stage_module(struct packing *k) {
    k->record = program_sector(k->buf, &k->hole, k->sectors);
    const uint32_t room = STAGE_LIMIT - (uint32_t)(uintptr_t)k->record, all = HI_STAGE + K_STAGE;
    const uint32_t record_room = room >= 2u * all + 2048u ? all + 2048u : RECORD_LEAST;
    const uint32_t hi_bytes = room - record_room - K_STAGE < HI_STAGE ? room - record_room - K_STAGE : HI_STAGE;
    uint8_t *const hi = k->record + record_room;
    take_payload_room((struct pv2_range){(uint32_t)(uintptr_t)k->record, (uint32_t)(uintptr_t)hi + K_STAGE + hi_bytes});
    if (!HANDED(k->e->lba)) find_sums(k, room >= START_PROGRAM ? (uint32_t *)(void *)k->record : 0);
    __builtin_memset(hi, 0, K_STAGE + hi_bytes);
    return (struct pv2_target){
        .base = k->base, .size = k->bytes, .hole_at = k->hole.end > k->hole.start ? (k->hole.start - 1u) * 2048u : 0, .hole = (k->hole.end - k->hole.start) * 2048u,
        .data = k->buf + 2048, .module = 1, .first = k->first, .kuseg = k->kuseg, .index = (int)k->m, .boot = k->boot,
        .entry = k->kuseg ? pv2_kuseg_fold(le32(k->buf + 0x10)) : le32(k->buf + 0x10), .hi_data = hi, .hi_bytes = hi_bytes, .record_room = record_room,
        .inside = k->packed, .apart = !k->boot && !k->packed && apart_from_any(k->m), .image = k->index < PV2_IMAGES - 1u ? &head_buffer.image[k->index] : 0,
        .summed = k->summed || k->crc || k->elsewhere};
}
/* A program without a header whose entry is a function (addiu sp,sp,-n): the boot program calls it, over a part of itself that has done
 * its work, and goes on after it (Agent Armstrong's film player). */
static int is_called(const struct packing *k, struct pv2_target *t) {
    struct raw_program raw;
    return !k->boot && !k->packed && t->entry - k->base < k->bytes && *(const uint32_t *)(const void *)at_target(t, t->entry) >> 15 == 0x4f7bu &&
           find_raw(k->e->lba, &raw);
}
/* What patching the module has come to. 0: nobody reads it. */
static int judge_module(struct packing *k, struct pv2_target *t, const char *why) {
    if (why == NO_LIBCD_CALLS) {
        message("MODULE UNCHANGED: NO LIBCD CALLS"); why = 0;
        beside_count += !k->boot && !k->packed && (k->base >= boot_text.end || k->base + k->bytes <= boot_text.start);
    } else if (k->truncated && !why) why = "MODULE SHORTER THAN ITS HEADER";
    k->e->flags = 0;
    if (!why) return 1;
    message(why);
    const struct pv2_program program = {t->data, t->base, t->size, t->entry, 1, t->kuseg, t->hole_at, t->hole};
    if (k->packed || !pv2_overlay_entry(&program)) { warn(WARN_REFUSED); refuse_sectors(k->e); return 0; }
    /* A module without start-up code (lui gp; addiu gp; j main) runs as a subroutine of the program that loaded it.
     * Unpatched it would drive the CD hardware. With its entry returning at once nothing of it runs, and the caller
     * goes on: mostly a film is skipped. */
    warn(WARN_SKIPPED);
    patch_staged_pair((uint32_t *)(void *)at_target(t, t->entry), t->entry, 0x03e00008u, 0x00001021u);
    *t = (struct pv2_target){.index = t->index};   /* no resident */
    return 1;
}
static void put(struct packing *k, const void *data, uint32_t bytes) {
    if (write_all(k->fd, data, bytes)) die("PACK WRITE FAILED");
    k->end += bytes;
}
/* A program for Exec: before each PV2_SEGMENTS of its runs a record of where they go (payload/mmce_pipe.c pv2_exec_program). */
static void put_places(struct packing *k, uint32_t starter, uint32_t run) {
    struct pv2_module_record *r = (struct pv2_module_record *)(void *)(dir_buffer + 2048) - 1;
    __builtin_memset(dir_buffer, 0, 2048u);
    for (uint32_t i = 0; i < PV2_SEGMENTS && run < run_count; ++i, ++run) {
        const struct pack_run *of = &head_buffer.run[run];
        r->seg[i].to = k->base + ((of->first & 0xffffffu) - k->e->lba - 1u) * 2048u;
        r->seg[i].bytes = of->count * 2048u;
    }
    r->entry = starter + PV2_STARTER_NOTHING;
    put(k, dir_buffer, 2048u);
}
/* The data of the runs from number `run` on. starter: for a program for Exec, where the module starter goes. */
static void put_runs(struct packing *k, uint32_t run, uint32_t starter) {
    for (uint32_t first = run; run < run_count; ++run) {
        const struct pack_run *r = &head_buffer.run[run];
        if (r->data == NO_DATA) continue;
        const uint32_t n = run - first;
        if (starter && !(n % PV2_SEGMENTS)) {
            head_buffer.starts[k->m].changed[n / PV2_SEGMENTS] = k->end + 2048u - sizeof(struct pv2_module_record);
            put_places(k, starter, run);
        }
        for (uint32_t s = (r->first & 0xffffffu) - k->e->lba, end = s + r->count, n; s < end; s += n) {
            n = s >= k->hole.start && s < k->hole.end ? 1u : (s < k->hole.start && end > k->hole.start ? k->hole.start : end) - s;
            put(k, program_sector(k->buf, &k->hole, s), n * 2048u);
        }
    }
}
/* The sector with the sum of this program in an archive's table; returns where in the pack the sum is. */
static uint32_t put_table(struct packing *k, uint32_t table) {
    const uint32_t at = k->end;
    if (read_sectors(k->e->lba - 1u, 2048u, dir_buffer)) die("MODULE READ FAILED");
    wput32(dir_buffer + table, le32(dir_buffer + table) - k->was);
    add_run(k->e->lba - 1u, 1, HEAD_GROUP, at / 2048u);
    put(k, dir_buffer, 2048u);
    return at + table;
}
/* The record, `bytes` of it; then what a program that returns to this one brings back. The text of a packed program is part of it. */
static void put_record(struct packing *k, struct pv2_target *t, uint32_t bytes) {
    const uint32_t head = k->packed ? sizeof(struct pv2_module_record) : 0;
    if (k->packed) {
        put(k, k->record, head);
        for (uint32_t s = 1; s < k->sectors; ++s) put(k, program_sector(k->buf, &k->hole, s), 2048u);
    }
    put(k, k->record + head, bytes - head);
    if (!t->image || !t->image->at) return;
    t->image->at = k->end;
    for (uint32_t s = 0; s < PV2_SEGMENTS; ++s) if (t->image->seg[s].bytes) put(k, at_target(t, t->image->seg[s].to), t->image->seg[s].bytes);
    __builtin_memset(dir_buffer, 0, 2048u);
    put(k, dir_buffer, -k->end & 2047u);
}
/* The patched module into the pack: the sectors that patching changed (without an overlay: all), and its record. Later starts write into
 * it: the start values, the starter's parameters, the sum of all that, for a shared resident its trampolines. */
static int write_module(struct packing *k, struct pv2_target *t) {
    enum { CONFIG, SESSION, STARTER, SUM };
    struct pv2_redirect_entry *const e = k->e;
    uint32_t at[4], block = 0, block_bytes = 0;   /* offsets in the file (module_file_off) */
    if (t->shared) {
        /* text only: its trampolines are filled in after the boot placement */
        shared[k->index] = share_tmp;
        ++shared_count;
        block = module_file_off(t, share_tmp.block); block_bytes = SHARE_SLOT * SHARE_NAMES + 8u + SHARE_COMMON;
        if (block_bytes > k->base + k->bytes - share_tmp.block) block_bytes = k->base + k->bytes - share_tmp.block;
    }
    /* With an overlay the text is read from the disc, through the window that no guard covers (ps1-mmce-disc.md): this module may be guarded. */
    uint32_t tail = make_record(t, e, k->buf, g.overlay ? (e->lba + 0x80001u) * g.data_stride + g.data_offset : k->end + 2048u, k->bytes, k->record);
    while (tail & 2047u) k->record[tail++] = 0;
    if (t->by_name) e->flags |= MODULE_LOADS;
    set_group(e);

    at[CONFIG] = module_file_off(t, t->config_at); at[SESSION] = module_file_off(t, t->session_at);
    at[STARTER] = t->starter_at ? 2048u + (t->starter_at - k->base) + PV2_STARTER_PARAMS : 0;
    at[SUM] = k->summed || k->crc16 ? 2048u + k->bytes - 4u : k->crc ? TEXT_CRC : k->elsewhere & WORD_SUM ? SPARE_WORD : 0;
    for (uint32_t s = 0; !k->packed && s < k->sectors; ++s) {
        uint32_t sum[2];
        sum_words(program_sector(k->buf, &k->hole, s), 2048u, sum);
        sector_sum[s][0] = !g.overlay || sum[0] != sector_sum[s][0] || sum[1] != sector_sum[s][1];
    }
    mark(at[CONFIG], sizeof(struct mmce_config)); mark(at[SESSION], PV2_SESSION_BYTES); mark(at[STARTER], sizeof(struct pv2_starter_params));
    mark(at[SUM], 4u); mark(block, block_bytes);
    const uint32_t runs = run_count, table = k->elsewhere & ~WORD_SUM;
    uint32_t starter = 0;
    if (!k->packed && make_runs(k->index, k->sectors, k->end, table != 0)) return -1;
    e->record = k->end + (table ? 2048u : 0);
    if (HANDED(e->lba)) {
        e->record += (run_count - runs + PV2_SEGMENTS - 1u) / PV2_SEGMENTS * 2048u;
        /* Where the module starter goes meanwhile: behind the text, below the stacks. A loader that this program does not
         * overwrite may be there. */
        starter = k->base + k->bytes;
        if (starter > 0x801fc000u - PV2_STARTER_MAX || boot_text.start - starter < PV2_STARTER_MAX) die("NO ROOM FOR THE MODULE STARTER");
        head_buffer.starts[k->m] = (struct pv2_module_start){.bss = starter};
    }
    for (uint32_t i = runs; i < run_count; ++i) if (head_buffer.run[i].data != NO_DATA) e->record += head_buffer.run[i].count * 2048u;
    if (t->starter_at) starter_params((void *)at_target(t, t->starter_at + PV2_STARTER_PARAMS), e->record);
    renew_sums(k);
    put_runs(k, runs, starter);
    const uint32_t table_sum = table ? put_table(k, table) : 0;
    put_record(k, t, tail);

    if (t->shared) shared[k->index].file_off = pack_offset(e, block);
    for (uint32_t i = 0; i < 4u; ++i) value_at[k->index][i] = pack_offset(e, at[i]);
    if (table) value_at[k->index][SUM] = table_sum;
    for (uint32_t i = 0; i < 3u; ++i)
        value_behind[k->index][i] = k->crc && at[i] && !(at[i] & IN_RECORD) ? 2048u + k->bytes - at[i] - (k->crc16 ? CRC16_TRAILER : 0) + k->crc16 : k->elsewhere & WORD_SUM;
    if (starter) run_count = runs;   /* the disc has no such sectors */
    return 0;
}
/* Reads module m, patches it and appends it to the pack at pack_off; returns the new end of the pack. Its redirect
 * entry stays refused (reads of it fail) unless it can run patched or needs no patch. 0: all modules again (REPACK). */
static uint32_t pack_module(uint8_t fd, uint32_t m, uint32_t pack_off) {
    struct packing k = {.fd = fd, .m = m, .index = redirect.count++, .end = pack_off, .buf = (uint8_t *)(uintptr_t)MODULE_SCRATCH};
    k.e = &redirect.e[k.index];
    measure(&k);
    entry_module[k.index] = (uint8_t)m;
    hex_message(k.first ? "BOOT EXE PACKED, LBA " : k.boot ? "BOOT EXE AGAIN AT LBA " : "MODULE AT LBA ", modules[m].lba);
    if (packed_before(&k)) return pack_off;
    *k.e = (struct pv2_redirect_entry){.lba = modules[m].lba, .count = k.packed || k.of_file < k.sectors ? k.of_file : k.sectors, .pack_offset = pack_off,
                                       .flags = MODULE_REFUSED, .name_hash = modules[m].hash};
    if (!load_module(&k)) return pack_off;
    /* The boot EXE again: its resident replaces the one other modules may
     * be calling (share.c). A program that comes back needs it more. */
    if (k.boot && shared_count) {
        message("BOOT EXE AGAIN: RESIDENT SHARED");
        share_off = 1;
        return 0;
    }
    struct pv2_target t = stage_module(&k);
    if (is_called(&k, &t)) t.called = t.apart = 1;
    /* Without an overlay a module's own resident reads other modules unpatched from the disc (docs/DESIGN.md, Without
     * an overlay), so only the boot EXE gets PV2_NEED_REDIRECT. */
    const uint32_t repacked = boot_kfree_known;
    const char *why = patch_target(&t, read_mode(1) | (k.first && !g.overlay && k.index ? PV2_NEED_REDIRECT : 0));
    if (why == REPACK && (!k.first || !repacked)) return 0;
    if (why && k.first) {
        die(why);
    }
    if (!judge_module(&k, &t, why)) return pack_off;
    if (write_module(&k, &t)) return OVERLAY_CONFLICT;
    if (k.packed && !(k.end = pack_wrapper(fd, m, k.e, k.end))) die("NO ROOM FOR THE MODULE STARTER");
    if (k.first && !k.packed) boot_zeros = (struct pv2_range){k.hole.start - 1u, k.hole.end - 1u};
    return k.end;
}
/* The run table, ascending by sector, and what the residents were given. */
static void write_head(uint8_t fd) {
    struct pack_run *r = head_buffer.run;
    /* What the residents read of the head (payload/mmce_pipe.c read_pack): as the first sectors of the disc, which are
     * empty. What reads through the window finds it there. */
    add_run(0, (PV2_PACK_MODULES - PV2_PACK_WINDOW) / 2048u, HEAD_GROUP, PV2_PACK_WINDOW / 2048u);
    for (uint32_t i = 1; i < run_count; ++i)
        for (uint32_t k = i; k && (r[k].first & 0xffffffu) < (r[k - 1u].first & 0xffffffu); --k) {
            struct pack_run swap = r[k]; r[k] = r[k - 1u]; r[k - 1u] = swap;
        }
    if (g.overlay) {
        uint32_t n = 1;
        for (uint32_t i = 1; i < run_count; ++i) {
            struct pack_run *last = &r[n - 1u];
            const uint32_t offset = r[i].first - last->first;
            if (offset < last->count) {
                const uint32_t end = offset + r[i].count;
                if (end <= last->count) continue;
                if (end <= UINT16_MAX) { last->count = (uint16_t)end; continue; }
                const uint32_t covered = last->count - offset;
                r[i].first += covered; r[i].count -= (uint16_t)covered;
                if (r[i].data != NO_DATA) r[i].data += (uint16_t)covered;
            }
            r[n++] = r[i];
        }
        run_count = n;
    }
    const uint32_t bytes = 16u + run_count * sizeof *r;
    wput32(head_buffer.magic, 0x314c564fu);   /* "OVL1" */
    head_buffer.runs = run_count; head_buffer.data = 0; head_buffer.crc = 0;
    uint32_t crc = 0xffffffffu;
    for (uint32_t i = 0; i < bytes; ++i) {
        crc ^= ((const uint8_t *)&head_buffer)[i];
        for (uint32_t k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    head_buffer.crc = ~crc;
    start_values(&head_buffer.values);
    __builtin_memset(head_buffer.zero, 0, sizeof head_buffer.zero);
    __builtin_memset(&head_buffer.disc, 0, sizeof head_buffer.disc);
    for (uint32_t i = 0; i < PV2_MODULES; ++i) {
        head_buffer.names.name[i] = i < redirect.count ? redirect.e[i].name_hash : 0;
        head_buffer.names.record[i] = i < redirect.count ? redirect.e[i].record : 0;
    }
    pack_put(fd, 0, &head_buffer, sizeof head_buffer);
    hex_message("CHANGED SECTOR RUNS ", run_count);
}
static __attribute__((noinline)) void pack_get(uint8_t fd, uint32_t at, void *data, uint32_t bytes) {
    struct file f = {g.bus, g.slot, fd};
    if (read_file(&f, at, data, bytes)) die("PACK READ FAILED");
}
static __attribute__((noinline)) void renew(uint8_t fd, uint32_t i, uint32_t k, const void *now, uint32_t bytes) {
    const uint32_t at = value_at[i][k], sum_at = value_at[i][3];
    uint32_t was[12], sum;
    _Static_assert(sizeof was >= sizeof(struct pv2_starter_params) && sizeof was >= PV2_SESSION_BYTES, "renew");
    if (!at) return;
    if (sum_at && at < redirect.e[i].record) {   /* part of the text (text_sum) */
        pack_get(fd, at, was, bytes); pack_get(fd, sum_at, &sum, 4);
        if (value_behind[i][k] == WORD_SUM) for (uint32_t w = 0; w < bytes / 4u; ++w) sum += was[w] - ((const uint32_t *)now)[w];
        else if (value_behind[i][k]) {
            for (uint32_t w = 0; w < bytes / 4u; ++w) was[w] ^= ((const uint32_t *)now)[w];
            crc_begin(value_behind[i][k] & CRC16);
            sum ^= crc_behind(crc_words(0, was, bytes), (value_behind[i][k] & ~CRC16) - bytes);
        } else sum += byte_sum(now, bytes) - byte_sum((const uint8_t *)was, bytes);
        pack_put(fd, sum_at, &sum, 4);
    }
    pack_put(fd, at, now, bytes);
}
/* What is at `at` of the pack may be from another start: is it something else than `now`, or `always` 1? Then the pack is open for
 * writing, *fd, until close_pack. */
static __attribute__((noinline)) int outdated(uint8_t *fd, uint32_t at, const void *now, void *was, uint32_t bytes, int always) {
    pack_get((uint8_t)g.pack_fd, at, was, bytes);
    for (uint32_t i = 0; i < bytes / 4u; ++i) if (((const uint32_t *)now)[i] != ((uint32_t *)was)[i]) always = 1;
    if (always && open_blob("PV2P", MMCE_FS_BLOB_UPDATE, fd)) die("PACK OPEN FOR WRITE FAILED");
    return always;
}
static __attribute__((noinline)) void close_pack(uint8_t fd) {
    struct file f = {g.bus, g.slot, fd};
    if (close_file(&f)) die("PACK CLOSE FAILED");
}
/* The residents in the pack hold the handles and speed of the start that wrote
 * them: bring them up to date. (The boot EXE is loaded now, perhaps over the buffers.) */
static void refresh_values(void) {
    struct start_values now, was;
    uint8_t fd;
    start_values(&now);
    if (!outdated(&fd, offsetof(struct pack_head, values), &now, &was, sizeof now, 0)) return;
    struct pv2_starter_params p;
    starter_params(&p, 0);
    for (uint32_t i = 0; i < redirect.count; ++i) {
        renew(fd, i, 0, &now.config, sizeof now.config);
        renew(fd, i, 1, now.session, sizeof now.session);
        renew(fd, i, 2, &p, offsetof(struct pv2_starter_params, record));
    }
    pack_put(fd, PV2_PACK_STARTER + PV2_STARTER_PARAMS, &p, sizeof p);
    pack_put(fd, offsetof(struct pack_head, values), &now, sizeof now);
    close_pack(fd);
    message("PACK UPDATED FOR THIS START");
}
/* Readable modules: all but the refused ones and those that need the module
 * starter and cannot have it (mark_readable). */
uint32_t guarded_modules(void) {
    uint32_t guard = 0;
    for (uint32_t i = 0; i < redirect.count; ++i) if (!module_readable(i)) guard |= 1u << MODULE_GROUP(redirect.e[i].flags);
    return guard;
}
int module_readable(uint32_t i) {
    const uint32_t flags = redirect.e[i].flags;
    return !(flags & (MODULE_REFUSED | MODULE_SEGMENTS)) || (flags & MODULE_READABLE);
}
int no_overlay(void) { return set_overlay("\0\0\0", 0); }
/* The boot resident's pieces for modules that return: the same as at the last start?
 * The record goes last, an interrupted write leaves none. */
void keep_boot_image(uint32_t at) {
    uint32_t bytes = 0;
    if (!at) return;
    for (uint32_t k = 0; k < PV2_SEGMENTS; ++k) bytes += boot_image.seg[k].bytes;
    if (bytes > BOOT_ROOM) boot_image = (struct pv2_resident_image){.sum = PV2_NO_IMAGE};
    if (boot_image.at) boot_image.at = at; else message("MODULES CANNOT RETURN");
    struct pv2_resident_image was;
    uint8_t fd;
    if (!outdated(&fd, PV2_PACK_BOOT, &boot_image, &was, sizeof was, boot_image.sum == PV2_CONFIG_MAGIC)) return;   /* a loader's sum does not tell */
    was.sum = PV2_NO_IMAGE;
    pack_put(fd, PV2_PACK_BOOT, &was, sizeof was);
    for (uint32_t k = 0; boot_image.at && k < PV2_SEGMENTS; ++k) {
        if (boot_image.seg[k].bytes) pack_put(fd, at, (const void *)(uintptr_t)boot_image.seg[k].to, boot_image.seg[k].bytes);
        at += boot_image.seg[k].bytes;
    }
    pack_put(fd, PV2_PACK_BOOT, &boot_image, sizeof boot_image);
    close_pack(fd);
}
void start_pack(uint32_t guard) {
    refresh_values();
    if (g.overlay && redirect.count && set_overlay("PV2P", guard)) die("PATCHED SECTORS REFUSED BY THE MMCE");
}
void read_disc_seal(struct pv2_disc_seal *seal) {
    pack_get((uint8_t)g.pack_fd, PV2_PACK_DISC + offsetof(struct pv2_disc_record, seal), seal, sizeof *seal);
}
void write_disc_record(unsigned next, const struct pv2_disc_seal *seal) {
    struct pv2_disc_record *const now = disc_records(), *const was = now + 1;
    uint8_t fd;
    now->disc = disc_handle; now->next = next; now->seal = *seal;
    now->bytes = sizeof now->disc_config - sizeof about.track_lba + 4u * discs.tracks;
    for (uint32_t i = 0; i < sizeof now->disc_config / 4u; ++i) now->disc_config[i] = ((const uint32_t *)&about)[i];
    if (!outdated(&fd, PV2_PACK_DISC, now, was, sizeof *now, 0)) return;
    pack_put(fd, PV2_PACK_DISC, now, sizeof *now);
    close_pack(fd);
}
uint32_t packed_boot(void) {
    uint32_t i = 0;
    while (i < redirect.count && modules[entry_module[i]].boot != BOOT_PACKED) ++i;
    return i;
}
/* The boot EXE from the pack: here, in bursts, what of its text lies below the launcher. The module starter brings
 * the rest and what its resident has outside the text, as for a program that is started by name; hi_copy clears the
 * RAM around and jumps there. Starter, hi_copy and a stack for both take the last 4 KB of RAM or, if the program
 * needs those, the first. */
uint32_t load_packed(uint32_t i, uint32_t block[START_WORDS]) {
    enum { LAUNCHER = 0x801c0000, TOP = 0x801ff000, BOTTOM = 0x80010000, COPY = 0xc60, STACK = 0xff0 };
    _Static_assert(PV2_STARTER_MAX <= COPY, "module starter below hi_copy");
    const struct pv2_redirect_entry *e = &redirect.e[i];
    struct file pack = {g.bus, g.slot, (uint8_t)g.pack_fd};
    struct pv2_module_record r;
    pack_get((uint8_t)g.pack_fd, e->record, &r, sizeof r);
    const uint32_t end = r.to + r.bytes, bss = pv2_kuseg_fold(r.bss), bss_end = pv2_kuseg_fold(r.bss_end);
    const uint32_t low = r.bss_end && bss < r.to ? bss : r.to, at = end <= TOP && bss_end <= TOP ? TOP : BOTTOM;
    if (at == BOTTOM && low < BOTTOM + 0x1000u) die("NO ROOM TO START THE BOOT EXE");
    const uint32_t all = (r.bytes + 2047u) / 2048u, below = r.to < LAUNCHER ? (LAUNCHER - r.to) / 2048u : 0;
    /* Unpacked on the PC, it is a segment of the record: all of it comes with the starter. */
    const int inside = r.count && r.seg[0].to == r.to && r.seg[0].bytes == r.bytes;
    const uint32_t zeros = boot_zeros.end - boot_zeros.start, loaded = inside ? 0 : below < all ? below : all;
    uint32_t s = 0, tries = 0;
    take_payload_room((struct pv2_range){r.to, r.to + all * 2048u});
    while (s < loaded) {
        uint32_t n = (s < boot_zeros.start && boot_zeros.start < loaded ? boot_zeros.start : loaded) - s;
        uint8_t *to = (uint8_t *)(uintptr_t)(r.to + s * 2048u);
        if (s - boot_zeros.start < zeros) { s = boot_zeros.end; continue; }
        if (n > 448u) n = 448u;
        if (g.overlay ? pv2_disc_read(g.bus, g.slot, disc_handle, 0x80001u + e->lba + s, n, to) : read_file(&pack, r.text + s * 2048u, to, n * 2048u)) {
            if (++tries > 4u || mmce_settle(g.bus, g.slot)) die("BOOT EXE READ FAILED");
            continue;
        }
        s += n;
    }
    if (!inside && s - boot_zeros.start < zeros) s = boot_zeros.end;
    read_starter((uint8_t *)(uintptr_t)at);
    starter_params((struct pv2_starter_params *)(uintptr_t)(at + PV2_STARTER_PARAMS), 0);
    for (uint32_t k = 0; k < PV2_MODULES * PV2_SEGMENTS; ++k)
        if (module_seg[0][k] && seg_range(module_seg[0][k]).start < 0x80010000u) remove_cd_driver();
    const uint32_t rest = !inside && s < all ? s * 2048u : r.bytes, gap_end = boot_zeros.end < loaded ? boot_zeros.end : loaded;
    const uint32_t params[START_WORDS] = {0, 0, 0, 0, 0, at + PV2_STARTER_BY_NAME, 0, at + STACK,
        at == BOTTOM ? BOTTOM + 0x1000u : BOTTOM, r.to < LAUNCHER ? r.to : LAUNCHER,
        r.to + boot_zeros.start * 2048u, r.to + gap_end * 2048u,
        r.to >= LAUNCHER ? LAUNCHER : loaded < all ? r.to + loaded * 2048u : (end + 3u) & ~3u, at == TOP ? TOP : 0x80200000u, 0, 0,
        r.text + rest / 2048u * (g.overlay ? g.data_stride : 2048u), cnf_stack, r.to + rest, r.bytes - rest, e->record};
    for (uint32_t k = 0; k < START_WORDS; ++k) block[k] = params[k];
    return at + COPY;
}
/* An empty pack, open for writing: only the module starter. */
static uint8_t create_pack(void) {
    uint8_t fd;
    if (open_blob("PV2P", MMCE_FS_BLOB_REPLACE, &fd)) die("PACK CREATE FAILED");
    g.pack_fd = fd;   /* open_pack will most likely get the same handle */
    __builtin_memset(dir_buffer, 0, PV2_STARTER_MAX);
    read_starter(dir_buffer);
    starter_params((struct pv2_starter_params *)(void *)(dir_buffer + PV2_STARTER_PARAMS), 0);
    pack_put(fd, PV2_PACK_STARTER, dir_buffer, PV2_STARTER_MAX);   /* it ends where the modules begin */
    return fd;
}
/* On a cold single-disc start read the boot facts before giving modules any of its kernel RAM. */
static void preflight_boot(struct extent boot) {
    if (several_discs() || boot_kfree_known || !pack_index.kernel_key || !module_count ||
        modules[module_count - 1u].boot == BOOT_PACKED) return;
    struct exe_header h;
    uint32_t load;
    if (read_program(&boot, 0, exe_head, 2048) ||
        pv2_boot_header_parse(exe_head, program_size(boot), &h, &load) ||
        h.size > STAGE_LIMIT - MODULE_SCRATCH) return;
    uint8_t *const data = (uint8_t *)(uintptr_t)MODULE_SCRATCH;
    /* No payload is used during analysis. The scratch copy is no longer live when
     * open_payload checks and, if necessary, refills its cache. */
    if (read_program(&boot, 2048, data, h.size)) return;
    const struct pv2_target t = {.base = h.base, .size = h.size, .data = data, .kuseg = h.kuseg, .entry = h.entry};
    learn_boot_kernel(&t);
}
/* Patch every module of the disc into the pack, or reuse the cached one.
 * 1: a new pack/index to publish, 0: reused or none, -1: the proposed overlay conflicts. */
static int find_or_build(struct extent boot) {
    stage("Looking for the game's programs");
    walk_directories(); read_programs();
    redirect.count = 0;
    index_key(boot.lba); boot_file = boot;
    if (no_blob_views) {   /* nowhere to keep a pack: only discs without modules run */
        find_modules(boot);
        if (module_count) die("MMCE FIRMWARE TOO OLD FOR A GAME WITH MODULES");
        return 0;
    }
    if (!boot_kfree_known && !share_off && load_pack_index()) {
        screen_bar_part(disc_number);
        hex_message("MODULE LIST CACHED, MODULES ", module_count);
        if (redirect.count || several_discs()) {
            open_pack();
            hex_message("MODULE PACK CACHED, ENTRIES ", redirect.count);
        }
        return 0;
    }
    uint8_t fd = 0xff;
    uint32_t pack_off = 0;
again:
    forget_modules();
    write_pack_index(0);
    find_modules(boot);
    preflight_boot(boot);
    hex_message("DIRECTORY SCANNED, MODULES ", module_count);
    /* The boot EXE comes last and ends all sharing (pack_module). Known before the others are written, it saves
     * writing them twice (40 seconds with NBA Jam Extreme): then only parts of the boot EXE share (want_sharing). One
     * too large to be packed again leaves the sharing alone. */
    if (boot_again && modules[module_count - 1u].boot != BOOT_PACKED && boot_text.end - boot_text.start > (PROGRAM_ROOM - 1u) * 2048u) boot_again = 0;
    run_count = 0;
    if (several_discs()) { fd = create_pack(); pack_off = PV2_PACK_MODULES; }   /* also without modules: the disc's record */
    for (uint32_t m = 0; m < module_count; ++m) {
        const uint8_t *head = (const uint8_t *)(uintptr_t)MODULE_SCRATCH;
        struct extent e = {modules[m].lba, modules[m].size};
        if (read_program(&e, 0, (uint8_t *)(uintptr_t)MODULE_SCRATCH, 2048) ||
            head[0] != 'P' || head[1] != 'S' || head[2] != '-') continue;
        if (fd == 0xff) {
            message("FIRST START: PREPARING THE GAME. LATER STARTS ARE FASTER");
            fd = create_pack(); pack_off = PV2_PACK_MODULES;
        }
        if (boot_again == 1 && m + 1u == module_count && shared_count && shared_count + beside_count == redirect.count) {
            message("BOOT EXE STAYS: MODULES ARE PARTS OF IT");
            module_count = m;
            break;
        }
        static char progress[] = "Preparing program 00 of 00";
        progress[18] = (char)('0' + (m + 1u) / 10u); progress[19] = (char)('0' + (m + 1u) % 10u);
        progress[24] = (char)('0' + module_count / 10u); progress[25] = (char)('0' + module_count % 10u);
        screen_bar_part((module_count - m) * disc_number + 1u);
        stage(progress);
        const uint32_t before = run_count;
        pack_off = pack_module(fd, m, pack_off);
        if (pack_off == OVERLAY_CONFLICT || (g.overlay && !runs_fit(before))) {
            close_pack(fd);
            g.pack_fd = 0xff;
            return -1;
        }
        if (!pack_off) {   /* the boot EXE's kernel RAM is known now: once more inside it; or without sharing */
            close_pack(fd);
            message(share_off && !boot_kfree_known ? "REPACKING MODULES WITHOUT SHARING" : REPACK);
            fd = 0xff;
            walk_directories(); read_programs();   /* the programs were loaded over its list */
            goto again;
        }
    }
    if (fd != 0xff) {
        for (uint32_t i = 0; i < redirect.count; ++i) if ((redirect.e[i].flags & MODULE_BACK) && packed_boot() == redirect.count) boot_room = pack_off;
        __builtin_memset(dir_buffer, 0, 2048u);
        for (uint32_t i = 0; boot_room && i < BOOT_ROOM; i += 2048u) if (write_all(fd, dir_buffer, 2048u)) die("PACK WRITE FAILED");
        write_head(fd);
        close_pack(fd);
    }
    screen_bar_part(disc_number);
    if (fd != 0xff) {
        open_pack();
        hex_message("MODULES PACKED ", redirect.count);
    }
    return 1;
}
void build_pack(struct extent boot) {
    int built = find_or_build(boot);
    const int conflict = built < 0;
    if (g.overlay && built >= 0 && redirect.count) {
        if (set_overlay("PV2P", guarded_modules())) built = -1;
        /* Off again until the start: the boot EXE's trampolines go into the pack. */
        if (no_overlay()) die("PACK OVERLAY STILL ACTIVE");
    }
    if (g.overlay && built < 0) {
        const uint32_t hash[2] = {pack_index.dir_hash[0], pack_index.dir_hash[1]};
        message("PACK REFUSED: AGAIN WITHOUT OVERLAY");
        g.overlay = 0;
        if (g.pack_fd != 0xff) close_pack((uint8_t)g.pack_fd);
        g.pack_fd = 0xff;
        built = find_or_build(boot);
        /* A structural conflict will recur for this key. Keep the directory hash from the
         * overlay attempt, which also includes any raw programs absent in the fallback. */
        if (built > 0 && conflict) {
            pack_index.console |= PACK_OVERLAY_CONFLICT;
            pack_index.dir_hash[0] = hash[0]; pack_index.dir_hash[1] = hash[1];
        }
    }
    if (built < 0) die("PACK RUN LIMIT");
    if (built) write_pack_index(1);
}
