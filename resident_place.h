/* SPDX-License-Identifier: MIT */
#ifndef PV2_RESIDENT_PLACE_H
#define PV2_RESIDENT_PLACE_H

#include "libcd_layout.h"
#include "payload_reloc.h"

/* Allow for kernel ranges, module splits and original libcd entry veneers. */
enum { PV2_RESIDENT_ENTRY_MAX = 64, PV2_RESIDENT_NAME_MAX = 96,
       PV2_RESIDENT_RANGE_CAP = PV2_LAYOUT_MAX_RANGES + 3 + 9 * 16 + 2 + PV2_RESIDENT_ENTRY_MAX };

struct pv2_resident_hooks {
    uint16_t names[PV2_RESIDENT_NAME_MAX], entry_names[PV2_RESIDENT_ENTRY_MAX];
    uint32_t entries[PV2_RESIDENT_ENTRY_MAX];
    uint32_t name_count, called_count, entry_count;
    uint32_t sure_count;   /* names[] from here on: for entries that only code outside of the program may use */
};

/* A word that may be no call at all (the run length table of an MDEC decoder, where CdFlush at 0x80040030 is run 3, level
 * 12: Big Bass World Championship) stays as it is, if a call there finds the way from the function's entry. */
static inline int pv2_leave_word(const struct pv2_resident_hooks *h, const struct pv2_layout_call *c, uint32_t word) {
    for (uint32_t e = 0; c->data && e < h->entry_count; ++e) if (((h->entries[e] >> 2 ^ word) & 0x7ffffu) == 0) return 1;
    return 0;
}

/* Choose the smallest compatible variant and collect called and veneer names
 * in the order used by the launcher. */
const struct pv2_payload *pv2_resident_hooks(const struct pv2_payload *variants, uint32_t variant_count,
    const struct pv2_layout_result *layout,
    struct pv2_resident_hooks *hooks);

/* What a resident had to do without, or needed (pv2_resident_result.lost: bits). */
enum pv2_resident_notice {
    PV2_RESIDENT_DROP_BASE,
    PV2_RESIDENT_DROP_SCAN,
    PV2_RESIDENT_DROP_UNCALLED,
    PV2_RESIDENT_DROP_IDLE,
    PV2_RESIDENT_TRY_WINDOW,
    PV2_RESIDENT_DROP_LOAD_EXEC,
    PV2_RESIDENT_DROP_AUDIO,
    PV2_RESIDENT_DROP_SOUND,
    PV2_RESIDENT_DROP_MDEC,
    PV2_RESIDENT_DROP_SKIP,
    PV2_RESIDENT_DROP_WHOLE,
    PV2_RESIDENT_DROP_THREADS,
    PV2_RESIDENT_NOTICES
};

struct pv2_resident_request {
    const struct pv2_payload *payload;
    const struct pv2_layout_result *layout;
    const uint16_t *names;
    uint32_t name_count, called_count, sure_count;   /* sure_count 0: all of them */
    const uint32_t *entries;
    uint32_t entry_count;
    const struct pv2_range *kernel;
    uint32_t kernel_count;
    struct pv2_range window;
    int mode, use_idle, load_exec, allow_window;   /* load_exec: PV2_NEED_LOAD_EXEC, PV2_NEED_LOAD, PV2_NEED_AUDIO */
    int may_drop_scan;   /* PV2_NEED_SCAN in mode: 1 the first thing to go after PV2_NEED_BASE, 2 only for PV2_NEED_SOUND */
    uint32_t scratch_bytes;
    struct pv2_range home;   /* end nonzero: what the resident writes (but the scratch block) must be in here */
    /* Remove live module ranges from every allocation pass, including scratch.
     * The callback edits ranges in place and returns their new count (<= cap). */
    uint32_t (*reserve_live)(void *, struct pv2_range *, uint32_t, uint32_t);
    void *context;
};

struct pv2_resident_result {
    uint32_t need_bytes, scratch;
    int in_libcd, use_idle, load_exec, parts;   /* parts: of PV2_OPTIONAL */
    unsigned lost;   /* 1 << enum pv2_resident_notice */
};

/* Search in launcher order. Bounds are half-open. Entry veneers reserve
 * eight bytes each. The original called names are the prefix of names.
 * Returns 0 on success, -1 for an inconsistent hook table, -2 for no room.
 * Addresses and needed chunks are usable only on success. */
int pv2_resident_place(const struct pv2_resident_request *request, uint8_t needed[PV2_MAX_CHUNKS],
                       uint32_t addr[PV2_MAX_CHUNKS], struct pv2_resident_result *result);
#endif
