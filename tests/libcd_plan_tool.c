/* Host tool: detect libcd in a PS-X EXE and build the core entry-veneer plan
 * with a dummy stub range. Prints one JSON line. Same C as the guest. */
#include "../libcd_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint16_t core[] = {
    PV2_LIBCD_CdInit, PV2_LIBCD_CdControl, PV2_LIBCD_CdControlF, PV2_LIBCD_CdSync,
    PV2_LIBCD_CdDataSync, PV2_LIBCD_CdIntToPos, PV2_LIBCD_CdRead, PV2_LIBCD_CdReadSync
};
static struct pv2_libcd_workspace ws;

int main(int argc, char **argv) {
    static uint8_t file[4u << 20];
    FILE *f;
    size_t len;
    uint32_t base, size, i, detail = 0;
    pv2_image image = {0};
    patch_image words;
    struct pv2_libcd_result result;
    struct pv2_hook hooks[8];
    patch_plan plan;
    enum pv2_libcd_plan_status st;
    if (argc != 2 || !(f = fopen(argv[1], "rb"))) return 2;
    len = fread(file, 1, sizeof(file), f);
    fclose(f);
    if (len < 2048 || memcmp(file, "PS-X EXE", 8)) return 2;
    memcpy(&base, file + 0x18, 4);
    memcpy(&size, file + 0x1c, 4);
    if (size > len - 2048) size = (uint32_t)(len - 2048);
    size &= ~3u;
    image.bytes = file + 2048; image.size = size; image.base = base;
    words.base = base; words.word_count = size / 4u; words.generation = 1;
    words.words = (const uint32_t *)(file + 2048);
    pv2_libcd_detect(&image, &ws, &result);
    for (i = 0; i < 8; ++i) { hooks[i].name = core[i]; hooks[i].target = 0x801f0000u + 16u * i; }
    st = pv2_libcd_make_plan(&image, &words, &result, hooks, 8, 0x801f0000u, 64, &plan, &detail);
    printf("{\"detect\":%d,\"plan\":%d,\"detail\":%u,\"detail_name\":\"%s\",\"entries\":%u}\n",
           result.status, st, detail,
           (st == PV2_PLAN_UNRESOLVED || st == PV2_PLAN_INTERIOR_REFERENCE || st == PV2_PLAN_OUTSIDE_IMAGE)
               ? pv2_libcd_name_text[detail] : "", plan.count);
    return st == PV2_PLAN_OK ? 0 : 1;
}
