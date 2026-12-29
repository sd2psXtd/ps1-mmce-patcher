#ifndef MMCE_GAME_PATCHER_LIBCD_DETECT_H
#define MMCE_GAME_PATCHER_LIBCD_DETECT_H
/* Guest-side Psy-Q libcd function locator. Freestanding, allocation-free; the
 * caller owns the image view and the bounded workspace. Recognition is not
 * authorization: a resolved address names an SDK function body, it does not
 * prove that the hook set is complete or that patching is safe. */
#include <stdint.h>
#include <stddef.h>
#include "image.h"
#include "families/libcd_names.h"

/* Largest counts seen in the 7,671 programs of the corpus: 2425 (The X-Files; all others up to 1592) and 75. */
enum { PV2_LIBCD_MAX_HITS = 2496, PV2_LIBCD_MAX_ACCEPTED = 128, PV2_LIBCD_FILTER_BITS = 8192 };

struct pv2_libcd_hit { uint32_t address; uint16_t body; uint16_t accepted; };
/* words: body length of the accepting signature (minimum if several). */
struct pv2_libcd_accept { uint32_t address; uint16_t name; uint16_t words; };

struct pv2_libcd_workspace {
    struct pv2_libcd_hit hits[PV2_LIBCD_MAX_HITS];
    struct pv2_libcd_accept accepted[PV2_LIBCD_MAX_ACCEPTED];
    uint32_t filter[PV2_LIBCD_FILTER_BITS / 32];   /* anchor keys, see libcd_detect.c */
};

enum pv2_libcd_status {
    PV2_LIBCD_OK = 0,
    PV2_LIBCD_BAD_ARGUMENT,
    PV2_LIBCD_HIT_OVERFLOW,      /* workspace exhausted: result unusable */
    PV2_LIBCD_ACCEPT_OVERFLOW
};

/* Per name: 0 = not found, 1 = unique (address valid), >1 = ambiguous,
 * UINT32_MAX = conflicting call-rule evidence (unresolved). */
struct pv2_libcd_result {
    enum pv2_libcd_status status;
    uint32_t hit_count, accepted_count;
    uint32_t count[PV2_LIBCD_NAMES];
    uint32_t address[PV2_LIBCD_NAMES];
};

void pv2_libcd_detect(const pv2_image *image, struct pv2_libcd_workspace *ws,
                      struct pv2_libcd_result *out);

#ifdef PV2_LIBCD_BODY_KEYS
/* Host-only inspection of matched signatures belonging to final accepted pairs. */
int pv2_libcd_body_key(const struct pv2_libcd_workspace *ws,
                       const struct pv2_libcd_result *result, uint32_t hit,
                       uint16_t *name, uint32_t *hash1, uint32_t *hash2,
                       uint16_t *words);
#endif

#endif
