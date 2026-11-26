/* Host tool: the launcher's variant choice, needed set and placement for one
 * PS-X EXE, printed as JSON (mode 1 = libcd area, 2 = high RAM, 0 = none). */
#include "../libcd_layout.h"
#include "../payload_reloc.h"
#include <stdio.h>
#include <string.h>
#include "payload_blob.h"
static struct pv2_libcd_workspace dws;
static struct pv2_layout_workspace lws;
static struct pv2_layout_result lay;
int main(int argc, char **argv) {
    static uint8_t file[4u << 20];
    static uint8_t needed[PV2_MAX_CHUNKS];
    static uint32_t addr[PV2_MAX_CHUNKS];
    static uint16_t names[PV2_LAYOUT_MAX_CALLS];
    uint8_t hooked[PV2_LIBCD_NAMES] = {0};
    FILE *f; size_t len; uint32_t base, size, i, n = 0, scratch = 0, extra = 0;
    if (argc != 2 || !(f = fopen(argv[1], "rb"))) return 2;
    len = fread(file, 1, sizeof file, f); fclose(f);
    memcpy(&base, file + 0x18, 4); memcpy(&size, file + 0x1c, 4);
    if (size > len - 2048) size = (uint32_t)(len - 2048);
    uint32_t bss, bss_size;
    memcpy(&bss, file + 0x28, 4); memcpy(&bss_size, file + 0x2c, 4);
    /* Same layout limits as crash2-mmce/launcher/core.c exe_header_parse. */
    if (base < 0x80010000u || base >= 0x801c0000u || size > 0x801c0000u - base ||
        (bss_size && (bss < 0x80010000u || bss >= 0x801c0000u || bss_size > 0x801c0000u - bss))) {
        printf("{\"mode\":-1}\n"); return 0;
    }
    pv2_image im = {file + 2048, size & ~3u, base};
    struct pv2_libcd_result det;
    const struct pv2_payload *full = &pv2_payloads[PV2_PAYLOAD_VARIANTS - 1], *p = 0;
    for (i = 0; i < full->hook_count; ++i) hooked[full->hooks[i].name] = 1;
    pv2_libcd_detect(&im, &dws, &det);
    pv2_libcd_layout(&im, &dws, &det, hooked, &lws, &lay);
    if (lay.status || !lay.call_count) { printf("{\"mode\":0}\n"); return 0; }
    for (i = 0; i < lay.call_count; ++i) {
        uint32_t k;
        for (k = 0; k < n && names[k] != lay.calls[i].name; ++k) { }
        if (k == n) names[n++] = lay.calls[i].name;
        if (lay.calls[i].name == PV2_LIBCD_CdSearchFile) extra = 2048;
    }
    for (int v = 0; v < PV2_PAYLOAD_VARIANTS && !p; ++v)
        if (pv2_payload_needed(&pv2_payloads[v], names, n, 0, needed)) p = &pv2_payloads[v];
    uint32_t bytes = pv2_payload_needed(p, names, n, 0, needed);
    struct pv2_range r[PV2_LAYOUT_MAX_RANGES];
    for (i = 0; i < lay.range_count; ++i) { r[i].start = lay.ranges[i].start; r[i].end = lay.ranges[i].end; }
    int mode = 1;
    if (pv2_payload_place(p, needed, r, lay.range_count, extra, addr, &scratch)) {
        struct pv2_range high = {0x801f0000u, 0x801f8000u};
        mode = pv2_payload_place(p, needed, &high, 1, extra, addr, &scratch) ? 0 : 2;
    }
    printf("{\"mode\":%d,\"variant\":\"%s\",\"bytes\":%u,\"scratch\":%u,\"addr\":{", mode, p->name, bytes, scratch);
    int first = 1;
    for (i = 0; i < p->chunk_count; ++i) if (needed[i]) { printf("%s\"%u\":%u", first ? "" : ",", i, addr[i]); first = 0; }
    printf("}}\n");
    return 0;
}
