#include "../plan.h"
#include "../launcher/console_check.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t words[8];
static patch_image image;
static patch_plan plan;
static patch_record record;

static void reset(void)
{
    memset(words, 0, sizeof(words));
    memset(&plan, 0, sizeof(plan));
    memset(&record, 0, sizeof(record));
    image.base = 0x80010000u;
    image.word_count = 8;
    image.words = words;
    image.generation = 1;
    words[1] = 0x24020001u;
    words[4] = 0x24030002u;
    plan.count = 2;
    plan.required_dependencies = 3;
    plan.resolved_dependencies = 3;
    plan.jump_base = 0x80020000u;
    plan.jump_words = 8;
    plan.entries[0] = (patch_entry){0x80010004u, words[1], 0x24020003u,
                                     -1, 1, PATCH_WORD};
    plan.entries[1] = (patch_entry){0x80010010u, words[4], 0x80020000u,
                                     -4, 2, PATCH_JAL};
}

static void entry_veneer_tests(void)
{
    reset();
    words[2] = 0x27bdffe8u; /* addiu sp, sp, -24 */
    words[3] = 0xafbf0010u; /* sw ra, 16(sp) */
    plan.count = 2;
    plan.required_dependencies = plan.resolved_dependencies = 1;
    plan.entries[0] = (patch_entry){0x80010008u, words[2], 0x80020000u, 0, 1, PATCH_ENTRY_J};
    plan.entries[1] = (patch_entry){0x8001000cu, words[3], 0, -1, 1, PATCH_WORD};
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_OK);
    assert(patch_plan_word(&plan.entries[0]) == 0x08008000u);
    plan.entries[1].replacement = 0x24020001u;     /* delay slot must be NOP */
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    plan.entries[1].replacement = 0;
    plan.count = 1;                                /* missing delay-slot write */
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    plan.count = 2;
    words[3] = plan.entries[1].expected = 0x10000003u; /* displaced branch */
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    words[3] = plan.entries[1].expected = 0xafbf0010u;
    plan.entries[0].replacement = 0x80030000u;     /* outside reviewed targets */
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_JUMP_RANGE);
}

static void retarget_tests(void)
{
    reset();
    words[2] = 0x0c004000u;   /* jal 0x80010000 */
    plan.count = 1;
    plan.entries[0] = (patch_entry){0x80010008u, words[2], 0x80020010u, 0, 1, PATCH_RETARGET};
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_OK);
    assert(patch_plan_word(&plan.entries[0]) == 0x0c008004u);
    plan.entries[0].replacement = 0x80030000u;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_JUMP_RANGE);
    plan.entries[0].replacement = 0x80020010u;
    words[2] = plan.entries[0].expected = 0x24020001u;   /* not a J/JAL */
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
}
static void bound_word_tests(void)
{
    reset();
    words[0] = 0x08004002u;   /* a known pair beginning with a control transfer */
    plan.entries[0] = (patch_entry){image.base, words[0], 0x03e00008u, 0, 1, PATCH_BOUND_WORD};
    plan.entries[1] = (patch_entry){image.base + 4u, words[1], 0x24020001u, 0, 1, PATCH_BOUND_WORD};
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_OK);
    words[1] ^= 1u;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_PREIMAGE);
    plan.entries[1] = plan.entries[0];
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_OVERLAP);
}

/* A program with a run of zeros that is not in memory (image.h): every plan gives the same as
 * with the complete image, and a write into the run is refused. */
static void hole_tests(void)
{
    static uint32_t all[64];
    enum { AT = 20, HOLE = 24 };
    reset();
    for (uint32_t i = 0; i < 64; ++i) all[i] = i < AT - 4 || i >= AT + HOLE + 4 ? 0x24020000u + i : 0;
    all[50] = 0x0c004000u; all[58] = 0;
    static uint32_t cut[64 - HOLE];
    for (uint32_t i = 0; i < 64 - HOLE; ++i) cut[i] = all[i < AT ? i : i + HOLE];
    patch_image whole = {0x80010000u, 64, all, 1, 0, 0}, holed = {0x80010000u, 64, cut, 1, AT, HOLE};
    uint32_t good = 0;
    for (uint32_t kind = PATCH_WORD; kind <= PATCH_RETARGET; ++kind)
        for (uint32_t i = 0; i < 66; ++i) {
            const uint32_t at = 0x80010000u + 4u * i, was = i < 64 ? all[i] : 0;
            plan.count = 1; plan.required_dependencies = plan.resolved_dependencies = 1;
            plan.entries[0] = (patch_entry){at, was, kind == PATCH_WORD ? 0x24030001u : 0x80020000u, 0, 1, (uint8_t)kind};
            const patch_result a = patch_plan_validate(&whole, &plan, 0), b = patch_plan_validate(&holed, &plan, 0);
            if (i >= AT && i < AT + HOLE) assert(b == PATCH_BOUNDS);
            else assert(a == b);
            good += b == PATCH_OK;
        }
    assert(good > 40);
    holed.hole_at = 41;            /* reaches past the end */
    assert(patch_plan_validate(&holed, &plan, 0) == PATCH_INVALID);
    holed.hole_at = 0; holed.hole = 65;
    assert(patch_plan_validate(&holed, &plan, 0) == PATCH_INVALID);
}

