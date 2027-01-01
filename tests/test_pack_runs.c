#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RUNS 254u
#define MODULE_RUNS 24u
#define PV2_CHANGED 32u
#define PV2_SEGMENTS 8u
#define PV2_PACK_MODULES 12288u
#define PV2_PACK_WINDOW 4096u
#define HEAD_GROUP 31u
#define NO_DATA 0xffffu
#define MODULE_SEGMENTS 1u
#define MODULE_GROUP(flags) ((flags) >> 24)
#define HANDED(lba) ((lba) >= 0xf00000u)

struct pack_run { uint32_t first; uint16_t count, data; };
struct pv2_redirect_entry { uint32_t lba, count, flags; };
struct raw_program { int dummy; };
static struct { struct pack_run run[RUNS]; } head_buffer;
static struct { struct pv2_redirect_entry e[1]; } redirect;
static struct { uint32_t leadout; } about = {10000};
static struct { int overlay; } g = {1};
static uint32_t module_count, run_count, entry_module[1], sector_sum[16][2];
static int find_raw(uint32_t lba, struct raw_program *raw) { (void)lba; (void)raw; return 0; }
static void die(const char *why) { puts(why); abort(); }
#include "pack_runs.inc"

static void setup(uint32_t used, uint32_t remaining, uint32_t flags) {
    memset(&head_buffer, 0, sizeof head_buffer);
    for (uint32_t i = 0; i < used; ++i) head_buffer.run[i] = (struct pack_run){1000u + i, 1, (uint16_t)i};
    memset(sector_sum, 0, sizeof sector_sum);
    sector_sum[1][0] = 1;
    redirect.e[0] = (struct pv2_redirect_entry){20, 3, flags};
    run_count = used;
    module_count = remaining;
}

int main(void) {
    setup(252, 1, 0);
    assert(!make_runs(0, 3, 2048, 0));
    assert(run_count == 253 && head_buffer.run[252].first == 21 && head_buffer.run[252].data == 1);
    setup(253, 1, 0);
    assert(make_runs(0, 3, 2048, 0));
    setup(251, 2, MODULE_SEGMENTS);
    assert(make_runs(0, 3, 2048, 0));
    setup(245, 4, MODULE_SEGMENTS);
    assert(!make_runs(0, 3, 2048, 0));  /* borrow one slot to preserve the guard-only runs */
    assert(run_count == 248);
    setup(252, 1, 0);
    assert(make_runs(0, 3, 2048, 1));   /* reserve the checksum sector */
    setup(1, 1, 0);
    head_buffer.run[0] = (struct pack_run){20, 3, 5};
    assert(make_runs(0, 3, 2048, 0));   /* different backing sector */
    setup(1, 1, 0);
    head_buffer.run[0] = (struct pack_run){20, 3, 5};
    assert(!make_runs(0, 3, 6u * 2048u, 0));   /* exactly the same backing sector */
    setup(1, 1, 0);
    head_buffer.run[0] = (struct pack_run){(1u << 24) | 20, 3, 5};
    assert(make_runs(0, 3, 6u * 2048u, 0));    /* different guard */
    setup(1, 1, 0);
    sector_sum[0][0] = sector_sum[2][0] = 1; sector_sum[1][0] = 0;
    head_buffer.run[0] = (struct pack_run){21, 1, 5};
    assert(!make_runs(0, 3, 6u * 2048u, 0));   /* an already claimed sector prevents padding the gap */
    assert(run_count == 3 && head_buffer.run[1].first == 20 && head_buffer.run[2].first == 22);
    puts("overlay run planning and conflicts passed");
    return 0;
}
