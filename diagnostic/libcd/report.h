#ifndef MMCE_GAME_PATCHER_LIBCD_REPORT_H
#define MMCE_GAME_PATCHER_LIBCD_REPORT_H
#include <stdint.h>
/* Fixed-layout numeric report, extracted from guest RAM by the harness. */
#define P3_REPORT_MAGIC 0x434c3350u   /* "P3LC" */
#define P3_REPORT_VERSION 1u
#define P3_REPORT_DONE 0x454e4f44u    /* "DONE" */
#define P3_HOOKS 8u
#define P3_CALL_MARKER 0xc0de0000u
struct p3_hook_report {
    uint32_t name, count, address, before0, before1, after0, after1, call_result;
};
struct p3_report {
    uint32_t magic, version, done;
    uint32_t detect_status, hit_count, accepted_count;
    uint32_t game_base, game_bytes;
    uint32_t plan_status, plan_detail, commit_status;
    uint32_t cache_flush_count, irq_restore_count, hook_count;
    struct p3_hook_report hooks[P3_HOOKS];
    uint8_t game_sha256[32];
};
#endif
