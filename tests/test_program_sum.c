/* Sums of a program that are kept outside it (launcher/pack.c): in an archive's table, or in a start program; and what a start
 * with other values makes of them in the pack (renew). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct pv2_range { uint32_t start, end; };
struct extent { uint32_t lba, size; };
struct file { void *bus; int slot; uint8_t fd; };
struct pv2_starter_params { uint32_t w[12]; };
enum { PV2_SESSION_BYTES = 16 };
#define CRC16 0x80000000u
static struct { void *bus; int slot; } g;
static struct { struct { uint32_t record; } e[2]; } redirect;
static uint32_t value_at[2][4], value_behind[2][3];
static uint8_t disc[64][2048], pack[16384];
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wput32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> 8 * i); }
static int read_sectors(uint32_t lba, uint32_t bytes, uint8_t *to) { if (lba >= 64u) return 1; memcpy(to, disc[lba], bytes); return 0; }
static int read_file(struct file *f, uint32_t at, void *to, uint32_t bytes) { (void)f; memcpy(to, pack + at, bytes); return 0; }
static void pack_put(uint8_t fd, uint32_t at, const void *from, uint32_t bytes) { (void)fd; memcpy(pack + at, from, bytes); }
static void die(const char *why) { puts(why); exit(1); }
static void crc_begin(uint32_t crc16) { (void)crc16; }
static uint32_t crc_words(uint32_t crc, const uint32_t *p, uint32_t bytes) { (void)p; (void)bytes; return crc; }
static uint32_t crc_behind(uint32_t crc, uint32_t bytes) { (void)bytes; return crc; }
#include "program_sum.inc"

enum { SECTORS = 12 };
static uint32_t room[32 * 512];
static uint32_t words_of(const uint8_t *p, uint32_t bytes) { uint32_t sum = 0; for (uint32_t i = 0; i < bytes; i += 4) sum += le32(p + i); return sum; }
int main(void) {
    static uint8_t program[SECTORS * 2048], buf[SECTORS * 2048];
    const struct pv2_range none = {SECTORS, SECTORS}, hole = {4, 7};   /* sectors 4 to 6 are zeros, not kept: one of them is */
    for (uint32_t i = 0; i < sizeof program; ++i) program[i] = i / 2048u >= 3 && i / 2048u < 7 ? 0 : (uint8_t)rand();
    wput32(program + SPARE_WORD, 0);
    memcpy(buf, program, 4 * 2048); memcpy(buf + 4 * 2048, program + 7 * 2048, 5 * 2048);
    uint32_t sum = 0, bytes = 0;
    for (uint32_t i = 0; i < sizeof program; ++i) bytes += program[i];
    assert(file_sum(program, &none, SECTORS, 0) == bytes && file_sum(buf, &hole, SECTORS, 0) == bytes);
    assert(file_sum(program, &none, SECTORS, 1) == words_of(program, sizeof program) && file_sum(buf, &hole, SECTORS, 1) == words_of(program, sizeof program));
    /* nowhere */
    boot_file = (struct extent){40, 6 * 2048};
    for (uint32_t i = 0; i < 6 * 2048u; ++i) disc[40 + i / 2048][i % 2048] = (uint8_t)(rand() & 0x3f);
    assert(!sum_elsewhere(20, buf, &hole, SECTORS, room, &sum));
    /* length and sum of its bytes in the sector before it */
    wput32(disc[19] + 400, sizeof program); wput32(disc[19] + 404, bytes);
    assert(sum_elsewhere(20, buf, &hole, SECTORS, room, &sum) == 404 && sum == bytes);
    disc[19][404] ^= 1;
    assert(!sum_elsewhere(20, buf, &hole, SECTORS, room, &sum));
    wput32(disc[19] + 400, 0);   /* the changes below may give that sum by chance */
    /* the sum of its words in the boot program: lui, something, ori */
    const uint32_t w = words_of(program, sizeof program);
    wput32(disc[42] + 80, 0x3c080000u | w >> 16); wput32(disc[42] + 84, 0x02002021u); wput32(disc[42] + 88, 0x35080000u | (w & 0xffffu));
    assert(sum_elsewhere(20, buf, &hole, SECTORS, room, &sum) == WORD_SUM && sum == w);
    /* what the patcher changes is made up for in the header's spare word */
    for (int i = 0; i < 40; ++i) wput32(buf + 2048 + 4 * (rand() % 512), (uint32_t)rand() * 5u);
    wput32(buf + SPARE_WORD, sum - file_sum(buf, &hole, SECTORS, 1));
    assert(file_sum(buf, &hole, SECTORS, 1) == w);
    assert(!sum_elsewhere(20, buf, &hole, SECTORS, room, &sum));   /* the word is used already */
    boot_file.size = START_PROGRAM + 2048; wput32(buf + SPARE_WORD, 0);
    assert(!sum_elsewhere(20, buf, &hole, SECTORS, room, &sum));   /* no short start program */

    /* a start with other values, both kinds of sum: the pack's parts still give the sum they gave */
    for (uint32_t kind = 0; kind < 2u; ++kind) for (int round = 0; round < 100; ++round) {
        uint32_t now[12];
        for (uint32_t i = 0; i < sizeof pack; ++i) pack[i] = (uint8_t)rand();
        for (uint32_t i = 0; i < 12u; ++i) now[i] = (uint32_t)rand() * 7u;
        redirect.e[1].record = 8192; value_at[1][0] = 4096; value_at[1][3] = 1000; value_behind[1][0] = kind ? WORD_SUM : 0;
        uint32_t before = 0, after = 0;   /* a table holds the sum, the spare word is part of it */
        for (uint32_t i = 4096; i < 8192; ++i) before += pack[i];
        const uint32_t kept = le32(pack + 1000), all = words_of(pack + 4096, 4096) + kept;
        renew(3, 1, 0, now, sizeof now);
        assert(!memcmp(pack + 4096, now, sizeof now));
        for (uint32_t i = 4096; i < 8192; ++i) after += pack[i];
        if (kind) assert(words_of(pack + 4096, 4096) + le32(pack + 1000) == all);
        else assert(le32(pack + 1000) - kept == after - before);
    }
    puts("program sum tests passed");
    return 0;
}
