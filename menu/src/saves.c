#include "saves.h"
#include "str.h"
unsigned saves_list(const uint8_t dir[16][128], save_t to[15], int deleted, unsigned *free) {
    unsigned n = 0; *free = 0;
    for (unsigned b = 1; b < 16; ++b) if (dir[b][0] >> 4 == 0xa) ++*free;
    for (unsigned b = 1; b < 16; ++b) {
        const int gone = mc_dir_is_deleted_start(dir[b]);
        if (!mc_dir_is_active_start(dir[b]) && !(gone && deleted)) continue;
        save_t *v = &to[n];
        if (mc_dir_chain(dir, b, gone, v->chain, &v->blocks)) continue;
        v->block = b; v->deleted = gone; v->frames = 0; v->title[0] = 0;
        unsigned k = 0;
        for (; k < 20 && dir[b][10 + k] >= 32 && dir[b][10 + k] < 127; ++k) v->code[k] = (char)dir[b][10 + k];
        v->code[k] = 0; ++n;
    }
    return n;
}
/* Shift JIS with Latin letters in double width; what the fonts do not have is left out. */
static unsigned letter(unsigned c) {
    static const struct { uint8_t from; char to; } marks[] = {{0x40, ' '}, {0x43, ','}, {0x44, '.'}, {0x45, '.'}, {0x46, ':'}, {0x47, ';'}, {0x48, '?'}, {0x49, '!'}, {0x51, '_'}, {0x5b, '-'}, {0x5c, '-'}, {0x5d, '-'},
        {0x5e, '/'}, {0x60, '~'}, {0x65, '\''}, {0x66, '\''}, {0x67, '"'}, {0x68, '"'}, {0x69, '('}, {0x6a, ')'}, {0x6d, '['}, {0x6e, ']'}, {0x6f, '{'}, {0x70, '}'}, {0x7b, '+'}, {0x7c, '-'}, {0x81, '='},
        {0x83, '<'}, {0x84, '>'}, {0x90, '$'}, {0x93, '%'}, {0x94, '#'}, {0x95, '&'}, {0x96, '*'}, {0x97, '@'}};
    if (c >= 0x824f && c <= 0x8258) return c - 0x824f + '0';
    if (c >= 0x8260 && c <= 0x8279) return c - 0x8260 + 'A';
    if (c >= 0x8281 && c <= 0x829a) return c - 0x8281 + 'a';
    if (c >> 8 == 0x81) for (unsigned i = 0; i < sizeof marks / sizeof *marks; ++i) if (marks[i].from == (c & 255)) return (uint8_t)marks[i].to;
    return 0;
}
void save_title(save_t *v, const uint8_t s[128]) {
    unsigned n = 0, unknown = 0;
    v->frames = s[0] == 'S' && s[1] == 'C' && (s[2] >> 4) == 1 && (s[2] & 15) >= 1 && (s[2] & 15) <= 3 ? s[2] & 15u : 0;
    if (s[0] == 'S' && s[1] == 'C') for (unsigned i = 4; i < 68 && s[i];) {
        const int two = (s[i] >= 0x81 && s[i] < 0xa0) || (s[i] >= 0xe0 && s[i] < 0xfd);
        const unsigned c = two ? letter((unsigned)s[i] << 8 | s[i + 1]) : s[i] >= 32 && s[i] < 127 ? s[i] : 0;
        i += two ? 2 : 1;
        if (!c) { ++unknown; continue; }
        if (c == ' ' && (!n || v->title[n - 1] == ' ')) continue;
        v->title[n++] = (char)c;
    }
    while (n && v->title[n - 1] == ' ') --n;
    v->title[n] = 0;
    if (n < 2 || unknown > n) str_put(v->title, 0, sizeof v->title, v->code[0] ? v->code : "Save");     /* Japanese: the code says more */
}
int saves_same(const uint8_t *a, const uint8_t *b) {
    for (unsigned i = 10; i < 31; ++i) { if (a[i] != b[i]) return 0; if (!a[i]) break; }
    return 1;
}
int saves_room(const uint8_t dir[16][128], unsigned count, unsigned to[15]) {
    unsigned n = 0;
    for (unsigned pass = 0; pass < 2; ++pass)
        for (unsigned b = 1; b < 16 && n < count; ++b)
            if (dir[b][0] >> 4 == 0xa && mc_dir_is_free(dir[b]) == !pass) to[n++] = b;
    return n == count && count;
}
int saves_fits(const uint8_t dir[16][128], const uint8_t *entry, unsigned blocks) {
    save_t all[15]; unsigned room; const unsigned n = saves_list(dir, all, 0, &room);
    for (unsigned i = 0; i < n; ++i) if (saves_same(dir[all[i].block], entry)) room += all[i].blocks;
    return room >= blocks;
}
void saves_entry(uint8_t e[128], const uint8_t *head, const unsigned *to, unsigned count, unsigned i) {
    clear(e, 128);
    if (!i) copy(e, head, 128);
    e[0] = i == 0 ? MC_DIR_ACTIVE_START : i + 1 == count ? MC_DIR_ACTIVE_END : MC_DIR_ACTIVE_MIDDLE;
    const unsigned next = i + 1 < count ? to[i + 1] - 1u : 0xffffu;
    e[8] = (uint8_t)next; e[9] = (uint8_t)(next >> 8);
    mc_dir_update_checksum(e);
}
void saves_blank_sector(unsigned sector, uint8_t b[128]) {
    clear(b, 128);
    if (sector == 0 || sector == 63) { b[0] = 'M'; b[1] = 'C'; }
    else if (sector < 16) { b[0] = MC_DIR_FREE; b[8] = b[9] = 0xff; }
    else if (sector < 36) { b[0] = b[1] = b[2] = b[3] = 0xff; b[8] = b[9] = 0xff; }
    else return;
    mc_dir_update_checksum(b);
}
void saves_file_name(char *to, unsigned room, const save_t *v) {
    unsigned n = str_put(to, 0, room, v->code);
    if (!str_same(v->title, v->code)) { n = str_put(to, n, room, " "); n = str_put(to, n, room, v->title); }
    for (unsigned i = 0; i < n; ++i) for (const char *bad = "\\/:*?\"<>|"; *bad; ++bad) if (to[i] == *bad) to[i] = '-';
    while (n && (to[n - 1] == ' ' || to[n - 1] == '.')) to[--n] = 0;
}
