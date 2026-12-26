/* st_dma_match.h: made-up functions; or, as a tool, a RAM dump (argv[1], 2 MiB from 0x80000000) and the address of a
 * ready callback in it (argv[2]). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static _Alignas(4) uint8_t ram[0x200000];
static const uint32_t *code(uint32_t address) {
    assert(address >= 0x80000000u && address < 0x80200000u && !(address & 3u));
    return (const uint32_t *)(const void *)(ram + (address & 0x1fffffu));
}
#define PV2_ST_DMA_CODE(address) code(address)
#include "../payload/st_dma_match.h"
enum { CALLBACK = 0x100000, ONLY_CALLS = 0x108000, OTHER = 0x103000, DMA = 0x104000 };
static uint32_t find(uint32_t at) { return pv2_st_dma_of(at); }
static void put(uint32_t at, uint32_t w) { memcpy(ram + at, &w, 4); }
static uint32_t jal(uint32_t to) { return 0x0c000000u | to >> 2; }

int main(int argc, char **argv) {
    if (argc == 3) {
        FILE *f = fopen(argv[1], "rb");
        if (!f || fread(ram, 1, sizeof ram, f) != sizeof ram) return 2;
        fclose(f);
        printf("dma_execute %08x\n", find((uint32_t)strtoul(argv[2], 0, 16) & 0x1fffffu));
        return 0;
    }
    /* A DMA start for any channel; one more function that only has the constant. */
    put(DMA + 0x20, 0x00101100u); put(DMA + 0x40, 0x34a51080u); put(DMA + 0x180, 0x03e00008u);
    put(OTHER + 0x40, 0x34a51080u); put(OTHER + 0x80, 0x03e00008u);
    assert(!find(CALLBACK));
    put(CALLBACK + 0x100, 0x24040003u); put(CALLBACK + 0x11c, jal(OTHER));
    assert(!find(CALLBACK));
    put(CALLBACK + 0x200, 0x24040000u); put(CALLBACK + 0x210, jal(DMA));    /* channel 0: the MDEC */
    assert(!find(CALLBACK));
    put(CALLBACK + 0x300, 0x24040003u); put(CALLBACK + 0x320, jal(DMA));    /* too far from it */
    assert(!find(CALLBACK));
    put(CALLBACK + 0x400, 0x24040003u); put(CALLBACK + 0x41c, jal(DMA));
    assert(find(CALLBACK) == 0x80000000u + DMA && find(CALLBACK + 0x300) == 0x80000000u + DMA && !find(CALLBACK + 0x420));
    put(ONLY_CALLS + 0x2c, jal(CALLBACK));                                  /* a callback that only calls the library's */
    assert(find(ONLY_CALLS) == 0x80000000u + DMA);
    put(ONLY_CALLS + 0x30, jal(CALLBACK)); put(ONLY_CALLS + 0x2c, 0);
    assert(!find(ONLY_CALLS));
    put(DMA + 0x180, 0); put(DMA + 0x1e0, 0x03e00008u);                     /* too long */
    assert(!find(CALLBACK));
    put(DMA + 0x1dc, 0x03e00008u);
    assert(find(CALLBACK) == 0x80000000u + DMA);
    put(DMA + 0x30, 0x03e00008u);                                           /* the constant behind the end of the function */
    assert(!find(CALLBACK));
    puts("dma_execute tests passed");
    return 0;
}
