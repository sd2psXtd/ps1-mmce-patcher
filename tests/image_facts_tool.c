/* Host tool: image_facts.c on PS-X EXEs, as boot EXE and as module.
 *   image_facts_tool FILE...      one line per file: name, statuses, a hash of
 *                                 each result. Equal lines before and after a
 *                                 change of the analysis: equal patches.
 *   image_facts_tool -v FILE      the facts in words
 * Every file is analysed again with its longest run of zeros left out (image.h,
 * as launcher/pack.c does with large programs): "HOLE DIFFERS" and exit
 * status 1 if that changes anything. */
#include "../image_facts.h"
#include "supported_names.h"
#include <stdio.h>
#include <string.h>

static struct pv2_libcd_workspace dws;
static struct pv2_layout_workspace lws;

static uint32_t hash(const void *data, size_t n) {
    const uint8_t *p = data; uint32_t h = 2166136261u;
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}
static void print(const struct pv2_image_facts *f) {
    printf("  status %u layout %d calls %u ranges %u reset_callback %08x\n", f->status, f->layout.status,
           f->layout.call_count, f->layout.range_count, f->reset_callback);
    printf("  removes CD driver %u, kernel cuts %u:", f->removes_cd_driver, f->kernel_cuts);
    for (uint32_t i = 0; i < f->kernel_cuts; ++i) printf(" %08x-%08x%s", f->kernel_cut[i].start, f->kernel_cut[i].end, f->kernel_cut[i].exact ? "" : "*");
    if (f->heap_at) printf(" heap at %08x", f->heap_at);
    if (f->leaves_at) printf(" leaves at %08x", f->leaves_at);
    printf("\n  window %08x-%08x status %u, idle %d at %08x, writes from %08x\n", f->window.start, f->window.end,
           f->window_status, f->idle_found, f->idle.hook, f->writes_from);
    printf("  LoadExec calls %u, _96_init stub %x\n", f->exec_sites, f->cd_init[0]);
    printf("  callbacks own %u, at %08x %08x, ds_reading %08x, temporaries kept %u\n", f->own_callbacks, f->callback_slots, f->ready_slot, f->ds_reading, f->kept_temps);
}
/* The longest run of zero sectors, without one at each end, taken out of p's text. */
static int cut_zeros(struct pv2_program *p, uint8_t *copy) {
    uint32_t best = 0, at = 0, run = 0;
    for (uint32_t s = 0; (s + 1u) * 2048u <= p->size; ++s) {
        int zero = 1;
        for (uint32_t i = 0; i < 2048u && zero; ++i) zero = !p->data[s * 2048u + i];
        run = zero ? run + 1u : 0u;
        if (run > best) { best = run; at = s + 1u - run; }
    }
    if (best < 3u) return 0;
    p->hole_at = (at + 1u) * 2048u; p->hole = (best - 2u) * 2048u;
    memcpy(copy, p->data, p->hole_at);
    memcpy(copy + p->hole_at, p->data + p->hole_at + p->hole, p->size - p->hole_at - p->hole);
    p->data = copy;
    return 1;
}
int main(int argc, char **argv) {
    static _Alignas(16) uint8_t file[4u << 20], copy[4u << 20];
    int differs = 0;
    uint8_t hooked[PV2_LIBCD_NAMES] = {0};
    int verbose = argc > 1 && !strcmp(argv[1], "-v");
    for (size_t i = 0; i < sizeof supported / sizeof supported[0]; ++i) hooked[supported[i]] = 1;
    for (int a = 1 + verbose; a < argc; ++a) {
        FILE *f = fopen(argv[a], "rb");
        if (!f) { perror(argv[a]); return 2; }
        size_t len = fread(file, 1, sizeof file, f); fclose(f);
        const char *leaf = strrchr(argv[a], '/'); leaf = leaf ? leaf + 1 : argv[a];
        uint32_t head[4];
        if (len < 2048 || memcmp(file, "PS-X EXE", 8)) { printf("%s not a PS-X EXE\n", leaf); continue; }
        memcpy(head, file + 0x10, sizeof head);
        struct pv2_program p = {file + 2048, pv2_kuseg_fold(head[2]), head[3], pv2_kuseg_fold(head[0]), 0,
                                head[2] >= 0x00010000u && head[2] < 0x00200000u, 0, 0};
        if (p.size > len - 2048) p.size = (uint32_t)(len - 2048);
        p.size &= ~3u;
        printf("%s", leaf);
        for (p.module = 0; p.module < 2; ++p.module) {
            static struct pv2_image_facts out;
            if (p.base & 3u || p.base < 0x80000000u || p.size < 8u || p.size > 0x80200000u - p.base) { printf(" header"); break; }
            pv2_image_facts(&p, hooked, &dws, &lws, &out);
            if (verbose) { printf("%s\n", p.module ? " as module" : " as boot EXE"); print(&out); }
            else printf(" %u %d %08x %08x", out.status, out.layout.status, hash(&out.detected, sizeof out.detected), hash(&out, sizeof out));
            struct pv2_program less = p;
            static struct pv2_image_facts again;
            if (!cut_zeros(&less, copy)) continue;
            pv2_image_facts(&less, hooked, &dws, &lws, &again);
            if (memcmp(&out, &again, sizeof out)) { printf(" HOLE DIFFERS"); differs = 1; }
        }
        printf("\n");
    }
    return differs;
}
