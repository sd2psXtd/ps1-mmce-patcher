/* SPDX-License-Identifier: MIT
 *
 * Psy-Q start-up recognition: where a game's heap ends and its stack starts.
 *
 * The Psy-Q crt0 clears BSS, sets $sp from _ramsize, then calls
 * InitHeap(heap_base, ramsize - stacksize - heap_base). Everything between
 * the heap end and $sp is the stack reserve; its low part is the only RAM a
 * Psy-Q game reliably leaves alone (as long as its stack stays shallower than
 * the reserve minus what we put there).
 */
#ifndef PV2_CRT0_H
#define PV2_CRT0_H
#include <stdint.h>

struct pv2_crt0 { uint32_t heap_base, heap_end, sp; };

/* Interpret the straight-line start-up code at `entry` (constants only; loads
 * read the image, branches fall through) up to the first JAL, run its delay
 * slot, and take $a0/$a1 as InitHeap's arguments. Returns 0 when $sp, $a0 and
 * $a1 are all known constants that form a plausible heap below the stack. */
int pv2_crt0_analyse(const uint8_t *text, uint32_t base, uint32_t size, uint32_t entry, struct pv2_crt0 *out);

/* Lowest KSEG0 address in [lo, hi_end) (KSEG1/KUSEG and 2 MiB RAM mirrors
 * folded) that the code builds as a constant (lui + addiu/ori, or a bare lui
 * never combined with an offset: Castlevania SotN's InitHeap(0x801f0000,
 * 0x7800)) or accesses (lui + load/store); 0 if none. A game with its own memory map (Tony Hawk's
 * Pro Skater 2: its allocator's heap ends at 0x801fe000, past InitHeap's end)
 * uses its "stack reserve" itself. Constants in the top few KiB below $sp are
 * stack-top bookkeeping (Metal Gear Solid 0x801fff00), so callers pass
 * hi_end = $sp - 4 KiB. */
uint32_t pv2_high_refs(const uint8_t *text, uint32_t size, uint32_t lo, uint32_t hi_end);

#define PV2_STACK_WINDOW_BASE 0x801f0000u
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
enum pv2_stack_window_status pv2_stack_window(const uint8_t *text, uint32_t base, uint32_t size,
                                               uint32_t entry, int module, struct pv2_stack_window *out);

#endif
