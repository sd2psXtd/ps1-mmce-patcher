/* Install every chunk of each payload variant at the scattered layout-B
 * addresses produced by payload/build.py; the result must equal the real
 * scattered link byte for byte. Also exercises needed-set and placement. */
#include "../payload_reloc.h"
#include "../families/libcd_names.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "payload_blob.h"   /* -I<payload build dir> */

static uint8_t memory[0x200000];
static uint8_t *map(void *ctx, uint32_t a) { (void)ctx; assert((a & 0xffe00000u) == 0x80000000u); return memory + (a & 0x1fffffu); }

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
    puts("payload relocation tests passed");
    return 0;
}
