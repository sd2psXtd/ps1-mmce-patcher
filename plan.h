#ifndef MMCE_GAME_PATCHER_PLAN_H
#define MMCE_GAME_PATCHER_PLAN_H

#include <stdint.h>

/* Caller-owned, bounded data. Addresses and word values are guest values.
 * The caller must ensure words stays stable during validation and application.
 * generation is a nonzero, non-reused identifier assigned by the module gate. */
#define PATCH_PLAN_MAX_ENTRIES 368u

typedef struct {
    uint32_t base;
    uint32_t word_count;
    const uint32_t *words;
    uint32_t generation;
    /* `hole` zero words from word hole_at on are not in memory (image.h); 0: none. */
    uint32_t hole_at, hole;
} patch_image;

typedef enum {
    PATCH_WORD = 0,
    PATCH_J = 1,
    PATCH_JAL = 2,
    /* J at a detector-proven function entry. Its delay slot (address + 4)
     * must be rewritten to NOP by a PATCH_WORD entry in the same plan; the
     * displaced original pair must not contain a control transfer. Callers
     * must separately screen for transfers/pointers to address + 4. */
    PATCH_ENTRY_J = 3,
    /* Retarget an existing direct J/JAL (opcode preserved) to replacement.
     * Its delay slot and predecessor are unchanged, so only the original
     * opcode, the reviewed target interval and the segment are checked. */
    PATCH_RETARGET = 4
} patch_kind;

typedef struct {
    uint32_t address;
    uint32_t expected;
    /* PATCH_WORD: literal replacement. PATCH_J/JAL/ENTRY_J: target address. */
    uint32_t replacement;
    /* The detector binding from which this write derives, in words from address. */
    int16_t origin;
    uint8_t dependencies;
    uint8_t kind;
} patch_entry;

typedef struct {
    uint32_t count;
    /* These masks are provided by a reviewed family contract and detector.
     * A match alone must never set them. */
    uint32_t required_dependencies;
    uint32_t resolved_dependencies;
    /* Reviewed executable target interval for J/JAL, in guest words. */
    uint32_t jump_base;
    uint32_t jump_words;
    patch_entry entries[PATCH_PLAN_MAX_ENTRIES];
} patch_plan;

typedef struct {
    uint32_t generation;
    uint32_t image_base;
    uint32_t image_words;
    patch_plan plan;
} patch_record;

typedef enum {
    PATCH_OK = 0,
    PATCH_ALREADY_APPLIED,
    PATCH_INVALID,
    PATCH_BOUNDS,
    PATCH_DEPENDENCY,
    PATCH_OVERLAP,
    PATCH_PREIMAGE,
    PATCH_INSTRUCTION,
    PATCH_JUMP_RANGE
} patch_result;

/* Validate a complete staged plan without writing memory. No game is authorized
 * merely by passing this structural validator. This implementation supports
 * direct words and J/JAL fixups only; veneers and trampolines are unsupported.
 * The overwritten instruction and its predecessor must be in the conservative
 * relocatable subset. A J/JAL requires an unmodified in-range NOP delay slot.
 * This structural check does not prove entry safety, incoming edges, displaced
 * instruction semantics or whether a delay slot is reached from another path.
 * Callers must independently prove all of these before any game use.
 * A same-generation repeat is accepted only with an exact recorded plan and
 * every applied word still present. The record must be retained by trusted code
 * and invalidated before the generation can be reused. */
patch_result patch_plan_validate(const patch_image *image, const patch_plan *plan,
                                 const patch_record *record);

/* Resolve one entry after successful validation. */
uint32_t patch_plan_word(const patch_entry *entry);

/* Record only after the platform has written and verified all words. This checks
 * the resulting image, but the platform owns quiescence, IRQ state and cache
 * synchronization. Do not publish a record after a failed or partial commit. */
patch_result patch_plan_record(const patch_image *image, const patch_plan *plan,
                               patch_record *record);

#endif
