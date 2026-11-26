/* pv2_st_dma_find on a RAM dump (argv[1], 2 MiB from 0x80000000) at a code
 * address (argv[2]); prints the dma_execute it calls. Investigation tool. */
#include <stdio.h>
#include <stdlib.h>
#include "../payload/st_dma_match.h"
int main(int argc, char **argv) {
    static uint8_t ram[0x200000];
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb"); if (!f || fread(ram, 1, sizeof ram, f) != sizeof ram) return 2; fclose(f);
    uint32_t at = (uint32_t)strtoul(argv[2], 0, 16);
    uint32_t t = pv2_st_dma_find(ram, 0x80000000u, at, 1024, 0x80010000u, 0x80200000u);
    printf("dma_execute %08x\n", t);
    return 0;
}
