/* Install every chunk of each payload variant at the scattered layout-B
 * addresses produced by payload/build.py; the result must equal the real
 * scattered link byte for byte. Also exercises needed-set and placement. */
#include "../payload_reloc.h"
#include "../resident_place.h"
#include "../exec_descriptor.h"
#include "../families/libcd_names.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "payload_blob.h"   /* -I<payload build dir> */

static uint8_t memory[0x200000];
static uint8_t *map(void *ctx, uint32_t a) { (void)ctx; assert((a & 0xffe00000u) == 0x80000000u); return memory + (a & 0x1fffffu); }

static void test_exec_descriptor(void) {
    const pv2_exec_descriptor expected = {
        .entry = 0x80020100, .gp = 0x80038000, .text_addr = 0x80020000, .text_size = 0x3000,
        .stack_addr = 0x801f0000
    };
    pv2_exec_descriptor live = expected;
    live.stack_addr = 0x801fff00;
    live.stack_offset = 0x100;
    assert(pv2_exec_match(&live, &expected, 0x80020000, 0x3000));
    assert(!pv2_exec_match(&live, &expected, 0x80020000, 0x2800));
    assert(!pv2_exec_match(&live, &expected, 0x80021000, 0x3000));
    live.gp += 4;
    assert(!pv2_exec_match(&live, &expected, 0x80020000, 0x3000));
    live = expected;
    live.bss_size = 4;
    assert(!pv2_exec_shape(&live));
    live = expected;
    live.entry = live.text_addr + live.text_size;
    assert(!pv2_exec_shape(&live));
    live = expected;
    live.stack_offset = UINT32_MAX;
    assert(!pv2_exec_shape(&live));

    uint8_t text[128] = {0};
    uint32_t original = pv2_exec_fingerprint(text, sizeof text, 2064, 2104);
    text[16] = text[35] = text[56] = text[71] = 0xff;
    assert(pv2_exec_fingerprint(text, sizeof text, 2064, 2104) == original);
    text[36] = 0xff;
    assert(pv2_exec_fingerprint(text, sizeof text, 2064, 2104) != original);
}

static void check_retry(void *ctx, enum pv2_resident_notice notice) {
    static const enum pv2_resident_notice expected[] = {
        PV2_RESIDENT_DROP_UNCALLED, PV2_RESIDENT_DROP_IDLE, PV2_RESIDENT_TRY_WINDOW
    };
    uint32_t *count = ctx;
    assert(*count < sizeof expected / sizeof *expected);
    assert(notice == expected[(*count)++]);
}

static void test_resident_retry(void) {
    const struct pv2_chunk chunks[] = {{0, 16, 4}, {16, 32, 4}, {48, 40, 4}, {88, 24, 4}};
    const struct pv2_payload_hook hooks[] = {{1, {1, 0}}, {2, {2, 0}}};
    const struct pv2_payload payload = {
        .chunks = chunks, .chunk_count = 4, .hooks = hooks, .hook_count = 2,
        .idle_thunk = {3, 0}
    };
    const struct pv2_layout_result layout = {
        .range_count = 1, .ranges = {{0x80040000u, 0x80040020u}}
    };
    const uint16_t names[] = {1, 2};
    const uint32_t entry = 0x80040010u;
    uint32_t notices = 0, addr[PV2_MAX_CHUNKS];
    uint8_t needed[PV2_MAX_CHUNKS];
    struct pv2_resident_result result;
    const struct pv2_resident_request request = {
        .payload = &payload, .layout = &layout, .names = names, .name_count = 2, .called_count = 1,
        .entries = &entry, .entry_count = 1, .window = {0x801f0000u, 0x801f0080u},
        .use_idle = 1, .allow_window = 1, .notify = check_retry, .context = &notices
    };
    assert(pv2_resident_place(&request, needed, addr, &result) == 0);
    assert(notices == 3 && result.use_idle && !result.in_libcd);
    assert(result.need_bytes == 72 && needed[0] && needed[1] && !needed[2] && needed[3]);
    assert(addr[0] == 0x80040000u && addr[1] == 0x801f0000u && addr[3] == 0x801f0020u);
}

