/* Host tool: detect libcd + hook-set/region layout for one PS-X EXE.
 * Prints one JSON object. Same C as the guest. */
#include "../libcd_layout.h"
#ifdef PV2_LAYOUT_HIGH_WINDOW
#include "../crt0.h"
#endif
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef PV2_LIBCD_BODY_KEYS

static char body_keys[PV2_LIBCD_MAX_HITS][128];
static int compare_keys(const void *a, const void *b) { return strcmp(a, b); }
#endif

static const uint16_t supported[] = {   /* = 'stream' payload variant (superset) */
    PV2_LIBCD_CdInit, PV2_LIBCD_CdSetDebug, PV2_LIBCD_CdControl, PV2_LIBCD_CdControlF,
    PV2_LIBCD_CdControlB, PV2_LIBCD_CdSync, PV2_LIBCD_CdDataSync, PV2_LIBCD_CdIntToPos,
    PV2_LIBCD_CdPosToInt, PV2_LIBCD_CdRead, PV2_LIBCD_CdReadSync, PV2_LIBCD_CdStatus,
    PV2_LIBCD_CdSearchFile, PV2_LIBCD_CdGetToc, PV2_LIBCD_CdDiskReady, PV2_LIBCD_CdMix,
    PV2_LIBCD_CdMode, PV2_LIBCD_CdLastCom, PV2_LIBCD_CdLastPos, PV2_LIBCD_CdFlush, PV2_LIBCD_CdReset,
    PV2_LIBCD_CdSyncCallback, PV2_LIBCD_CdReadyCallback, PV2_LIBCD_CdDataCallback, PV2_LIBCD_CdComstr, PV2_LIBCD_CdIntstr,
    PV2_LIBCD_CdReady, PV2_LIBCD_CdGetSector, PV2_LIBCD_CdGetSector2, PV2_LIBCD_CdReadCallback,
    PV2_LIBCD_dma_execute, PV2_LIBCD_CdReadFile, PV2_LIBCD_CdGetDiskType, PV2_LIBCD_CdPlay, PV2_LIBCD_CdRead2_95
};
static struct pv2_libcd_workspace dws;
static struct pv2_layout_workspace lws;
static struct pv2_layout_result lay;

int main(int argc, char **argv) {
    static uint8_t file[4u << 20];
    uint8_t hooked[PV2_LIBCD_NAMES] = {0};
    FILE *f; size_t len; uint32_t base, size, i;
    pv2_image image; struct pv2_libcd_result det;
#ifdef PV2_LAYOUT_HIGH_WINDOW
    uint32_t entry;
    struct pv2_stack_window window = {0};
    enum pv2_stack_window_status window_status;
#endif
    if (argc != 2 || !(f = fopen(argv[1], "rb"))) return 2;
    len = fread(file, 1, sizeof(file), f); fclose(f);
    if (len < 2048 || memcmp(file, "PS-X EXE", 8)) return 2;
    memcpy(&base, file + 0x18, 4); memcpy(&size, file + 0x1c, 4);
    if (size > len - 2048) size = (uint32_t)(len - 2048);
    size &= ~3u;
    /* KUSEG-linked: analysed at its KSEG0 alias, like the launcher */
    if (base >= 0x00010000u && base < 0x00200000u) { base |= 0x80000000u; pv2_libcd_layout_kuseg(1); }
    image.bytes = file + 2048; image.size = size; image.base = base;
#ifdef PV2_LAYOUT_HIGH_WINDOW
    memcpy(&entry, file + 0x10, 4);
    if (entry < 0x00200000u && base >= 0x80000000u) entry |= 0x80000000u;   /* KUSEG image */
    window_status = pv2_stack_window(image.bytes, base, size, entry, 0, &window);
#endif
    for (i = 0; i < sizeof supported / sizeof supported[0]; ++i) hooked[supported[i]] = 1;
    pv2_libcd_detect(&image, &dws, &det);
    pv2_libcd_layout(&image, &dws, &det, hooked, &lws, &lay);
    printf("{\"status\":%d,\"detail\":\"%s\",\"detail_pc\":\"%08x\",\"funcs\":%u,\"refs\":%u,"
           "\"live\":%u,\"tables\":%u,\"dead\":[\"%08x\",\"%08x\"],\"dead_total\":%u,\"dead_ranges\":%u,\"calls\":[",
           lay.status, lay.status && lay.detail_name < PV2_LIBCD_NAMES ? pv2_libcd_name_text[lay.detail_name] : "",
           lay.detail_pc, lay.func_count, lay.ref_count, lay.live_count, lay.ignored_tables,
           lay.dead_start, lay.dead_end, lay.dead_total, lay.dead_ranges);
    for (i = 0; i < lay.call_count; ++i)
        printf("%s[\"%08x\",\"%s\"]", i ? "," : "", lay.calls[i].pc, pv2_libcd_name_text[lay.calls[i].name]);
    printf("],\"ranges\":[");
    for (i = 0; i < lay.range_count; ++i)
        printf("%s[\"%08x\",\"%08x\"]", i ? "," : "", lay.ranges[i].start, lay.ranges[i].end);
    printf("]");
#ifdef PV2_LAYOUT_HIGH_WINDOW
    printf(",\"stack_window\":{\"status\":%d,\"start\":%u,\"end\":%u,\"reference\":%u}",
           window_status, window.start, window.end, window.reference);
#endif
#ifdef PV2_LIBCD_BODY_KEYS
    {
        uint32_t count = 0, h1, h2;
        uint16_t name, words;
        for (i = 0; i < det.hit_count; ++i)
            if (pv2_libcd_body_key(&dws, &det, i, &name, &h1, &h2, &words)) {
                snprintf(body_keys[count], sizeof body_keys[count], "%s:%08x:%08x:%u",
                         pv2_libcd_name_text[name], h1, h2, (unsigned)words);
                ++count;
            }
        qsort(body_keys, count, sizeof body_keys[0], compare_keys);
        printf(",\"body_keys\":[");
        for (i = 0; i < count; ++i) {
            if (i && !strcmp(body_keys[i], body_keys[i - 1])) continue;
            printf("%s\"%s\"", i ? "," : "", body_keys[i]);
        }
        printf("]");
    }
#endif
    printf("}\n");
    /* PV2_DETECT_DUMP=1: accepted (name, address) pairs, on stderr */
    if (getenv("PV2_DETECT_DUMP"))
        for (i = 0; i < det.accepted_count; ++i)
            fprintf(stderr, "accepted %s %08x\n", pv2_libcd_name_text[dws.accepted[i].name], dws.accepted[i].address);
    /* PV2_LAYOUT_REFS=1: references to the refused function, on stderr */
    if (getenv("PV2_LAYOUT_REFS") && lay.status)
        for (i = 0; i < lay.ref_count; ++i) {
            const struct pv2_layout_ref *r = &lws.refs[i];
            const struct pv2_layout_func *d = &lws.funcs[r->dst];
            if (d->name != lay.detail_name && !(getenv("PV2_LAYOUT_ROOTS") && r->src < 0 && !r->deferred && d->live))
                continue;
            fprintf(stderr, "ref %08x -> %08x (%s+%x) kind %u deferred %u src %s%s\n", r->pc, r->to,
                    pv2_libcd_name_text[d->name], r->to - d->start, r->kind, r->deferred,
                    r->src >= 0 ? pv2_libcd_name_text[lws.funcs[r->src].name] : "-",
                    r->src >= 0 && lws.funcs[r->src].live ? " (live)" : "");
        }
    return lay.status == PV2_LAYOUT_OK ? 0 : 1;
}
