/* What becomes of Sony's movie library, which stays (launcher/patch.c, movie_library): its register pointers, and where the
 * frame's header in its ring gets the sector's place from. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct pv2_target { const void *data; uint32_t size, hole; };
#include "movie_library.inc"

enum { N = 64 };
static uint32_t w[N];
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
    struct pv2_target t = {w, sizeof w - 16u, 0};
    static uint32_t was[N];
    library(); memcpy(was, w, sizeof w);
    movie_library(&t, 0x80012340u, 0x8001fff0u);
    for (uint32_t i = 0; i < 4u; ++i) assert(w[8u + i] == 0x80012340u + i);
    assert(w[20] == 0x80012341u && w[21] == 0x80012343u && w[30] == 0x1f801800u);
    /* lui v0,0x8002; lw v0,-16(v0); nop; nop; sw v0,28(s0) */
    assert(w[40] == 0x3c028002u && w[41] == 0x8c42fff0u && !w[42] && !w[43] && w[44] == 0xae02001cu);
    assert(!memcmp(&w[45], &was[45], sizeof w - 45u * 4u));
    /* a module that shares the boot's resident: the buffer has no place yet */
    library(); movie_library(&t, 0x80012340u, 0);
    assert(w[8] == 0x80012340u && !memcmp(&w[40], &was[40], sizeof w - 40u * 4u));
    /* the pointers may be the last words; what is behind the program is not touched */
    library(); memset(&w[8], 0, 16); w[N - 6] = w[N - 5] = 0x1f801800u; w[N - 4] = 0x1f801802u;
    movie_library(&t, 0x80012340u, 0);
    assert(w[N - 6] == 0x80012340u && w[N - 5] == 0x80012340u && w[N - 4] == 0x1f801802u);
    puts("movie library tests passed");
    return 0;
}
