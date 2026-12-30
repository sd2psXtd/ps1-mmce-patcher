/* The file CONSOLE.DAT (docs/FILES.md) for the companion app (console.h). What is in it comes from the same
 * functions that the patcher uses. Needs link.c. */
#include "console.h"
#include "payload_reloc.h"              /* struct pv2_range */
#include "console_facts.h"
#include "library.h"
#include "link.h"

#define CONSOLE_FILE HOME "/CONSOLE.DAT"
enum { EUROPEAN = 1, KERNEL_KNOWN = 2, SOUND_MAP = 4 };
typedef struct { char magic[4]; uint32_t version, flags, card_state, counter_flag; } console_t;

static console_t look(void) {
    console_t c = {{'M', 'C', 'O', 'N'}, 1, 0, find_card_state(), find_counter_flag()};
    const uint32_t kernel = kernel_hash();
    if (european()) c.flags |= EUROPEAN;
    if (kernel == pv2_kernels[0] || kernel == pv2_kernels[1]) c.flags |= KERNEL_KNOWN;
    if (sound_map_found()) c.flags |= SOUND_MAP;
    return c;
}

void console_note(mcfs_t *fs) {
    static console_t console;
    if (!console.version) console = look();
    if (!file_same(fs, CONSOLE_FILE, &console, sizeof console)) return;
    (void)mcfs_mkdir(fs, HOME);
    (void)file_write(fs, CONSOLE_FILE, &console, sizeof console);
}
