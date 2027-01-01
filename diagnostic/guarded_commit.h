#ifndef MMCE_GAME_PATCHER_GUARDED_COMMIT_H
#define MMCE_GAME_PATCHER_GUARDED_COMMIT_H

#include <stdint.h>
#include "../plan.h"

/* irq_save_disable returns the prior interrupt state; irq_restore restores it
 * verbatim. read_word reads guest RAM at address. flush_instruction_cache
 * returns zero on success. fatal must not return: it halts the guest after a
 * write, verification, or cache-flush failure, so partial code cannot resume.
 */
struct p2_commit_ops {
    void *context;
    uint32_t (*irq_save_disable)(void *context);
    void (*irq_restore)(void *context, uint32_t prior_state);
    int (*read_word)(void *context, volatile uint32_t *address, uint32_t *value);
    int (*flush_instruction_cache)(void *context);
    void (*fatal)(void *context, uint32_t reason);
};

enum p2_commit_result {
    P2_COMMIT_OK = 0,
    P2_COMMIT_BAD_ARGUMENT,
    P2_COMMIT_PLAN_REJECTED,
    P2_COMMIT_GUARD_MISMATCH,
    P2_COMMIT_VERIFY_FAILED,
    P2_COMMIT_CACHE_FLUSH_FAILED
};

/* Integrates with the shared validated plan and optional repeat-application record.
 * Duplicates, overlaps, missing dependencies, bad preimages and unsafe entry
 * kinds are rejected by patch_plan_validate before stores. The plan and image
 * must remain stable through this call. PATCH_ALREADY_APPLIED is a no-op.
 * On any failure after the first store, fatal is called and IRQs remain masked.
 */
enum p2_commit_result p2_guarded_commit(const patch_image *image,
                                        const patch_plan *plan,
                                        patch_record *record,
                                        const struct p2_commit_ops *ops);

#endif
