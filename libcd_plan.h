#ifndef MMCE_GAME_PATCHER_LIBCD_PLAN_H
#define MMCE_GAME_PATCHER_LIBCD_PLAN_H
/* Turn a libcd detection into a staged entry-veneer plan. Every requested hook
 * name must resolve to exactly one address; otherwise no plan is produced.
 * The plan is still subject to patch_plan_validate and the guarded commit. */
#include "libcd_detect.h"
#include "plan.h"

struct pv2_hook { uint16_t name; uint32_t target; };

enum pv2_libcd_plan_status {
    PV2_PLAN_OK = 0,
    PV2_PLAN_BAD_ARGUMENT,
    PV2_PLAN_DETECT_FAILED,
    PV2_PLAN_UNRESOLVED,        /* detail = name */
    PV2_PLAN_OUTSIDE_IMAGE,     /* detail = name */
    PV2_PLAN_INTERIOR_REFERENCE,/* detail = name: transfer/pointer to entry+4 */
    PV2_PLAN_TOO_LARGE,
    PV2_PLAN_REJECTED           /* detail = patch_result from validation */
};

/* Reject a direct J/JAL/branch target, an exact KSEG0 literal word, or a
 * LUI-built address (any KSEG0/KSEG1/mirror alias) in [start + 4, end). Returns 1 when clear. Bounded raw-word screen over the
 * supplied image; not a proof about computed or out-of-image references. */
int pv2_screen_interior(const pv2_image *image, uint32_t start, uint32_t end);

enum pv2_libcd_plan_status pv2_libcd_make_plan(
    const pv2_image *image, const patch_image *words,
    const struct pv2_libcd_result *detected,
    const struct pv2_hook *hooks, uint32_t hook_count,
    uint32_t jump_base, uint32_t jump_words,
    patch_plan *out, uint32_t *detail);

#endif
