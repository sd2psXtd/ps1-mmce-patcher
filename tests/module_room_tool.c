/* Host tool: does the resident of a module fit, and where?
 *   module_room_tool TCB EVENT FILE...   (numbers in hex)
 * One line per PS-X EXE, with the launcher's own analysis and allocator and the
 * kernel RAM of a surveyed BIOS: name, status, then a word for each question:
 *   inside     all of it in the module's own dead libcd code (-noidle: without
 *              the VSync idle poll it has; insideburst: with the burst path)
 *   entry      with the module starter in its text (a CdRead can load it)
 *   burst      the same with the burst path
 *   any        at all (without the starter: only by LoadExec)
 * then bytes needed (+ sector buffer and VBlank stack), dead libcd, kernel RAM.
 * Not modelled: the other programs of the disc, contents of kernel RAM. */
#include "../image_facts.h"
#include "../resident_place.h"
#include "supported_names.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "payload_blob.h"

static struct pv2_libcd_workspace dws;
static struct pv2_layout_workspace lws;
static struct pv2_range text, reserved;   /* the program; room of its own for the starter */

static uint32_t cut(struct pv2_range *r, uint32_t n, uint32_t cap, uint32_t lo, uint32_t hi) {
    for (uint32_t i = 0, m = n; i < m; ++i) {
        if (hi <= r[i].start || lo >= r[i].end) continue;
        if (lo > r[i].start && hi < r[i].end && n < cap) { r[n].start = hi; r[n].end = r[i].end; ++n; r[i].end = lo; }
        else if (lo > r[i].start) r[i].end = lo;
        else r[i].start = hi < r[i].end ? hi : r[i].end;
    }
    return n;
}
static uint32_t keep_reserved(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    (void)ctx; return cut(r, n, cap, reserved.start, reserved.end);
}
static uint32_t inside_only(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    (void)ctx; return cut(r, n, cap, 0x80000000u, 0x80010000u);
}
static uint32_t room(const struct pv2_range *r, uint32_t n) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < n; ++i) if (r[i].end > r[i].start) sum += r[i].end - r[i].start;
    return sum;
}

