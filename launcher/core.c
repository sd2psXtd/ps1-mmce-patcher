#include "core.h"
#include "../image_facts.h"
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static const char *space(const char *p) {
    while (*p == ' ' || *p == '\t') ++p;
    return p;
}
int path_safe(const char *s) {
    if (!*s || *s == '/' || *s == '\\') return 0;
    unsigned n = 0, component = 0;
    const char *start = s;
    for (;; ++s) {
        int c = (unsigned char)*s;
        if (!c || c == '/' || c == '\\') {
            if (!component || (component == 1 && start[0] == '.') || (component == 2 && start[0] == '.' && start[1] == '.')) return 0;
            if (!c) return 1;
            start = s + 1;
            component = 0;
        } else {
            if (c < 32 || c == ':' || c == '"' || ++n >= NAME_CAP) return 0;
            ++component;
        }
    }
}
uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int sector(struct iso *iso, uint32_t lba, void *out) {
    if (lba >= iso->image.size / iso->stride) return -1;
    return iso->image.read(iso->image.ctx, lba * iso->stride + iso->offset, out, 2048);
}
static int record(struct iso *iso, const uint8_t *p, struct extent *e) {
    e->lba = le32(p + 2);
    e->size = le32(p + 10);
    if (e->lba != be32(p + 6) || e->size != be32(p + 14) || p[1] || p[26] || p[27] || (p[25] & 0x80)) return -1;
    uint32_t sectors = iso->image.size / iso->stride;
    return e->lba > sectors || (e->size / 2048 + (e->size % 2048 != 0)) > sectors - e->lba ? -1 : 0;
}
int iso_read(struct iso *iso, struct extent e, uint32_t offset, void *output, uint32_t length) {
    if (offset > e.size || length > e.size - offset) return -1;
    uint8_t *dst = output;
    while (length) {
        uint32_t within = offset % 2048, n = 2048 - within;
        if (n > length) n = length;
        uint32_t lba = e.lba + offset / 2048, all = length / 2048, end = iso->image.size / iso->stride;
        if (!within && iso->stride == 2048 && all && lba < end && all <= end - lba) { /* in one request: bursts of many sectors */
            if (iso->image.read(iso->image.ctx, lba * 2048 + iso->offset, dst, n = all * 2048)) return -1;
        } else if (!within && n == 2048) {
            if (sector(iso, lba, dst)) return -1;
        } else {
            if (sector(iso, e.lba + offset / 2048, iso->sector)) return -1;
            for (uint32_t i = 0; i < n; ++i) dst[i] = iso->sector[within + i];
        }
        offset += n;
        dst += n;
        length -= n;
    }
    return 0;
}
static int name_equal(const uint8_t *p, unsigned n, const char *s, unsigned len) {
    if (n != len) {
        if (n != len + 2 || p[len] != ';' || p[len + 1] != '1') return 0;
    }
    for (unsigned i = 0; i < len; ++i)
        if (upper(p[i]) != upper(s[i])) return 0;
    return 1;
}
int iso_find(struct iso *iso, const char *path, struct extent *result) {
    if (!path_safe(path) || sector(iso, 16, iso->sector)) return -1;
    static const uint8_t magic[7] = {1, 'C', 'D', '0', '0', '1', 1};
    for (unsigned i = 0; i < 7; ++i)
        if (iso->sector[i] != magic[i]) return -1;
    if (iso->sector[156] < 34 || !(iso->sector[181] & 2) || record(iso, iso->sector + 156, result)) return -1;
    for (unsigned depth = 0; *path && depth < 16; ++depth) {
        const char *end = path;
        while (*end && *end != '/' && *end != '\\') ++end;
        unsigned len = (unsigned)(end - path);
        int found = 0;
        struct extent directory = *result;
        if (directory.size > 256 * 1024) return -1;
        for (uint32_t off = 0; off < directory.size && !found; off += 2048) {
            if (sector(iso, directory.lba + off / 2048, iso->sector)) return -1;
            uint32_t limit = directory.size - off;
            if (limit > 2048) limit = 2048;
            for (uint32_t pos = 0; pos < limit;) {
                const uint8_t *p = iso->sector + pos;
                unsigned n = p[0];
                if (!n) break;
                if (n < 34 || n > limit - pos || 33u + p[32] > n) return -1;
                if (name_equal(p + 33, p[32], path, len)) {
                    if ((*end && !(p[25] & 2)) || (!*end && (p[25] & 2)) || record(iso, p, result)) return -1;
                    found = 1;
                    break;
                }
                pos += n;
            }
        }
        if (!found) return ISO_ABSENT;
        path = *end ? end + 1 : end;
    }
    return *path ? -1 : 0;
}
int boot_parse(const char *text, char *out, size_t cap) {
    for (const char *p = text; *p;) {
        const char *end = p;
        while (*end && *end != '\r' && *end != '\n') ++end;
        const char *q = space(p);
        if (end - q >= 4 && upper(q[0]) == 'B' && upper(q[1]) == 'O' && upper(q[2]) == 'O' && upper(q[3]) == 'T') {
            q = space(q + 4);
            if (*q == '=') {
                q = space(q + 1);
                const char *prefix = "CDROM:";
                unsigned i = 0;
                while (prefix[i] && q < end && upper(*q) == prefix[i]) {
                    ++q;
                    ++i;
                }
                if (!prefix[i]) {
                    while (q < end && (*q == '/' || *q == '\\')) ++q;
                    const char *tail = end;
                    while (tail > q && (tail[-1] == ' ' || tail[-1] == '\t')) --tail;
                    size_t n = (size_t)(tail - q);
                    if (!n || n >= cap) return -1;
                    for (size_t j = 0; j < n; ++j) out[j] = q[j] == '\\' ? '/' : q[j];
                    out[n] = 0;
                    return path_safe(out) ? 0 : -1;
                }
            }
        }
        p = end;
        while (*p == '\r' || *p == '\n') ++p;
    }
    static const char usual[] = "PSX.EXE;1"; /* like the BIOS */
    if (cap < sizeof usual) return -1;
    for (size_t i = 0; i < sizeof usual; ++i) out[i] = usual[i];
    return 0;
}
/* KUSEG image: entry/base/bss to their KSEG0 alias, same RAM; h->kuseg remembers it. */
static void kuseg_normalise(struct exe_header *h) {
    h->kuseg = pv2_kuseg_fold(h->base) != h->base;
    if (!h->kuseg) return;
    h->base |= 0x80000000u;
    if (h->entry < 0x00200000u) h->entry |= 0x80000000u;
    if (h->bss_size && h->bss < 0x00200000u) h->bss |= 0x80000000u;
}
#define EXE_STAGE_TOP 0x801c0000u
#define EXE_HIGH_LIMIT 0x801f8000u
int pv2_boot_header_parse(const uint8_t *p, uint32_t file_size, struct exe_header *h, uint32_t *load) {
    uint32_t w[12];
    if (file_size < 2048u) return -1;
    for (unsigned i = 0; i < 12; ++i) w[i] = le32(p + 4u * i);
    if (w[0] != 0x582d5350u || w[1] != 0x45584520u) return -1; /* "PS-X EXE" */
    h->entry = w[4];
    h->gp = w[5];
    h->base = w[6];
    h->size = w[7];
    h->bss = w[10];
    h->bss_size = w[11];
    kuseg_normalise(h);
    h->stack = 0; /* the header's is not looked at: the BIOS takes SYSTEM.CNF's, whatever the header says (Heart of Darkness: 0x80203ff0) */
    if (!h->size || ((h->size | h->base | h->entry) & 3u) || h->base < PV2_PROGRAM_LOW || h->base >= EXE_HIGH_LIMIT ||
        h->size > EXE_HIGH_LIMIT - h->base || h->size > EXE_STAGE_TOP - 0x80010000u || h->size > file_size - 2048u || h->entry < h->base ||
        h->entry >= h->base + h->size)
        return -1;
    if (h->bss_size && (h->bss < 0x80010000u || h->bss >= EXE_HIGH_LIMIT || h->bss_size > EXE_HIGH_LIMIT - h->bss)) return -1;
    int direct = h->base + h->size <= EXE_STAGE_TOP && (!h->bss_size || h->bss + h->bss_size <= EXE_STAGE_TOP);
#ifdef PV2_FORCE_STAGE /* test builds: exercise the staged start with any EXE */
    direct = 0;
#endif
    *load = direct ? h->base : (EXE_STAGE_TOP - h->size) & ~15u;
    return 0;
}
