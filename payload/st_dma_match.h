/* SPDX-License-Identifier: MIT
 *
 * libcd's internal dma_execute, recognised at run time (stream payload). The
 * streaming library (StCdInterrupt -> dma_execute) may sit in an overlay the
 * game loads itself (Silent Hill's movie player): the launcher never sees it,
 * and its dma_execute waits for the CD data FIFO (0x1f801800 bit 6), which
 * never fills without a drive. Same body hash as libcd_detect.c.
 */
#ifndef PV2_ST_DMA_MATCH_H
#define PV2_ST_DMA_MATCH_H
#include <stdint.h>
#include "../families/st_dma_sigs.inc"

/* 1 if the words at p are one of the dma_execute variants. */
#ifndef PV2_COLD
#define PV2_COLD
#endif
PV2_COLD static int pv2_st_dma_matches(const uint32_t *p) {
    static const uint32_t mask[4] = {0xffffffffu, 0xffff0000u, 0xff000000u, 0};
    for (unsigned s = 0; s < PV2_ST_DMA_SIGS; ++s) {
        const struct pv2_st_sig *g = &pv2_st_dma_sigs[s];
        uint32_t h1 = 0x811c9dc5u, h2 = 0x9747b28cu;
        for (unsigned i = 0; i < g->words; ++i) {
            uint32_t m = p[i] & mask[(g->classes[i >> 2] >> ((i & 3u) * 2u)) & 3u];
            for (unsigned k = 0; k < 4; ++k) { h1 ^= (m >> (8u * k)) & 0xffu; h1 *= 0x01000193u; }
            h2 ^= m; h2 *= 0x5bd1e995u; h2 ^= h2 >> 15;
        }
        if (h1 == g->hash1 && h2 == g->hash2) return 1;
    }
    return 0;
}

/* The first call (jal) in the n words at code_addr that targets a
 * dma_execute inside [lo, hi); 0 if none. ram holds address ram_base (the
 * payload passes RAM itself). */
PV2_COLD static uint32_t pv2_st_dma_find(const uint8_t *ram, uint32_t ram_base, uint32_t code_addr, unsigned n,
                                uint32_t lo, uint32_t hi) {
    if (code_addr < lo || code_addr > hi - 4u * n || (code_addr & 3u)) return 0;
    const uint32_t *code = (const uint32_t *)(const void *)(ram + (code_addr - ram_base));
    for (unsigned i = 0; i < n; ++i) {
        uint32_t w = code[i];
        if ((w >> 26) != 3u) continue;
        uint32_t t = ((code_addr + 4u * i) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
        if (t < lo || t > hi - 4u * PV2_ST_DMA_MAX_WORDS) continue;
        if (pv2_st_dma_matches((const uint32_t *)(const void *)(ram + (t - ram_base)))) return t;
    }
    return 0;
}
#endif
