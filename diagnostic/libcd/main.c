/* Phase 2 libcd diagnostic: the PS1 places an unmodified original game text at
 * its load address, hashes it, locates libcd functions with the generic
 * detector, builds an entry-veneer plan, commits it under the guarded commit,
 * then calls each patched entry to prove the redirect executes. No game
 * address is supplied by the host; only the load base comes from the EXE
 * header, exactly as the BIOS loader would use it. */
#include "../../libcd_plan.h"
#include "../guarded_commit.h"
#include "report.h"
#include "../../../crash2-mmce/launcher/core.h"

extern const uint8_t p3_game_text[], p3_game_text_end[];
extern const uint32_t p3_stubs[], p3_stubs_end[];
extern uint32_t p2_diag_irq_save(void);
extern void p2_diag_irq_restore(uint32_t prior_state);
extern void p2_diag_flush_code(void);

volatile struct p3_report p3_report;
static struct pv2_libcd_workspace workspace;
static struct pv2_libcd_result detected;
static patch_plan plan;
static patch_record record;

static const uint16_t core[P3_HOOKS] = {
    PV2_LIBCD_CdInit, PV2_LIBCD_CdControl, PV2_LIBCD_CdControlF, PV2_LIBCD_CdSync,
    PV2_LIBCD_CdDataSync, PV2_LIBCD_CdIntToPos, PV2_LIBCD_CdRead, PV2_LIBCD_CdReadSync
};

static uint32_t irq_save(void *c) { (void)c; return p2_diag_irq_save(); }
static void irq_restore(void *c, uint32_t s) {
    (void)c; p2_diag_irq_restore(s); ++p3_report.irq_restore_count;
}
static int read_word(void *c, volatile uint32_t *a, uint32_t *v) { (void)c; *v = *a; return 0; }
static int flush_code(void *c) { (void)c; p2_diag_flush_code(); ++p3_report.cache_flush_count; return 0; }
static void fatal(void *c, uint32_t reason) {
    (void)c;
    p3_report.commit_status = 0x80000000u | reason;
    p3_report.done = P3_REPORT_DONE;
    for (;;) { }
}
static const struct p2_commit_ops ops = { 0, irq_save, irq_restore, read_word, flush_code, fatal };

typedef uint32_t (*entry_fn)(uint32_t, uint32_t, uint32_t, uint32_t);

void p3_main(void) {
    volatile uint32_t *dst = (volatile uint32_t *)P3_GAME_BASE;
    const uint32_t *src = (const uint32_t *)p3_game_text;
    uint32_t bytes = (uint32_t)(p3_game_text_end - p3_game_text) & ~3u;
    uint32_t i, detail = 0;
    struct sha256 sha;
    pv2_image image;
    patch_image words;
    struct pv2_hook hooks[P3_HOOKS];
    enum pv2_libcd_plan_status plan_status;
    enum p2_commit_result commit;

    p3_report.magic = P3_REPORT_MAGIC;
    p3_report.version = P3_REPORT_VERSION;
    p3_report.hook_count = P3_HOOKS;
    p3_report.game_base = P3_GAME_BASE;
    p3_report.game_bytes = bytes;
    p3_report.commit_status = 0xffffffffu;

    /* Place the original text where the BIOS loader would. */
    for (i = 0; i < bytes / 4u; ++i) dst[i] = src[i];
    sha_init(&sha);
    sha_update(&sha, (const void *)P3_GAME_BASE, bytes);
    sha_final(&sha, (uint8_t *)p3_report.game_sha256);

    image.bytes = (const uint8_t *)P3_GAME_BASE;
    image.size = bytes;
    image.base = P3_GAME_BASE;
    pv2_libcd_detect(&image, &workspace, &detected);
    p3_report.detect_status = detected.status;
    p3_report.hit_count = detected.hit_count;
    p3_report.accepted_count = detected.accepted_count;
    for (i = 0; i < P3_HOOKS; ++i) {
        uint32_t a = detected.address[core[i]];
        p3_report.hooks[i].name = core[i];
        p3_report.hooks[i].count = detected.count[core[i]];
        p3_report.hooks[i].address = a;
        if (detected.count[core[i]] == 1) {
            p3_report.hooks[i].before0 = *(volatile uint32_t *)a;
            p3_report.hooks[i].before1 = *(volatile uint32_t *)(a + 4u);
        }
        hooks[i].name = core[i];
        hooks[i].target = (uint32_t)(uintptr_t)&p3_stubs[4u * i];
    }

    words.base = P3_GAME_BASE;
    words.word_count = bytes / 4u;
    words.words = (const uint32_t *)P3_GAME_BASE;
    words.generation = 1;
    plan_status = pv2_libcd_make_plan(&image, &words, &detected, hooks, P3_HOOKS,
                                      (uint32_t)(uintptr_t)p3_stubs,
                                      (uint32_t)(p3_stubs_end - p3_stubs), &plan, &detail);
    p3_report.plan_status = plan_status;
    p3_report.plan_detail = detail;
    if (plan_status != PV2_PLAN_OK) { p3_report.done = P3_REPORT_DONE; return; }

    commit = p2_guarded_commit(&words, &plan, &record, &ops);
    p3_report.commit_status = commit;
    if (commit != P2_COMMIT_OK) { p3_report.done = P3_REPORT_DONE; return; }

    for (i = 0; i < P3_HOOKS; ++i) {
        uint32_t a = p3_report.hooks[i].address;
        p3_report.hooks[i].after0 = *(volatile uint32_t *)a;
        p3_report.hooks[i].after1 = *(volatile uint32_t *)(a + 4u);
        p3_report.hooks[i].call_result = ((entry_fn)a)(0, 0, 0, 0);
    }
    p3_report.done = P3_REPORT_DONE;
}
