/* SPDX-License-Identifier: MIT */
#ifndef PV2_RESIDENT_PLACE_H
#define PV2_RESIDENT_PLACE_H

#include "libcd_layout.h"
#include "payload_reloc.h"

/* Allow for kernel ranges, module splits and original libcd entry veneers. */
enum { PV2_RESIDENT_ENTRY_MAX = 64,
       PV2_RESIDENT_RANGE_CAP = PV2_LAYOUT_MAX_RANGES + 3 + 9 * 16 + 2 + PV2_RESIDENT_ENTRY_MAX };

struct pv2_resident_hooks {
    uint16_t names[PV2_LAYOUT_MAX_CALLS], entry_names[PV2_RESIDENT_ENTRY_MAX];
    uint32_t entries[PV2_RESIDENT_ENTRY_MAX];
    uint32_t name_count, called_count, entry_count;
};

/* Choose the smallest compatible variant and collect called and veneer names
 * in the order used by the launcher. */
const struct pv2_payload *pv2_resident_hooks(const struct pv2_payload *variants, uint32_t variant_count,
    const struct pv2_layout_result *layout, const struct pv2_libcd_result *detected,
    struct pv2_resident_hooks *hooks);

enum pv2_resident_notice {
    PV2_RESIDENT_DROP_UNCALLED,
    PV2_RESIDENT_DROP_IDLE,
    PV2_RESIDENT_TRY_WINDOW,
    PV2_RESIDENT_DROP_LOAD_EXEC
};

struct pv2_resident_request {
    const struct pv2_payload *payload;
    const struct pv2_layout_result *layout;
    const uint16_t *names;
    uint32_t name_count, called_count;
    const uint32_t *entries;
    uint32_t entry_count;
    const struct pv2_range *kernel;
    uint32_t kernel_count;
    struct pv2_range window;
    int mode, use_idle, load_exec, allow_window;
    uint32_t scratch_bytes;
    /* Remove live module ranges from every allocation pass, including scratch.
     * The callback edits ranges in place and returns their new count (<= cap). */
    uint32_t (*reserve_live)(void *, struct pv2_range *, uint32_t, uint32_t);
    uint32_t (*exclude_modules)(void *, struct pv2_range *, uint32_t, uint32_t);
    /* Without LoadExec: chunks reachable from keep_root (if set) go into the
     * ranges left by exclude_keep, the rest as usual (returning Exec: the
     * handoff stays clear of the module's segments, which are swapped). */
    const struct pv2_symref *keep_root;
    uint32_t (*exclude_keep)(void *, struct pv2_range *, uint32_t, uint32_t);
    void (*notify)(void *, enum pv2_resident_notice);
    void *context;
};

struct pv2_resident_result {
    uint32_t need_bytes, scratch;
    int in_libcd, use_idle, load_exec;
};

/* Search in launcher order. Bounds are half-open. Entry veneers reserve
 * eight bytes each. The original called names are the prefix of names.
 * Returns 0 on success, -1 for an inconsistent hook table, -2 for no room.
 * Addresses and needed chunks are usable only on success. */
int pv2_resident_place(const struct pv2_resident_request *request, uint8_t needed[PV2_MAX_CHUNKS],
                       uint32_t addr[PV2_MAX_CHUNKS], struct pv2_resident_result *result);
#endif
