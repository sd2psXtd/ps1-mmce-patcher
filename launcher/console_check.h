#ifndef PV2_CONSOLE_CHECK_H
#define PV2_CONSOLE_CHECK_H
#include "../plan.h"

/* First entry of an empty plan, only for a complete find_check match.
 * The short initialiser stores state zero (done). In the long one, replace
 * only the byte load: the next instruction sets $2 independently. */
static inline unsigned pv2_check_patch(patch_entry *entry, uint32_t at, uint32_t first, int european_rom) {
    if (first == 0x24020001u)
        *entry = (patch_entry){at, 0x24020001u, 0x24020000u, 0, 1, PATCH_WORD};
    else if (!european_rom)
        *entry = (patch_entry){at + 4u, 0x9063ff52u, 0x24030045u, 0, 1, PATCH_WORD};
    else return 0;
    return 1;
}
#endif
