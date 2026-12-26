#include "guarded_commit.h"
#include <assert.h>
#include <setjmp.h>
#include <string.h>

static jmp_buf fatal_exit;
static uint32_t memory_words[8];
static patch_image image;
static patch_plan plan;
static patch_record record;
static int saves, restores, flushes, fatals, read_count;
static int race_before_mask, corrupt_after_write, flush_error;

static uint32_t irq_save(void *ctx) {
    (void)ctx;
    ++saves;
    if (race_before_mask) memory_words[2] ^= 1u;
    return 0x40000401u;
}
static void irq_restore(void *ctx, uint32_t state) {
    (void)ctx;
    assert(state == 0x40000401u);
    ++restores;
}
static int read_word(void *ctx, volatile uint32_t *address, uint32_t *value) {
    (void)ctx;
    *value = *address;
    ++read_count;
    if (corrupt_after_write && read_count >= 3) *value ^= 1u;
    return 0;
}
static int flush_code(void *ctx) {
    (void)ctx;
    ++flushes;
    return flush_error;
}
static void fatal(void *ctx, uint32_t reason) {
    (void)ctx;
    assert(reason == P2_COMMIT_VERIFY_FAILED ||
           reason == P2_COMMIT_CACHE_FLUSH_FAILED);
    ++fatals;
    longjmp(fatal_exit, 1);
}
static struct p2_commit_ops ops = {
    0, irq_save, irq_restore, read_word, flush_code, fatal
};

static void setup(void) {
    memset(memory_words, 0, sizeof(memory_words));
    memory_words[1] = 0x24030002u; /* previous instruction: ADDIU */
    memory_words[2] = 0x24020001u; /* target preimage: ADDIU */
    memory_words[3] = 0;           /* binding origin: NOP */
    image.base = 0x80010000u;
    image.word_count = 8;
    image.words = memory_words;
    image.generation = 7;
    memset(&plan, 0, sizeof(plan));
    plan.count = 1;
    plan.entries[0].address = image.base + 8;
    plan.entries[0].expected = memory_words[2];
    plan.entries[0].replacement = 0x24020003u;
    plan.entries[0].origin = (int16_t)((image.base + 12 - plan.entries[0].address) / 4);
    plan.entries[0].kind = PATCH_WORD;
    memset(&record, 0, sizeof(record));
    saves = restores = flushes = fatals = read_count = 0;
    race_before_mask = corrupt_after_write = flush_error = 0;
}

int main(void) {
    setup();
    assert(p2_guarded_commit(&image, &plan, &record, &ops) == P2_COMMIT_OK);
    assert(memory_words[2] == 0x24020003u && flushes == 1 && restores == 1);
    assert(p2_guarded_commit(&image, &plan, &record, &ops) == P2_COMMIT_OK);
    assert(saves == 1 && restores == 1 && flushes == 1); /* recorded repeat */

    setup();
    race_before_mask = 1;
    assert(p2_guarded_commit(&image, &plan, &record, &ops) == P2_COMMIT_PLAN_REJECTED);
    assert(memory_words[2] != 0x24020003u && restores == 1 && flushes == 0);

    setup();
    plan.entries[1] = plan.entries[0];
    plan.count = 2;
    assert(p2_guarded_commit(&image, &plan, &record, &ops) == P2_COMMIT_PLAN_REJECTED);
    assert(memory_words[2] == 0x24020001u && saves == 0);

    setup();
    corrupt_after_write = 1;
    if (setjmp(fatal_exit) == 0) {
        (void)p2_guarded_commit(&image, &plan, &record, &ops);
        assert(0 && "post-write verification failure returned");
    }
    assert(fatals == 1 && saves == 1 && restores == 0 && flushes == 0);

    setup();
    flush_error = 1;
    if (setjmp(fatal_exit) == 0) {
        (void)p2_guarded_commit(&image, &plan, &record, &ops);
        assert(0 && "cache failure returned");
    }
    assert(fatals == 1 && saves == 1 && restores == 0 && flushes == 1);
    return 0;
}