struct live_test { uint32_t calls, dropped_load_exec; int block_all; };
static uint32_t reserve_live(void *ctx, struct pv2_range *ranges, uint32_t count, uint32_t cap) {
    struct live_test *test = ctx;
    assert(count <= cap);
    ++test->calls;
    if (test->block_all) return 0;
    for (uint32_t i = 0; i < count; ++i) ranges[i].start += 16;
    return count;
}
static void live_notice(void *ctx, enum pv2_resident_notice notice) {
    struct live_test *test = ctx;
    if (notice == PV2_RESIDENT_DROP_LOAD_EXEC) ++test->dropped_load_exec;
}
static void test_resident_live_ranges(void) {
    const struct pv2_chunk chunks[] = {{0, 16, 4}};
    const struct pv2_payload payload = {.chunks = chunks, .chunk_count = 1};
    const struct pv2_layout_result layout = {
        .range_count = 1, .ranges = {{0x80040000u, 0x80040020u}}
    };
    struct live_test test = {0};
    struct pv2_resident_request request = {
        .payload = &payload, .layout = &layout, .window = {0x801f0000u, 0x801f0040u},
        .load_exec = 1, .allow_window = 1, .scratch_bytes = 16,
        .reserve_live = reserve_live, .notify = live_notice, .context = &test
    };
    uint8_t needed[PV2_MAX_CHUNKS];
    uint32_t addr[PV2_MAX_CHUNKS];
    struct pv2_resident_result result;
    assert(pv2_resident_place(&request, needed, addr, &result) == 0);
    assert(test.calls >= 3 && result.load_exec && !result.in_libcd);
    assert(addr[0] == 0x80040010u && result.scratch == 0x801f0010u);
    test = (struct live_test){.block_all = 1};
    assert(pv2_resident_place(&request, needed, addr, &result) == -2);
    assert(test.dropped_load_exec == 1 && test.calls >= 5);
}

int main(int argc, char **argv) {
    static uint8_t expected[1 << 16];
    static uint32_t addr[PV2_MAX_CHUNKS];
    static uint8_t needed[PV2_MAX_CHUNKS];
    assert(argc == 1 + 2 * PV2_PAYLOAD_VARIANTS);
    for (int v = 0; v < PV2_PAYLOAD_VARIANTS; ++v) {
        const struct pv2_payload *p = &pv2_payloads[v];
        FILE *f = fopen(argv[1 + 2 * v], "r");
        assert(f);
        for (uint32_t i = 0; i < p->chunk_count; ++i) { unsigned long x; assert(fscanf(f, " %*[[,] %lu", &x) == 1); addr[i] = (uint32_t)x; needed[i] = 1; }
        fclose(f);
        f = fopen(argv[2 + 2 * v], "rb");
        size_t n = fread(expected, 1, sizeof expected, f);
        fclose(f);
        memset(memory, 0, sizeof memory);
        assert(pv2_payload_install(p, needed, addr, map, 0, 0, 0) == 0);
        size_t at = 0;
        for (uint32_t i = 0; i < p->chunk_count; ++i) {
            assert(memcmp(map(0, addr[i]), expected + at, p->chunks[i].size) == 0);
            at += p->chunks[i].size;
        }
        assert(at == n);
        /* Needed set for CdRead alone must include CdRead and config only
         * transitively; placement into two ranges must succeed or fail cleanly. */
        uint16_t names[1] = {PV2_LIBCD_CdRead};
        uint32_t total = pv2_payload_needed(p, names, 1, 0, needed);
        assert(total > 0);
        struct pv2_range ranges[2] = {{0x80040000u, 0x80041000u}, {0x80050000u, 0x80060000u}};
        uint32_t extra;
        assert(pv2_payload_place(p, needed, ranges, 2, 2048, addr, &extra) == 0);
        assert(extra >= 0x80040000u && extra + 2048u <= 0x80060000u);
        for (uint32_t k = 0; k < p->hook_count; ++k)
            if (p->hooks[k].name == PV2_LIBCD_CdRead)
                assert(pv2_payload_address(&p->hooks[k].ref, needed, addr) != 0);
        memset(memory, 0, sizeof memory);
        assert(pv2_payload_install(p, needed, addr, map, 0, 0, 0) == 0);
        struct pv2_range tiny[1] = {{0x80040000u, 0x80040100u}};
        assert(pv2_payload_place(p, needed, tiny, 1, 0, addr, &extra) != 0);
    }
    test_resident_retry();
    test_resident_live_ranges();
    test_exec_descriptor();
    puts("payload relocation and resident placement tests passed");
    return 0;
}
