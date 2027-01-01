/* Install every chunk of each payload variant at the scattered layout-B
 * addresses produced by payload/build.py; the result must equal the real
 * scattered link byte for byte. Also exercises needed-set and placement. */
#include "../payload_reloc.h"
#include "../resident_place.h"
#include "../families/libcd_names.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "payload_blob.h"   /* -I<payload build dir> */

static uint8_t memory[0x200000];
static uint8_t *map(void *ctx, uint32_t a) { (void)ctx; assert((a & 0xffe00000u) == 0x80000000u); return memory + (a & 0x1fffffu); }

static void test_resident_retry(void) {
    struct pv2_chunk chunks[] = {{.offset = 0, .size = 16, .align = 4, .data = 0}, {.offset = 16, .size = 32, .align = 4, .data = 0}, {.offset = 48, .size = 40, .align = 4, .data = 0}, {.offset = 88, .size = 24, .align = 4, .data = 0}};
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
    uint32_t addr[PV2_MAX_CHUNKS];
    uint8_t needed[PV2_MAX_CHUNKS];
    struct pv2_resident_result result;
    struct pv2_resident_request request = {
        .payload = &payload, .layout = &layout, .names = names, .name_count = 2, .called_count = 1,
        .entries = &entry, .entry_count = 1, .window = {0x801f0000u, 0x801f0040u},
        .use_idle = 1, .allow_window = 1
    };
    assert(pv2_resident_place(&request, needed, addr, &result) == 0);
    assert(result.lost == (1u << PV2_RESIDENT_DROP_UNCALLED | 1u << PV2_RESIDENT_TRY_WINDOW) && result.use_idle && !result.in_libcd);
    assert(result.need_bytes == 72 && needed[0] && needed[1] && !needed[2] && needed[3]);
    assert(addr[0] == 0x80040000u && addr[1] == 0x801f0000u && addr[3] == 0x801f0020u);
    /* a larger window has room for the uncalled function too: it comes back */
    request.window.end = 0x801f0080u;
    assert(pv2_resident_place(&request, needed, addr, &result) == 0);
    assert(result.lost == 1u << PV2_RESIDENT_TRY_WINDOW && result.use_idle && result.need_bytes == 112 && needed[2] && names[1] == 2);
}

struct live_test { uint32_t calls; int block_all; };
static uint32_t reserve_live(void *ctx, struct pv2_range *ranges, uint32_t count, uint32_t cap) {
    struct live_test *test = ctx;
    assert(count <= cap);
    ++test->calls;
    if (test->block_all) return 0;
    for (uint32_t i = 0; i < count; ++i) ranges[i].start += 16;
    return count;
}
static void test_resident_live_ranges(void) {
    struct pv2_chunk chunks[] = {{.offset = 0, .size = 16, .align = 4, .data = 0}};
    const struct pv2_payload payload = {.chunks = chunks, .chunk_count = 1};
    const struct pv2_layout_result layout = {
        .range_count = 1, .ranges = {{0x80040000u, 0x80040020u}}
    };
    struct live_test test = {0};
    struct pv2_resident_request request = {
        .payload = &payload, .layout = &layout, .window = {0x801f0000u, 0x801f0040u},
        .load_exec = PV2_NEED_LOAD_EXEC, .allow_window = 1, .scratch_bytes = 16,
        .reserve_live = reserve_live, .context = &test
    };
    uint8_t needed[PV2_MAX_CHUNKS];
    uint32_t addr[PV2_MAX_CHUNKS];
    struct pv2_resident_result result;
    assert(pv2_resident_place(&request, needed, addr, &result) == 0);
    assert(test.calls >= 3 && result.load_exec && !result.in_libcd);
    assert(addr[0] == 0x80040010u && result.scratch == 0x801f0010u);
    test = (struct live_test){.block_all = 1};
    assert(pv2_resident_place(&request, needed, addr, &result) == -2);
    assert(!result.load_exec && test.calls >= 5);
}

