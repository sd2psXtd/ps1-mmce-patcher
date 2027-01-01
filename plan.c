#include "plan.h"

static int image_valid(const patch_image *image)
{
    if (!image || !image->words || !image->generation || (image->base & 3u))
        return 0;
    if (image->hole > image->word_count || image->hole_at > image->word_count - image->hole)
        return 0;
    /* End must be representable; wrapping address spaces are never accepted. */
    return image->word_count && image->word_count <= (0xffffffffu - image->base) / 4u;
}

static int image_index(const patch_image *image, uint32_t address, uint32_t *index)
{
    uint32_t offset;
    if ((address & 3u) || address < image->base)
        return 0;
    offset = address - image->base;
    if (offset / 4u >= image->word_count || offset / 4u - image->hole_at < image->hole)
        return 0;
    *index = offset / 4u;
    return 1;
}

/* Word `index` of the image; those of the hole are zeros. */
static uint32_t image_word(const patch_image *image, uint32_t index)
{
    if (index < image->hole_at)
        return image->words[index];
    return index - image->hole_at < image->hole ? 0u : image->words[index - image->hole];
}

/* Instructions that neither transfer control nor encode an address relative to the PC. No coprocessor, trap,
 * privileged or unknown opcode is among them. Needed, but not enough, to move an instruction; nothing here emits a
 * trampoline. */
static int supported_original(uint32_t word)
{
    uint32_t op = word >> 26;
    if (op == 0) {
        switch (word & 63u) {
        case 0: case 2: case 3: case 4: case 6: case 7: /* shifts */
        case 16: case 17: case 18: case 19: /* hi/lo moves */
        case 24: case 25: case 26: case 27: /* multiply/divide */
        case 32: case 33: case 34: case 35: case 36: case 37:
        case 38: case 39: case 42: case 43: /* ALU */
            return 1;
        default:
            return 0;
        }
    }
    switch (op) {
    case 8: case 9: case 10: case 11: case 12: case 13: case 14: case 15:
    case 32: case 33: case 34: case 35: case 36: case 37: case 38:
    case 40: case 41: case 42: case 43: case 46:
        return 1;
    default:
        return 0;
    }
}

/* MIPS-I load delay: the instruction after a load still observes the old
 * value of the load's target. Report registers an admitted word reads. */
static int is_load(uint32_t word)
{
    uint32_t op = word >> 26;
    return op >= 32u && op <= 38u;
}

static int reads_register(uint32_t word, uint32_t reg)
{
    uint32_t op = word >> 26, rs = (word >> 21) & 31u, rt = (word >> 16) & 31u;
    if (!reg)
        return 0;
    if (op == 0) {
        switch (word & 63u) {
        case 0: case 2: case 3: return rt == reg;          /* shift by sa */
        case 16: case 18: return 0;                         /* mfhi/mflo */
        case 17: case 19: return rs == reg;                 /* mthi/mtlo */
        default: return rs == reg || rt == reg;
        }
    }
    if (op == 15u)
        return 0;                                           /* lui */
    if (op == 34u || op == 38u || op >= 40u)
        return rs == reg || rt == reg;                      /* lwl/lwr, stores */
    return rs == reg;                                       /* ALU imm, loads */
}

uint32_t patch_plan_word(const patch_entry *entry)
{
    if (entry->kind == PATCH_WORD || entry->kind == PATCH_BOUND_WORD)
        return entry->replacement;
    if (entry->kind == PATCH_RETARGET)
        return (entry->expected & 0xfc000000u) | ((entry->replacement >> 2) & 0x03ffffffu);
    return (entry->kind == PATCH_JAL ? 0x0c000000u : 0x08000000u) |
           ((entry->replacement >> 2) & 0x03ffffffu);
}

static int same_entry(const patch_entry *a, const patch_entry *b)
{
    return a->address == b->address && a->expected == b->expected &&
           a->replacement == b->replacement && a->origin == b->origin &&
           a->dependencies == b->dependencies && a->kind == b->kind;
}

static int same_plan(const patch_plan *a, const patch_plan *b)
{
    uint32_t i;
    if (a->count != b->count || a->required_dependencies != b->required_dependencies ||
        a->resolved_dependencies != b->resolved_dependencies ||
        a->jump_base != b->jump_base || a->jump_words != b->jump_words)
        return 0;
    for (i = 0; i < a->count; ++i)
        if (!same_entry(&a->entries[i], &b->entries[i]))
            return 0;
    return 1;
}

