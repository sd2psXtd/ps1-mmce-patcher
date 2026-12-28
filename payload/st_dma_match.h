/* SPDX-License-Identifier: MIT
 *
 * libcd's internal dma_execute, recognised at run time (stream payload). The
 * streaming library (StCdInterrupt -> dma_execute) may sit in an overlay the
 * game loads itself (Silent Hill's movie player): the launcher never sees it,
 * and its dma_execute waits for the CD data FIFO (0x1f801800 bit 6), which
 * never fills without a drive.
 *
 * There are at least twelve builds of it, some only in overlays (Twisted Metal
 * 4), so it is known by what it does: it is called with channel 3 as its first
 * argument, is short, and computes the registers of a DMA channel (0x1f801080 +
 * 16 * channel). In 9662 programs nothing else does all that.
 */
#ifndef PV2_ST_DMA_MATCH_H
#define PV2_ST_DMA_MATCH_H
#include <stdint.h>
#ifndef PV2_ST_DMA_CODE   /* the words at an address (the test has a RAM of its own) */
#define PV2_ST_DMA_CODE(address) ((const uint32_t *)(uintptr_t)(address))
#endif
/* The dma_execute that a ready callback calls in its first 1024 words, or that the functions called in its first 12 words
 * call in theirs: it may only call StCdInterrupt, which can lie anywhere (Twisted Metal 4). 0: none. */
static inline uint32_t pv2_st_dma_of(uint32_t callback) {
    for (int i = -1; i < 12; ++i) {
        const uint32_t *p = PV2_ST_DMA_CODE(0x80000000u | callback);   /* it may be linked to KUSEG */
        if (i >= 0) {
            if (p[i] >> 26 != 3u) continue;                       /* jal */
            p = PV2_ST_DMA_CODE(0x80000000u | p[i] << 6 >> 4);
        }
        for (unsigned n = 1024, near = 0; n; --n) {
            uint32_t w = *p++, seen = 0;
            const uint32_t to = 0x80000000u | w << 6 >> 4;
            if (near) --near;
            if ((w | 1u << 28) == 0x34040003u) near = 8;          /* li a0, 3 (addiu or ori): 4 or 7 words before the call */
            if (!near || w >> 26 != 3u) continue;
            const uint32_t *f = PV2_ST_DMA_CODE(to);
            for (unsigned words = 120; words && (w = *f++) != 0x03e00008u; --words) {   /* jr ra; the longest one has 111 */
                if ((w & 0xffe007ffu) == 0x100u) seen |= 1u;      /* sll rd, rt, 4 */
                if ((w & 0xffffu) == 0x1080u && w >> 29) seen |= 2u;   /* a load, ori or addiu with 0x1080 */
            }
            if (seen == 3u && w == 0x03e00008u) return to;
        }
    }
    return 0;
}
#endif
