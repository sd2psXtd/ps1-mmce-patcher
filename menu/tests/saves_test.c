/* Directories of memory cards. */
#include "saves.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t dir[16][128];
static void entry(unsigned b, unsigned state, unsigned next, const char *name) {
    memset(dir[b], 0, 128); dir[b][0] = (uint8_t)state; dir[b][8] = (uint8_t)(next ? next - 1 : 0xff); dir[b][9] = next ? 0 : 0xff;
    dir[b][5] = 0x20; strcpy((char *)dir[b] + 10, name); mc_dir_update_checksum(dir[b]);
}
#define DIR ((const uint8_t (*)[128])dir)
int main(void) {
    save_t s[15]; unsigned room, to[15]; uint8_t e[128];
    for (unsigned i = 0; i < 16; ++i) saves_blank_sector(i, dir[i]);
    assert(dir[0][0] == 'M' && mc_dir_checksum_valid(dir[0]) && !saves_list(DIR, s, 1, &room) && room == 15);
    entry(2, 0x51, 5, "BASLUS-00001AAA"); entry(5, 0x52, 3, ""); entry(3, 0x53, 0, "");
    entry(7, 0x51, 0, "BESLES-00002BBB"); entry(8, 0xa1, 9, "BASLUS-00003CCC"); entry(9, 0xa3, 0, ""); entry(10, 0xa1, 11, "BASLUS-00004DDD");   /* its second block is free */
    assert(saves_list(DIR, s, 0, &room) == 2 && room == 11 && s[0].blocks == 3 && s[0].chain[1] == 5 && !strcmp(s[1].code, "BESLES-00002BBB"));
    assert(saves_list(DIR, s, 1, &room) == 3 && s[2].deleted && s[2].blocks == 2);
    /* never used blocks first, then deleted ones */
    assert(saves_room(DIR, 9, to) && to[0] == 1 && to[1] == 4 && to[2] == 6 && to[3] == 11 && to[8] == 8);
    assert(saves_room(DIR, 11, to) && !saves_room(DIR, 12, to) && !saves_room(DIR, 0, to));
    entry(1, 0x51, 0, "BASLUS-00001AAA");
    assert(saves_fits(DIR, dir[7], 11) && !saves_fits(DIR, dir[7], 12) && saves_fits(DIR, dir[8], 10) && !saves_fits(DIR, dir[8], 11));
    assert(saves_same(dir[1], dir[2]) && !saves_same(dir[1], dir[7]));
    /* a deleted save becomes an active one at its new place */
    to[0] = 4; to[1] = 6; saves_entry(e, dir[8], to, 2, 0);
    assert(e[0] == 0x51 && e[8] == 5 && !e[9] && mc_dir_checksum_valid(e) && saves_same(e, dir[8])); memcpy(dir[4], e, 128);
    saves_entry(e, dir[8], to, 2, 1); assert(e[0] == 0x53 && e[8] == 0xff && e[9] == 0xff && !e[10]); memcpy(dir[6], e, 128);
    assert(saves_list(DIR, s, 0, &room) == 4 && s[2].block == 4 && s[2].blocks == 2);
    /* titles */
    uint8_t t[128] = {'S', 'C', 0x13, 1, 0x82, 0x60, 0x82, 0x82, 0x81, 0x40, 0x81, 0x40, 0x82, 0x51, 0x81, 0x5e, 'x', ' ', 0};
    save_title(&s[0], t); assert(!strcmp(s[0].title, "Ab 2/x") && s[0].frames == 3);
    char name[80]; saves_file_name(name, sizeof name, &s[0]); assert(!strcmp(name, "BASLUS-00001AAA Ab 2-x"));
    uint8_t j[128] = {'S', 'C', 0x11, 1, 0x83, 0x41, 0x83, 0x42, 0x83, 0x43, 0x82, 0x4f, 0};
    save_title(&s[0], j); assert(!strcmp(s[0].title, s[0].code) && s[0].frames == 1);
    memset(t + 4, 'W', 64); save_title(&s[0], t); assert(strlen(s[0].title) == 64);
    t[0] = 0; save_title(&s[0], t); assert(!s[0].frames && !strcmp(s[0].title, s[0].code));
    puts("saves: ok"); return 0;
}