int main(int argc, char **argv) {
    static _Alignas(16) uint8_t file[4u << 20];
    uint8_t hooked[PV2_LIBCD_NAMES] = {0};
    if (argc < 4) return 2;
    const uint32_t tcb = (uint32_t)strtoul(argv[1], 0, 16), event = (uint32_t)strtoul(argv[2], 0, 16);
    for (size_t i = 0; i < sizeof supported / sizeof supported[0]; ++i) hooked[supported[i]] = 1;
    for (int a = 3; a < argc; ++a) {
        FILE *f = fopen(argv[a], "rb");
        if (!f) { perror(argv[a]); return 2; }
        size_t len = fread(file, 1, sizeof file, f); fclose(f);
        const char *leaf = strrchr(argv[a], '/'); leaf = leaf ? leaf + 1 : argv[a];
        uint32_t head[4];
        if (len < 2048 || memcmp(file, "PS-X EXE", 8)) { printf("%s header\n", leaf); continue; }
        memcpy(head, file + 0x10, sizeof head);
        struct pv2_program p = {file + 2048, pv2_kuseg_fold(head[2]), head[3], pv2_kuseg_fold(head[0]), 1,
                                head[2] >= 0x00010000u && head[2] < 0x00200000u, 0, 0};
        if (p.size > len - 2048) p.size = (uint32_t)(len - 2048);
        p.size &= ~3u;
        if (p.base & 3u || p.base < 0x80000000u || p.size < 8u || p.size > 0x80200000u - p.base) { printf("%s header\n", leaf); continue; }
        static struct pv2_image_facts facts;
        pv2_image_facts(&p, hooked, &dws, &lws, &facts);
        if (facts.status) { printf("%s %s\n", leaf, facts.status == PV2_FACTS_NO_CALLS ? "nocalls" : "refused"); continue; }
        for (uint32_t i = 0; i < facts.layout.range_count; ++i)   /* the resident writes them */
            if ((facts.callback_slots - facts.layout.ranges[i].start < facts.layout.ranges[i].end - facts.layout.ranges[i].start) ||
                (facts.ready_slot - facts.layout.ranges[i].start < facts.layout.ranges[i].end - facts.layout.ranges[i].start) ||
                (facts.ds_reading - facts.layout.ranges[i].start < facts.layout.ranges[i].end - facts.layout.ranges[i].start)) printf("%s SLOT IN DEAD RANGE %08x\n", leaf, facts.layout.ranges[i].start);
        static struct pv2_resident_hooks hooks;
        const struct pv2_payload *payload = pv2_resident_hooks(pv2_payloads, PV2_PAYLOAD_VARIANTS, &facts.layout, &hooks);
        if (!payload) { printf("%s hooks\n", leaf); continue; }
        pv2_payload_tracks(payload, 1);   /* most discs */
        /* kernel_ram.c kernel_ranges */
        struct pv2_range kernel[32] = {{0x80009980u, 0x80009d00u}, {0x8000a000u, 0x8000b000u}, {0x8000bfc0u, 0x8000df80u}};
        uint32_t lo = ((0x8000e000u + tcb * 0xc0u + event * 0x1cu + 63u) & ~63u) + (facts.thread_table ? 0x100u : 0x80u), n = 3;
        if (lo + 256u <= 0x80010000u) kernel[n++] = (struct pv2_range){lo, 0x80010000u};
        if (!facts.removes_cd_driver) n = 0;
        for (uint32_t c = 0; c < facts.kernel_cuts; ++c) {
            if (facts.kernel_cut[c].exact) { n = cut(kernel, n, 32, facts.kernel_cut[c].start, facts.kernel_cut[c].end); continue; }
            for (uint32_t i = 0; i < n; ++i)
                if (facts.kernel_cut[c].start < kernel[i].end && facts.kernel_cut[c].end > kernel[i].start) kernel[i].start = kernel[i].end;
        }
        const int stream = payload->stream_config.chunk != 0xffffu, tracks = stream && getenv("AUDIO_TRACKS");   /* as if of a disc with some */
        struct pv2_resident_request r = {
            .payload = payload, .layout = &facts.layout, .names = hooks.names, .name_count = hooks.name_count,
            .called_count = hooks.called_count, .sure_count = hooks.sure_count, .entries = hooks.entries, .entry_count = hooks.entry_count,
            .kernel = kernel, .kernel_count = n, .window = {facts.window.start, facts.window.end},
            .mode = stream ? PV2_NEED_STREAM | PV2_NEED_SCAN | PV2_NEED_MDEC | PV2_NEED_SOUND | PV2_NEED_SKIP | (facts.detected.count[PV2_LIBCD_StCdInterrupt] ? 0 : PV2_NEED_PACE) | (tracks ? PV2_NEED_MUSIC : 0) : 0, .load_exec = tracks ? PV2_NEED_AUDIO : 0, .may_drop_scan = facts.detected.count[PV2_LIBCD_StCdInterrupt] ? 1 : facts.decodes ? 2 : 0, .use_idle = facts.idle_found == 1, .allow_window = 1,
            .scratch_bytes = stream ? 2352u + 1280u : 0};
        static uint8_t needed[PV2_MAX_CHUNKS];
        static uint32_t at[PV2_MAX_CHUNKS];
        struct pv2_resident_result out;
        struct pv2_resident_request q = r;
        q.reserve_live = inside_only; q.allow_window = 0;
        const int inside = !pv2_resident_place(&q, needed, at, &out);
        const unsigned lost = out.lost;
        q.mode |= PV2_NEED_BURST | PV2_NEED_BASE;
        const int inside_burst = !pv2_resident_place(&q, needed, at, &out);
        /* patch.c plan_resident: in the sector buffer if that is in the text, else reserved */
        text = (struct pv2_range){p.base, p.base + p.size};
        int entry = 0, burst = 0;
        uint32_t need = 0;
        for (int with_burst = 0; with_burst < 2; ++with_burst) {
            q = r; q.mode |= with_burst ? PV2_NEED_BURST | PV2_NEED_BASE : 0;
            int ok = !pv2_resident_place(&q, needed, at, &out);
            if (!with_burst) need = out.need_bytes;
            if (ok && !(r.scratch_bytes && out.scratch >= text.start && out.scratch < text.end)) {
                ok = 0; reserved = (struct pv2_range){0, 0};
                for (uint32_t i = 0; i < facts.layout.range_count && !reserved.end; ++i) {
                    struct pv2_range l = {facts.layout.ranges[i].start, facts.layout.ranges[i].end & ~3u};
                    if (l.end >= l.start + PV2_STARTER_SIZE && l.start >= text.start && l.end <= text.end) reserved = (struct pv2_range){l.end - PV2_STARTER_SIZE, l.end};
                }
                q.reserve_live = keep_reserved;
                if (reserved.end) ok = !pv2_resident_place(&q, needed, at, &out);
            }
            if (with_burst) burst = ok; else entry = ok;
        }
        const int sound = out.parts & PV2_NEED_SOUND, idle = out.use_idle != 0, mdec = out.parts & PV2_NEED_MDEC, skip = out.parts & PV2_NEED_SKIP, base = out.parts & PV2_NEED_BASE,
                  music = PV2_HAS_MUSIC(PV2_NEED_BURST | PV2_NEED_MUSIC * tracks | out.parts | out.load_exec);
        const int any = !pv2_resident_place(&r, needed, at, &out);
        uint32_t lib = 0;
        for (uint32_t i = 0; i < facts.layout.range_count; ++i) lib += facts.layout.ranges[i].end - facts.layout.ranges[i].start;
        printf("%s ok%s%s%s%s%s %s%s%s%s%s%s need %u extra %u lib %u kernel %u exec %u\n", leaf, stream ? " stream" : "", !inside ? "" : lost & 1u << PV2_RESIDENT_DROP_IDLE ? inside_burst ? " inside-noidle insideburst" : " inside-noidle" : inside_burst ? " inside insideburst" : " inside",
               entry ? " entry" : "", burst ? " burst" : "", any ? " any" : "", burst && sound ? " sound" : "", burst && idle ? " idle" : "", burst && mdec ? " mdec" : "", burst && skip ? " skip" : "", burst && music ? " music" : "", burst && base ? " base" : "", need, r.scratch_bytes,
               lib, room(kernel, n), facts.exec_sites);
    }
    return 0;
}
