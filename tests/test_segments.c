/* The pieces of a module's resident outside its text: what the module's record
 * brings (plan_segments) against what a program that returns looks for
 * (note_image). RAM keeps the bytes of an earlier program wherever the record
 * brings none, so every counted word must come from the record. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "starter.h"

struct pv2_range { uint32_t start, end; };
struct pv2_payload { uint32_t config; };
struct placement { const struct pv2_payload *payload; uint32_t scratch, scratch_bytes; int load_exec; };
struct pv2_target {
    int module, by_table;
    uint32_t base, size, home, starter_at, record_room, seg_count;
    struct pv2_range win, seg[PV2_SEGMENTS];
    struct pv2_resident_image *image;
};
enum { PV2_NEED_LOAD_EXEC = 1, K_LOAD_EXEC = 0x80000344u };
enum { RAM = 0x80000000u, BYTES = 0x20000u, PIECES = 24, HOME_AGAIN = 2 };
static struct pv2_range pieces[PIECES], kernel_free[3];
static uint32_t kernel_free_count = 3;
static uint32_t image[BYTES / 4u], ram[BYTES / 4u];
static uint32_t piece_count(const struct placement *p) { (void)p; return PIECES; }
static struct pv2_range piece(const struct placement *p, uint32_t i) { (void)p; return pieces[i]; }
static uint32_t placed_at(const struct placement *p, const uint32_t *what) { (void)p; (void)what; return RAM; }
static uint8_t *at_target(const struct pv2_target *t, uint32_t at) { (void)t; return (uint8_t *)image + (at - RAM); }
#include "segments.inc"

int main(void) {
    static const struct pv2_payload payload;
    unsigned odd = 0, counted = 0;
    srand(1);
    for (unsigned round = 0; round < 20000; ++round) {
        struct pv2_resident_image found;
        struct pv2_target t = {.module = 1, .base = RAM + 0x10000u, .size = 0x4000u, .home = 1, .record_room = BYTES, .image = &found};
        struct placement p = {.payload = &payload};
        kernel_free[0] = (struct pv2_range){RAM + 0x100u, RAM + 0x900u};
        kernel_free[1] = (struct pv2_range){RAM + 0x2000u, RAM + 0x2400u};
        kernel_free[2] = (struct pv2_range){RAM + 0x8000u, RAM + 0x9000u};
        t.win = (struct pv2_range){RAM + 0x18000u, RAM + 0x19000u};
        const struct pv2_range place[] = {kernel_free[0], kernel_free[1], kernel_free[2], t.win, {t.base, t.base + t.size}};
        uint32_t next[5];
        for (unsigned k = 0; k < 5; ++k) next[k] = place[k].start;
        for (unsigned i = 0; i < PIECES; ++i) {
            const unsigned k = (unsigned)rand() % 5u;
            const uint32_t start = next[k] + 4u * ((unsigned)rand() % 8u), end = start + 1u + (unsigned)rand() % 200u;
            pieces[i] = (struct pv2_range){0, 0};
            if (end > place[k].end || rand() % 8 == 0) continue;
            pieces[i] = (struct pv2_range){start, end};
            next[k] = (end + 3u) & ~3u;
            odd += k < 4u && (end & 3u);
        }
        /* One piece may be the scratch block: it changes and is not counted. */
        const unsigned s = (unsigned)rand() % PIECES;
        if (rand() % 2 && pieces[s].end) { p.scratch = pieces[s].start; p.scratch_bytes = pieces[s].end - pieces[s].start; }
        for (uint32_t w = 0; w < BYTES / 4u; ++w) { image[w] = (uint32_t)rand(); ram[w] = ~image[w]; }

        const char *why = plan_segments(&t, &p);
        if (why) { printf("round %u: %s\n", round, why); return 1; }
        note_image(&t, &p);
        if (!found.at || found.sum == PV2_NO_IMAGE) { printf("round %u: not noted\n", round); return 1; }
        for (uint32_t k = 0; k < t.seg_count; ++k) {
            if ((t.seg[k].start | t.seg[k].end) & 3u) { printf("round %u: segment %08x-%08x\n", round, t.seg[k].start, t.seg[k].end); return 1; }
            memcpy((uint8_t *)ram + (t.seg[k].start - RAM), (uint8_t *)image + (t.seg[k].start - RAM), t.seg[k].end - t.seg[k].start);
        }
        for (uint32_t i = 0; p.scratch_bytes && i < p.scratch_bytes; ++i) ((uint8_t *)ram)[p.scratch - RAM + i] ^= 0x5au;
        uint32_t sum = PV2_CONFIG_MAGIC;
        for (uint32_t k = 0; k < PV2_SEGMENTS && found.seg[k].bytes; ++k) {
            sum = pv2_image_sum(sum, ram + (found.seg[k].to - RAM) / 4u, found.seg[k].bytes);
            ++counted;
        }
        if (sum != found.sum) { printf("round %u: the resident is in RAM and is not found\n", round); return 1; }
        /* The resident of a loader comes back as it was at the start: no sum over what is in RAM. */
        t.home = HOME_AGAIN;
        note_image(&t, &p);
        if (found.sum != PV2_CONFIG_MAGIC) { printf("round %u: a loader's resident has a sum\n", round); return 1; }
    }
    /* A program that code outside of it calls LoadExec for brings the word of the BIOS's table along, if that resident is hooked. */
    for (int hooked = 0; hooked < 2; ++hooked) {
        struct pv2_target t = {.module = 1, .by_table = 1, .base = RAM + 0x10000u, .size = 0x4000u, .record_room = BYTES};
        const struct placement p = {.payload = &payload, .load_exec = hooked};
        for (unsigned i = 0; i < PIECES; ++i) pieces[i] = (struct pv2_range){0, 0};
        if (plan_segments(&t, &p) || t.seg_count != (uint32_t)hooked || (hooked && (t.seg[0].start != K_LOAD_EXEC || t.seg[0].end != K_LOAD_EXEC + 4u))) return 1;
    }
    if (!odd || !counted) return 1;
    printf("resident segments: ok (%u odd ends, %u ranges)\n", odd, counted);
    return 0;
}