static patch_result validate_shape(const patch_image *image, const patch_plan *plan)
{
    uint32_t i, j, index, pc, previous;
    if (!image_valid(image) || !plan || !plan->count || plan->count > PATCH_PLAN_MAX_ENTRIES)
        return PATCH_INVALID;
    if ((plan->resolved_dependencies & plan->required_dependencies) != plan->required_dependencies)
        return PATCH_DEPENDENCY;
    for (i = 0; i < plan->count; ++i) {
        const patch_entry *e = &plan->entries[i];
        if (!image_index(image, e->address, &index) ||
            !image_index(image, e->address + 4u * (uint32_t)(int32_t)e->origin, &index))
            return PATCH_BOUNDS;
        if ((e->dependencies & plan->required_dependencies) != e->dependencies ||
            (e->dependencies & plan->resolved_dependencies) != e->dependencies)
            return PATCH_DEPENDENCY;
        for (j = 0; j < i; ++j)
            if (plan->entries[j].address == e->address)
                return PATCH_OVERLAP;
        if (e->kind == PATCH_BOUND_WORD)
            continue;
        if (e->kind == PATCH_RETARGET) {
            uint32_t op = e->expected >> 26;
            if (op != 2u && op != 3u)
                return PATCH_INSTRUCTION;
            if ((e->replacement & 3u) || (plan->jump_base & 3u) || !plan->jump_words ||
                plan->jump_words > (0xffffffffu - plan->jump_base) / 4u ||
                e->replacement < plan->jump_base ||
                (e->replacement - plan->jump_base) / 4u >= plan->jump_words ||
                ((e->address + 4u) & 0xf0000000u) != (e->replacement & 0xf0000000u))
                return PATCH_JUMP_RANGE;
            continue;
        }
        if (!supported_original(e->expected))
            return PATCH_INSTRUCTION;
        /* Do not write a delay slot, or a word whose predecessor cannot be
         * decoded by this conservative subset. The first word of the image
         * has no predecessor. Use a staged predecessor's preimage so repeat
         * validation sees the same original instruction. */
        image_index(image, e->address, &index);
        if (index) {
            previous = image_word(image, index - 1u);
            for (j = 0; j < plan->count; ++j)
                if (plan->entries[j].address == e->address - 4u)
                    previous = plan->entries[j].expected;
            if (!supported_original(previous))
                return PATCH_INSTRUCTION;
            if (e->kind == PATCH_WORD && is_load(previous) &&
                reads_register(e->replacement, (previous >> 16) & 31u))
                return PATCH_INSTRUCTION;
        } else if (e->kind != PATCH_WORD) {
            return PATCH_INSTRUCTION;
        }
        if (e->kind == PATCH_WORD && !supported_original(e->replacement))
            return PATCH_INSTRUCTION;
        if (e->kind == PATCH_J || e->kind == PATCH_JAL || e->kind == PATCH_ENTRY_J) {
            uint32_t slot = 0xffffffffu;
            if (index + 1u >= image->word_count)
                return PATCH_INSTRUCTION;
            for (j = 0; j < plan->count; ++j)
                if (plan->entries[j].address == e->address + 4u)
                    slot = j;
            if (e->kind == PATCH_ENTRY_J) {
                /* The displaced second word must itself be relocatable and
                 * its planned replacement must be exactly NOP. */
                if (slot == 0xffffffffu || plan->entries[slot].kind != PATCH_WORD ||
                    plan->entries[slot].replacement != 0 ||
                    !supported_original(plan->entries[slot].expected))
                    return PATCH_INSTRUCTION;
            } else {
                /* The new control transfer will execute the next instruction
                 * in its delay slot. Only an unmodified NOP is supported. */
                if (image_word(image, index + 1u) != 0)
                    return PATCH_INSTRUCTION;
                if (slot != 0xffffffffu)
                    return PATCH_OVERLAP;
            }
            if ((e->replacement & 3u) || e->address > 0xfffffffbu)
                return PATCH_JUMP_RANGE;
            if ((plan->jump_base & 3u) || !plan->jump_words ||
                plan->jump_words > (0xffffffffu - plan->jump_base) / 4u ||
                e->replacement < plan->jump_base ||
                (e->replacement - plan->jump_base) / 4u >= plan->jump_words)
                return PATCH_JUMP_RANGE;
            pc = e->address + 4u;
            if ((pc & 0xf0000000u) != (e->replacement & 0xf0000000u))
                return PATCH_JUMP_RANGE;
        } else if (e->kind != PATCH_WORD) {
            return PATCH_INVALID;
        }
    }
    return PATCH_OK;
}

patch_result patch_plan_validate(const patch_image *image, const patch_plan *plan,
                                 const patch_record *record)
{
    uint32_t i, index;
    int applied = 0;
    patch_result result = validate_shape(image, plan);
    if (result != PATCH_OK)
        return result;
    if (record && record->generation == image->generation &&
        record->image_base == image->base && record->image_words == image->word_count &&
        record->plan.count <= PATCH_PLAN_MAX_ENTRIES && same_plan(&record->plan, plan))
        applied = 1;
    for (i = 0; i < plan->count; ++i) {
        image_index(image, plan->entries[i].address, &index);
        if (image_word(image, index) != (applied ? patch_plan_word(&plan->entries[i]) : plan->entries[i].expected))
            return PATCH_PREIMAGE;
    }
    return applied ? PATCH_ALREADY_APPLIED : PATCH_OK;
}

patch_result patch_plan_record(const patch_image *image, const patch_plan *plan,
                               patch_record *record)
{
    uint32_t i, index;
    patch_result result = validate_shape(image, plan);
    if (result != PATCH_OK || !record)
        return result == PATCH_OK ? PATCH_INVALID : result;
    for (i = 0; i < plan->count; ++i) {
        image_index(image, plan->entries[i].address, &index);
        if (image_word(image, index) != patch_plan_word(&plan->entries[i]))
            return PATCH_PREIMAGE;
    }
    record->generation = image->generation;
    record->image_base = image->base;
    record->image_words = image->word_count;
    record->plan = *plan;
    return PATCH_OK;
}
