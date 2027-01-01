/* What becomes of Sony's movie library, which stays (launcher/patch.c, movie_library): its register pointers, and where the
 * frame's header in its ring gets the sector's place from. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../plan.h"
struct pv2_target { const void *data; uint32_t size, hole, hole_at, base; };
static patch_plan plan;
static int bound_word(struct pv2_target *t, uint32_t at, uint32_t replacement) {
    uint32_t offset = at - t->base;
    assert(offset < t->size && offset - t->hole_at >= t->hole && plan.count < PATCH_PLAN_MAX_ENTRIES);
    if (offset >= t->hole_at) offset -= t->hole;
    plan.entries[plan.count++] = (patch_entry){at, ((const uint32_t *)t->data)[offset / 4u],
                                               replacement, 0, 1, PATCH_BOUND_WORD};
    return 0;
}
static int bound_pair(struct pv2_target *t, uint32_t at, uint32_t first, uint32_t second) {
    return bound_word(t, at, first) || bound_word(t, at + 4u, second);
}
#include "movie_library.inc"

enum { N = 64 };
static uint32_t w[N];
static void patch(struct pv2_target *t, uint32_t buffer) {
    plan.count = 0;
    plan.required_dependencies = plan.resolved_dependencies = 1;
    assert(movie_library(t, 0x80012340u, buffer) == 0);
    patch_image image = {t->base, t->size / 4u, t->data, 1, t->hole_at / 4u, t->hole / 4u};
    assert(patch_plan_validate(&image, &plan, NULL) == PATCH_OK);
    for (uint32_t i = 0; i < plan.count; ++i) {
        uint32_t byte = plan.entries[i].address - t->base;
        if (byte >= t->hole_at) byte -= t->hole;
        w[byte / 4u] = patch_plan_word(&plan.entries[i]);
    }
}
static void library(void) {
    static const uint32_t copy[] = {0x8ba2002bu, 0x9ba20028u, 0, 0xaa02001fu, 0xba02001cu};   /* lwl v0,43(sp); lwr; nop; swl v0,31(s0); swr */
    memset(w, 0, sizeof w);
    for (uint32_t i = 0; i < 4u; ++i) w[8u + i] = 0x1f801800u + i;      /* the four pointers */
    w[20] = 0xbf801801u; w[21] = 0xbf801803u;                          /* two of them, uncached */
    w[30] = 0x1f801800u;                                               /* one alone is no table */
    memcpy(&w[40], copy, sizeof copy);
    memcpy(&w[50], copy, sizeof copy); w[53] = 0xaa03001fu;            /* another register: not that copy */
}
int main(void) {
    struct pv2_target t = {.data = w, .size = sizeof w - 16u, .base = 0x80010000u};
    static uint32_t was[N];
    library(); memcpy(was, w, sizeof w);
    patch(&t, 0x8001fff0u);
    for (uint32_t i = 0; i < 4u; ++i) assert(w[8u + i] == 0x80012340u + i);
    assert(w[20] == 0x80012341u && w[21] == 0x80012343u && w[30] == 0x1f801800u);
    /* lui v0,0x8002; lw v0,-16(v0); nop; nop; sw v0,28(s0) */
    assert(w[40] == 0x3c028002u && w[41] == 0x8c42fff0u && !w[42] && !w[43] && w[44] == 0xae02001cu);
    assert(!memcmp(&w[45], &was[45], sizeof w - 45u * 4u));
    /* a module that shares the boot's resident: the buffer has no place yet */
    library(); patch(&t, 0);
    assert(w[8] == 0x80012340u && !memcmp(&w[40], &was[40], sizeof w - 40u * 4u));
    /* the pointers may be the last words; what is behind the program is not touched */
    library(); memset(&w[8], 0, 16); w[N - 6] = w[N - 5] = 0x1f801800u; w[N - 4] = 0x1f801802u;
    patch(&t, 0);
    assert(w[N - 6] == 0x80012340u && w[N - 5] == 0x80012340u && w[N - 4] == 0x1f801802u);
    library(); t.hole_at = 9u * 4u; t.hole = 32u; t.size += t.hole;
    patch(&t, 0);
    assert(w[8] == 0x1f801800u && w[9] == 0x80012341u);
    puts("movie library tests passed");
    return 0;
}