/* Data goes into the home range first, even if code would fit there better. */
static void test_home(void) {
    struct pv2_chunk chunks[] = {{.offset = 0, .size = 64, .align = 4, .data = 0}, {.offset = 64, .size = 16, .align = 4, .data = 1}};
    const struct pv2_payload payload = {.chunks = chunks, .chunk_count = 2};
    const uint8_t needed[PV2_MAX_CHUNKS] = {1, 1};
    const struct pv2_range home = {0x80040000u, 0x80050000u};
    uint32_t addr[PV2_MAX_CHUNKS], extra;
    struct pv2_range a[2] = {{0x80040000u, 0x80040040u}, {0x80060000u, 0x80060040u}};
    assert(pv2_payload_place(&payload, needed, a, 2, &home, 0, addr, &extra) == 0);
    assert(addr[1] == 0x80040000u && addr[0] == 0x80060000u);
    struct pv2_range b[2] = {{0x8000a000u, 0x8000b000u}, {0x80060000u, 0x80061000u}};
    assert(pv2_payload_place(&payload, needed, b, 2, &home, 0, addr, &extra) != 0);
}

/* A disc with one track needs one entry of the table; the size of a build is that for 99. */
static void test_tracks(void) {
    const struct pv2_payload *p = &pv2_payloads[PV2_PAYLOAD_VARIANTS - 1];
    const struct pv2_chunk *c = &p->chunks[p->disc_config.chunk];
    const uint32_t all = c->size;
    pv2_payload_tracks(p, 1); assert(all - c->size == 4u * 98u);
    pv2_payload_tracks(p, 0); assert(all - c->size == 4u * 98u);
    pv2_payload_tracks(p, 20); assert(all - c->size == 4u * 79u);
    pv2_payload_tracks(p, 99); assert(c->size == all);
}
static void test_fragmented_placement(void) {
    struct pv2_chunk chunks[] = {
        {.size = 28, .align = 4}, {.size = 24, .align = 4}, {.size = 20, .align = 4},
        {.size = 16, .align = 4}, {.size = 16, .align = 4}, {.size = 16, .align = 4},
    };
    const uint8_t dependencies[] = {1, 2, 3, 4, 5};
    for (unsigned i = 1; i < 6; ++i) chunks[i].first_need = sizeof dependencies;
    const struct pv2_payload_hook hook = {1, {0, 0}};
    const struct pv2_payload payload = {.chunks = chunks, .chunk_count = 6, .hooks = &hook, .hook_count = 1,
                                        .needs = dependencies, .need_count = sizeof dependencies};
    const struct pv2_layout_result layout = {.range_count = 2,
        .ranges = {{0x80040000u, 0x8004003cu}, {0x80040100u, 0x8004013cu}}};
    const uint16_t name = 1;
    const struct pv2_resident_request request = {.payload = &payload, .layout = &layout, .names = &name,
                                                .name_count = 1, .called_count = 1};
    uint8_t needed[PV2_MAX_CHUNKS] = {1, 1, 1, 1, 1, 1};
    uint32_t addr[PV2_MAX_CHUNKS], scratch;
    struct pv2_range ranges[] = {{0x80040000u, 0x8004003cu}, {0x80040100u, 0x8004013cu}};
    struct pv2_resident_result result;
    assert(pv2_payload_place(&payload, needed, ranges, 2, NULL, 0, addr, &scratch) == -2);
    assert(pv2_resident_place(&request, needed, addr, &result) == 0);
    assert(result.in_libcd && !result.lost && result.need_bytes == 120);
    for (unsigned i = 0; i < 6; ++i) assert(needed[i] && addr[i]);
}

static uint8_t payload_file[PV2_PAYLOAD_FILE_SIZE];
static uint32_t fetched;
static int fetch(void *ctx, uint32_t offset, uint8_t *to, uint32_t n) {
    assert(ctx == &fetched && offset <= sizeof payload_file && n <= sizeof payload_file - offset);
    memcpy(to, payload_file + offset, n);
    ++fetched;
    return 0;
}

