#include "guarded_commit.h"

static volatile uint32_t *entry_address(const patch_image *image,
                                        const patch_entry *entry) {
    uint32_t index = (entry->address - image->base) / 4u;
    /* image->words is the validated guest image. The platform is responsible
     * for proving its writable mapping and quiescing execution. */
    return (volatile uint32_t *)&image->words[index];
}

static int read_word(const struct p2_commit_ops *ops, volatile uint32_t *address,
                     uint32_t *value) {
    return ops->read_word(ops->context, address, value) == 0;
}

static enum p2_commit_result fatal_result(const struct p2_commit_ops *ops,
                                          enum p2_commit_result result) {
    ops->fatal(ops->context, (uint32_t)result);
    /* A broken fatal hook must still never resume partially patched code. */
    for (;;) { }
    return result; /* unreachable; keeps GCC's -Wreturn-type quiet */
}

enum p2_commit_result p2_guarded_commit(const patch_image *image,
                                        const patch_plan *plan,
                                        patch_record *record,
                                        const struct p2_commit_ops *ops) {
    uint32_t i, value;
    uint32_t prior_state;
    patch_result validation;

    if (!image || image->hole || !plan || !record || !ops || !ops->irq_save_disable ||
        !ops->irq_restore || !ops->read_word ||
        !ops->flush_instruction_cache || !ops->fatal)
        return P2_COMMIT_BAD_ARGUMENT;

    validation = patch_plan_validate(image, plan, record);
    if (validation == PATCH_ALREADY_APPLIED)
        return P2_COMMIT_OK;
    if (validation != PATCH_OK)
        return P2_COMMIT_PLAN_REJECTED;

    /* No plan words may change between this validation and commit. */
    for (i = 0; i < plan->count; ++i) {
        if (!read_word(ops, entry_address(image, &plan->entries[i]), &value) ||
            value != plan->entries[i].expected)
            return P2_COMMIT_GUARD_MISMATCH;
    }

    prior_state = ops->irq_save_disable(ops->context);
    /* Revalidate plan and all preimages under exclusion before first store. */
    validation = patch_plan_validate(image, plan, record);
    if (validation == PATCH_ALREADY_APPLIED) {
        ops->irq_restore(ops->context, prior_state);
        return P2_COMMIT_OK;
    }
    if (validation != PATCH_OK) {
        ops->irq_restore(ops->context, prior_state);
        return P2_COMMIT_PLAN_REJECTED;
    }
    for (i = 0; i < plan->count; ++i) {
        if (!read_word(ops, entry_address(image, &plan->entries[i]), &value) ||
            value != plan->entries[i].expected) {
            ops->irq_restore(ops->context, prior_state);
            return P2_COMMIT_GUARD_MISMATCH;
        }
    }

    for (i = 0; i < plan->count; ++i)
        *entry_address(image, &plan->entries[i]) = patch_plan_word(&plan->entries[i]);

    for (i = 0; i < plan->count; ++i) {
        if (!read_word(ops, entry_address(image, &plan->entries[i]), &value) ||
            value != patch_plan_word(&plan->entries[i]))
            return fatal_result(ops, P2_COMMIT_VERIFY_FAILED);
    }
    if (ops->flush_instruction_cache(ops->context) != 0)
        return fatal_result(ops, P2_COMMIT_CACHE_FLUSH_FAILED);
    if (patch_plan_record(image, plan, record) != PATCH_OK)
        return fatal_result(ops, P2_COMMIT_VERIFY_FAILED);
    ops->irq_restore(ops->context, prior_state);
    return P2_COMMIT_OK;
}
