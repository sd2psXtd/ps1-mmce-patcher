#ifndef MMCE_GAME_PATCHER_EXEC_DESCRIPTOR_H
#define MMCE_GAME_PATCHER_EXEC_DESCRIPTOR_H

#include <stdint.h>
#include <stddef.h>

#define PV2_REDIRECT_RETURNING 4u
#define PV2_EXEC_CONFIG_BYTES 20u
#define PV2_EXEC_SESSION_BYTES 16u
#define PV2_EXEC_UNARMED 0x0000000du  /* MIPS break */

/* The first ten words of the BIOS Exec descriptor. Keep this layout usable by
 * both host tools and guest code. */
typedef struct {
    uint32_t entry;
    uint32_t gp;
    uint32_t text_addr;
    uint32_t text_size;
    uint32_t data_addr;
    uint32_t data_size;
    uint32_t bss_addr;
    uint32_t bss_size;
    uint32_t stack_addr;
    uint32_t stack_offset;
} pv2_exec_descriptor;

struct pv2_exec_manifest {
    pv2_exec_descriptor descriptor;
    uint32_t segments[17];
    uint32_t swap_off;  /* swap area at the end of the pack (launcher open_swap) */
};

static inline int pv2_exec_stack_ok(const pv2_exec_descriptor *d) {
    if (!d->stack_addr) return 1;
    if (d->stack_offset > UINT32_MAX - d->stack_addr) return 0;
    uint32_t stack = d->stack_addr + d->stack_offset;
    return stack >= 0x80010000u && stack <= 0x80200000u && !(stack & 3u);
}

static inline int pv2_exec_fields_match(const pv2_exec_descriptor *a, const pv2_exec_descriptor *b) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (uint32_t i = 0; i < offsetof(pv2_exec_descriptor, stack_addr); ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}

static inline int pv2_exec_shape(const pv2_exec_descriptor *d) {
    if (!d || d->text_addr < 0x80010000u || d->text_addr >= 0x80200000u ||
        ((d->text_addr | d->text_size | d->entry) & 3u) || !d->text_size ||
        d->text_size > 0x80200000u - d->text_addr ||
        d->entry < d->text_addr || d->entry - d->text_addr >= d->text_size ||
        d->data_size || d->bss_size)
        return 0;

    return pv2_exec_stack_ok(d);
}

/* Compare a candidate returning-overlay descriptor with the expected one and
 * a separately verified, already loaded text range. Pointer bounds and memory
 * contents are the caller's responsibility. Exec permits a stack override. */
static inline int pv2_exec_match(const pv2_exec_descriptor *live,
                                const pv2_exec_descriptor *expected,
                                uint32_t loaded_text_addr,
                                uint32_t loaded_text_size) {
    return expected && pv2_exec_shape(live) &&
           live->text_addr == loaded_text_addr && live->text_size == loaded_text_size &&
           pv2_exec_fields_match(live, expected);
}

/* Check the trusted pack's text, ignoring the per-launch redirect fixups.
 * Offsets are relative to the start of the packed EXE, including its header. */
static inline uint32_t pv2_exec_fingerprint(const uint8_t *text, uint32_t size,
                                            uint32_t config, uint32_t session) {
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t offset = 2048u + i;
        uint8_t byte = text[i];
        if (offset - config < PV2_EXEC_CONFIG_BYTES || offset - session < PV2_EXEC_SESSION_BYTES) byte = 0;
        hash = (hash ^ byte) * 16777619u;
    }
    return hash;
}

#endif