int main(int argc, char **argv) {
    static uint8_t expected[1 << 16];
    static uint32_t addr[PV2_MAX_CHUNKS];
    static uint8_t needed[PV2_MAX_CHUNKS];
    assert(argc == 2 + 2 * PV2_PAYLOAD_VARIANTS);
    {
        FILE *f = fopen(argv[1], "rb");
        assert(f && fread(payload_file, 1, sizeof payload_file, f) == sizeof payload_file);
        fclose(f);
    }
    test_tracks();
    test_fragmented_placement();
    for (int v = 0; v < PV2_PAYLOAD_VARIANTS; ++v) {
        const struct pv2_payload *p = &pv2_payloads[v];
        FILE *f = fopen(argv[2 + 2 * v], "r");
        assert(f);
        for (uint32_t i = 0; i < p->chunk_count; ++i) { unsigned long x; assert(fscanf(f, " %*[[,] %lu", &x) == 1); addr[i] = (uint32_t)x; needed[i] = 1; }
        fclose(f);
        f = fopen(argv[3 + 2 * v], "rb");
        size_t n = fread(expected, 1, sizeof expected, f);
        fclose(f);
        for (int from_file = 0; from_file < 2; ++from_file) {   /* as the launcher: bytes and relocations from PV2PAYLD.BIN */
            struct pv2_payload other = *p;
            if (from_file) other.bytes = 0, other.relocs = 0;
            memset(memory, 0, sizeof memory);
            assert(pv2_payload_install(&other, needed, addr, map, 0, from_file ? fetch : 0, &fetched) == 0);
            size_t at = 0;
            for (uint32_t i = 0; i < p->chunk_count; ++i) {
                assert(memcmp(map(0, addr[i]), expected + at, p->chunks[i].size) == 0);
                at += p->chunks[i].size;
            }
            assert(at == n);
        }
        /* Needed set for CdRead alone must include CdRead and config only
         * transitively; placement into two ranges must succeed or fail cleanly. */
        uint16_t names[1] = {PV2_LIBCD_CdRead};
        uint32_t total = pv2_payload_needed(p, names, 1, 0, needed);
        assert(total > 0);
        struct pv2_range ranges[2] = {{0x80040000u, 0x80041000u}, {0x80050000u, 0x80060000u}};
        uint32_t extra;
        assert(pv2_payload_place(p, needed, ranges, 2, 0, 2048, addr, &extra) == 0);
        assert(extra >= 0x80040000u && extra + 2048u <= 0x80060000u);
        for (uint32_t k = 0; k < p->hook_count; ++k)
            if (p->hooks[k].name == PV2_LIBCD_CdRead)
                assert(pv2_payload_address(&p->hooks[k].ref, needed, addr) != 0);
        memset(memory, 0, sizeof memory);
        assert(pv2_payload_install(p, needed, addr, map, 0, 0, 0) == 0);
        {   /* some of the chunks: the same from the file */
            static uint8_t was[sizeof memory];
            struct pv2_payload other = *p;
            other.bytes = 0; other.relocs = 0;
            memcpy(was, memory, sizeof memory);
            memset(memory, 0, sizeof memory);
            fetched = 0;
            assert(pv2_payload_install(&other, needed, addr, map, 0, fetch, &fetched) == 0 && !memcmp(was, memory, sizeof memory));
            printf("%s: %u reads for CdRead\n", p->name, (unsigned)fetched);
        }
        struct pv2_range tiny[1] = {{0x80040000u, 0x80040100u}};
        assert(pv2_payload_place(p, needed, tiny, 1, 0, 0, addr, &extra) != 0);
    }
    test_resident_retry();
    test_resident_live_ranges();
    test_home();
    puts("payload relocation and resident placement tests passed");
    return 0;
}
