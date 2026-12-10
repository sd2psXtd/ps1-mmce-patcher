#ifndef MMCE_GAME_PATCHER_IDLE_DETECT_H
#define MMCE_GAME_PATCHER_IDLE_DETECT_H
/* Psy-Q libetc VSync wait helper (from the Crash 2 proof of concept, verified 39-word
 * SDK helper with relocation fields decoded). The foreground wait loop's
 * "lw v0,16(sp); nop" at hook is replaced by "jal cd_idle_poll_thunk; nop",
 * so pending MMCE reads progress while the game waits for VBlank. */
#include <stdint.h>

struct pv2_idle_site { uint32_t hook, function, counter; };
/* Exactly one match in text (loaded at base, size bytes): 1 and *out;
 * none: 0; several: -1 (refused). */
int pv2_find_vsync_idle(const uint8_t *text, uint32_t base, uint32_t size, struct pv2_idle_site *out);
#endif

/* Psy-Q libetc VBlank handler (VSyncCallbacks): stores counter + 1 and calls
 * every non-null entry of a callback table (lui/addiu s0 table; lw v0,0(s0);
 * jalr v0; slti v0,s1,slots). Returns 1 and sets table/slots when exactly one matches. */
int pv2_find_vblank_table(const uint8_t *text, uint32_t base, uint32_t size, uint32_t counter,
                          uint32_t *table, uint32_t *slots);
