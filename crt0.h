/* SPDX-License-Identifier: MIT
 *
 * Psy-Q's start-up code: where a program's heap ends and its stack starts. It clears BSS, sets $sp from _ramsize,
 * then calls InitHeap(heap_base, ramsize - stacksize - heap_base). Between the end of the heap and $sp lies the stack
 * reserve. Its low part is RAM the program leaves alone, as long as its stack stays shallower than what we leave of
 * it. */
#ifndef PV2_CRT0_H
#define PV2_CRT0_H
#include "image.h"

struct pv2_crt0 { uint32_t heap_base, heap_end, sp; };

/* Goes through the straight-line start-up code at `entry` (constants only; loads read the image, branches fall
 * through) up to the first JAL and its delay slot, and takes $a0/$a1 as InitHeap's arguments. Returns 0 if $sp, $a0
 * and $a1 are known and form a plausible heap below the stack. */
int pv2_crt0_analyse(const pv2_image *im, uint32_t entry, struct pv2_crt0 *out);

/* Lowest KSEG0 address in [lo, hi_end) that the code builds as a constant (lui + addiu/ori, or a lui alone) or uses
 * (lui + load/store); 0 if none. KSEG1, KUSEG and mirrors of the RAM count as the same. A game with a memory map of
 * its own uses its "stack reserve" itself (Tony Hawk's Pro Skater 2). Constants in the top few KiB below $sp are
 * about the stack's top, so the caller passes hi_end = $sp - 0x180. */
uint32_t pv2_high_refs(const uint8_t *text, uint32_t size, uint32_t lo, uint32_t hi_end);

#define PV2_STACK_WINDOW_BASE 0x801f0c00u   /* a module can stage this range while the launcher is still there */
#define PV2_STACK_WINDOW_STAGE 0x8000u

enum pv2_stack_window_status {
    PV2_STACK_WINDOW_OK,
    PV2_STACK_WINDOW_UNKNOWN_CRT0,
    PV2_STACK_WINDOW_NO_RESERVE,
    PV2_STACK_WINDOW_GAME_REFERENCE,
    PV2_STACK_WINDOW_TOO_SMALL
};

struct pv2_stack_window {
    uint32_t start, end, heap_end, sp, reference;
};

/* Candidate stack reserve for the launcher. A refused window has zero bounds.
 * Boot windows stay within the launcher's high-RAM placement limits.
 * The module staging limit applies to both paths. */
enum pv2_stack_window_status pv2_stack_window(const pv2_image *im,
                                               uint32_t entry, int module, struct pv2_stack_window *out);

#endif