/* Use the launcher's actual entries, including at the first word of the image. */
static void check_bypass_tests(void)
{
    for (unsigned off = 0; off <= 2; off += 2) {
        for (int europe = 0; europe <= 1; ++europe) {
            reset();
            uint32_t at = image.base + 4u * off;
            words[off] = 0x3c03bfc8u; words[off + 1] = 0x9063ff52u;
            plan.count = pv2_check_patch(plan.entries, at, words[off], europe);
            assert(plan.count == (unsigned)!europe);
            if (!europe) {
                assert(patch_plan_validate(&image, &plan, 0) == PATCH_OK);
                assert(plan.entries[0].address == at + 4 && patch_plan_word(plan.entries) == 0x24030045u);
                words[off + 1] ^= 1;
                assert(patch_plan_validate(&image, &plan, 0) == PATCH_PREIMAGE);
            }
            words[off] = 0x24020001u;
            plan.count = pv2_check_patch(plan.entries, at, words[off], europe);
            assert(plan.count == 1 && patch_plan_validate(&image, &plan, 0) == PATCH_OK);
            assert(plan.entries[0].address == at && patch_plan_word(plan.entries) == 0x24020000u);
            words[off] ^= 2;
            assert(patch_plan_validate(&image, &plan, 0) == PATCH_PREIMAGE);
        }
    }
    reset();
    words[0] = 0x08004000u;   /* a jump at the image start still needs its delay slot */
    plan.count = 1; plan.required_dependencies = plan.resolved_dependencies = 1;
    plan.entries[0] = (patch_entry){image.base, words[0], 0x80020000u, 0, 1, PATCH_J};
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
}

int main(void)
{
    retarget_tests();
    bound_word_tests();
    hole_tests();
    entry_veneer_tests();
    check_bypass_tests();
    /* Load-delay hazard: replacement after lw v0 must not read v0. */
    reset();
    words[0] = 0x8c820000u;              /* lw v0, 0(a0) */
    plan.entries[0].replacement = 0x24430001u; /* addiu v1, v0, 1 */
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    plan.entries[0].replacement = 0x24830001u; /* addiu v1, a0, 1 */
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_OK);
    plan.entries[0].replacement = 0xac620000u; /* sw v0, 0(v1) */
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    reset();
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_OK);
    assert(patch_plan_word(&plan.entries[1]) == 0x0c008000u);
    plan.resolved_dependencies = 1;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_DEPENDENCY);
    plan.resolved_dependencies = 3;
    plan.entries[1].dependencies = 4;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_DEPENDENCY);
    reset();
    plan.entries[1].address = plan.entries[0].address; plan.entries[1].origin = 0;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_OVERLAP);
    reset();
    plan.entries[1].address = image.base + 32;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_BOUNDS);
    plan.entries[1].address = image.base + 3;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_BOUNDS);
    reset();
    plan.entries[0].origin = (int16_t)((int32_t)(image.base - 4 - plan.entries[0].address) / 4);
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_BOUNDS);
    reset();
    words[4] ^= 1;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_PREIMAGE);
    reset();
    plan.entries[0].expected = words[1] = 0x10000000u;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    reset();
    words[0] = 0x10000001u;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    reset();
    plan.entries[0].replacement = 0x08000000u;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    reset();
    words[5] = 0x24020000u;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    reset();
    plan.entries[0].address = image.base + 20u;
    plan.entries[0].expected = 0;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_OVERLAP);
    reset();
    plan.entries[1].address = image.base + 28u;
    plan.entries[1].expected = 0;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INSTRUCTION);
    reset();
    plan.entries[1].replacement = 0x90020000u;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_JUMP_RANGE);
    plan.entries[1].replacement = 0x80020001u;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_JUMP_RANGE);
    reset();
    image.base = 0xfffffffcu;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INVALID);
    reset();
    plan.count = PATCH_PLAN_MAX_ENTRIES + 1;
    assert(patch_plan_validate(&image, &plan, 0) == PATCH_INVALID);
    reset();
    /* A record cannot be created before every replacement was written. */
    assert(patch_plan_record(&image, &plan, &record) == PATCH_PREIMAGE);
    words[1] = patch_plan_word(&plan.entries[0]);
    assert(patch_plan_record(&image, &plan, &record) == PATCH_PREIMAGE);
    words[4] = patch_plan_word(&plan.entries[1]);
    assert(patch_plan_record(&image, &plan, &record) == PATCH_OK);
    assert(patch_plan_validate(&image, &plan, &record) == PATCH_ALREADY_APPLIED);
    words[4] ^= 1;
    assert(patch_plan_validate(&image, &plan, &record) == PATCH_PREIMAGE);
    words[4] ^= 1;
    image.generation++;
    assert(patch_plan_validate(&image, &plan, &record) == PATCH_PREIMAGE);
    image.generation--;
    plan.entries[0].replacement ^= 1;
    assert(patch_plan_validate(&image, &plan, &record) == PATCH_PREIMAGE);
    puts("plan tests passed");
    return 0;
}
