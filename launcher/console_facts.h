#ifndef PV2_CONSOLE_FACTS_H
#define PV2_CONSOLE_FACTS_H
/* What differs from console to console, as far as a prepared game depends on it. The launcher finds it out at every start;
 * the menu notes it on the card (menu/src/console.c), so that the companion can prepare games for this console. */
#include <stdint.h>
#include "kernel_ranges.h"
#include "util/time.h"

/* The region of the console's ROM, where the games read it too. Sony's check for modified consoles does nothing on a
 * European one; on others the launcher makes it take that way (launcher/patch.c). */
static inline uint32_t european(void) { return *(const volatile uint8_t *)0xbfc7ff52u == 'E'; }

/* Of the kernel in the ROM (pv2_kernels). Retail consoles have only two, whatever the version of their BIOS, and changes of a ROM
 * for a fast boot or the region (MiSTer) are not in them. */
static inline uint32_t kernel_hash(void) {
    uint32_t h = 2166136261u;
    for (uint32_t a = 0xbfc10000u; a < 0xbfc18000u; ++a) h = (h ^ *(volatile const uint8_t *)(uintptr_t)a) * 16777619u;
    return h;
}

/* The BIOS has a state for each memory card, two bytes at one of two places: its _card_status(card) tells (lui, addu, lbu, jr).
 * The instruction that reads them for the resident (payload/v2_idle.S): lhu $a0; of a BIOS that has none move $a0,$zero. */
static inline uint32_t find_card_state(void) {
    const uint32_t *w = (const uint32_t *)(uintptr_t)0x80005f00u;
    for (; w < (const uint32_t *)(uintptr_t)0x80006100u; ++w)
        if (w[0] == 0x3c020000u && w[2] >> 16 == 0x9042u && w[3] == 0x03e00008u) return w[2] ^ (0x9042u ^ 0x9404u) << 16;
    return 0x00002021u;
}

/* Where the kernel notes if it acknowledges root counter 0's interrupt itself (payload/v2_irq.S): its ChangeClearRCnt, C(0Ah), starts
 * with lui $t7,1; addiu $t7. Else a word that nobody uses. */
static inline uint32_t find_counter_flag(void) {
    const uint32_t *w = *(const uint32_t *const *)(uintptr_t)(0x80000674u + 4u * 0x0au);
    return ((uint32_t)(uintptr_t)w & 0x1fff0003u) || w[0] != 0x3c0f0001u ? 0x80000008u : 0x80010000u + (uint32_t)(int16_t)w[1];
}

/* Can the drive's controller play sound sectors that the CPU gives it (cd_stream_sound)? It says at once that there
 * is room for one if it is asked to; emulators do not have this. Its interrupts stay off. */
static inline int sound_map_found(void) {
    volatile uint8_t *cd = (volatile uint8_t *)(uintptr_t)0xbf801800u;
    enum { READY = 0x10, CLEAR = 0x3f };
    cd[0] = 1; cd[2] = 0; cd[3] = CLEAR;
    cd[0] = 0; cd[3] = 0; cd[3] = 0x20;
    util_delay_us(50);
    cd[0] = 1;
    const int found = (cd[3] & READY) != 0;
    cd[3] = CLEAR;
    cd[0] = 0; cd[3] = 0;
    return found;
}
#endif
