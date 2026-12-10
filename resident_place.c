/* SPDX-License-Identifier: MIT */
#include "resident_place.h"

static int implements(const struct pv2_payload *p, uint16_t name) {
    for (uint32_t k = 0; k < p->hook_count; ++k) if (p->hooks[k].name == name) return 1;
    return 0;
}

/* r minus [lo, hi) (a piece is dropped when there is no room to split). */
static uint32_t range_cut(struct pv2_range *r, uint32_t n, uint32_t cap, uint32_t lo, uint32_t hi) {
    for (uint32_t i = 0; i < n; ++i) {
        if (hi <= r[i].start || lo >= r[i].end) continue;
        if (lo > r[i].start && hi < r[i].end) {
            if (n < cap) { r[n].start = hi; r[n].end = r[i].end; ++n; }
            r[i].end = lo;
        } else if (lo > r[i].start) r[i].end = lo;
        else r[i].start = hi < r[i].end ? hi : r[i].end;
    }
    return n;
}
/* Chunks that run while BIOS LoadExec's replacement copies a module
 * (pv2_load_exec and everything it references): only these must stay clear
 * of the modules; the rest of the resident is dead once the module starts. */
/* Temporaries (~1.75 KiB). The launcher builds with PV2_PLACE_WORK = the
 * address of a buffer that is free during placement (its image is full). */
struct place_work { uint32_t a_addr[PV2_MAX_CHUNKS]; uint8_t keep[PV2_MAX_CHUNKS], a_need[PV2_MAX_CHUNKS], b_need[PV2_MAX_CHUNKS]; };
#ifdef PV2_PLACE_WORK
extern uint8_t PV2_PLACE_WORK[];
#define work (*(struct place_work *)(uintptr_t)PV2_PLACE_WORK)
#else
static struct place_work work;
#endif
#define load_exec_keep work.keep
static void load_exec_closure(const struct pv2_payload *p, const struct pv2_symref *root) {
    int changed;
    for (uint32_t i = 0; i < PV2_MAX_CHUNKS; ++i) load_exec_keep[i] = 0;
    if (root->chunk < p->chunk_count) load_exec_keep[root->chunk] = 1;
    do {
        changed = 0;
        for (uint32_t i = 0; i < p->reloc_count; ++i) {
            const struct pv2_reloc *r = &p->relocs[i];
            if (load_exec_keep[r->chunk] && !load_exec_keep[r->target_chunk]) { load_exec_keep[r->target_chunk] = 1; changed = 1; }
        }
    } while (changed);
}
/* Place the closure in `safe`, everything else in `all` minus the closure. */
static int place_split(const struct pv2_payload *p, const uint8_t *needed, struct pv2_range *safe, uint32_t ns,
                       struct pv2_range *all, uint32_t na, uint32_t cap, uint32_t extra,
                       uint32_t *addr, uint32_t *extra_addr) {
    uint8_t *a_need = work.a_need, *b_need = work.b_need;
    uint32_t *a_addr = work.a_addr;
    uint32_t unused;
    for (uint32_t i = 0; i < PV2_MAX_CHUNKS; ++i) {
        a_need[i] = needed[i] && load_exec_keep[i];
        b_need[i] = needed[i] && !load_exec_keep[i];
    }
    if (pv2_payload_place(p, a_need, safe, ns, 0, a_addr, &unused)) return -1;
    for (uint32_t i = 0; i < p->chunk_count; ++i)
        if (a_need[i]) na = range_cut(all, na, cap, a_addr[i], a_addr[i] + p->chunks[i].size);
    if (pv2_payload_place(p, b_need, all, na, extra, addr, extra_addr)) return -1;
    for (uint32_t i = 0; i < p->chunk_count; ++i) if (a_need[i]) addr[i] = a_addr[i];
    return 0;
}
static void notice(const struct pv2_resident_request *r, enum pv2_resident_notice event) {
    if (r->notify) r->notify(r->context, event);
}

int pv2_resident_place(const struct pv2_resident_request *r, uint8_t needed[PV2_MAX_CHUNKS],
                       uint32_t addr[PV2_MAX_CHUNKS], struct pv2_resident_result *result) {
    enum { CAP = PV2_RESIDENT_RANGE_CAP };
    struct pv2_range ranges[CAP], all[CAP], safe[CAP];
    uint32_t n = r->layout->range_count;
    for (uint32_t i = 0; i < n; ++i)
        ranges[i] = (struct pv2_range){r->layout->ranges[i].start, r->layout->ranges[i].end};
    for (uint32_t e = 0; e < r->entry_count; ++e)
        for (uint32_t i = 0; i < n; ++i)
            if (r->entries[e] >= ranges[i].start && r->entries[e] + 8u <= ranges[i].end) {
                if (n + 1u < CAP) ranges[n++] = (struct pv2_range){r->entries[e] + 8u, ranges[i].end};
                ranges[i].end = r->entries[e];
                break;
            }
    for (uint32_t i = 0; i < r->kernel_count && n + 1u < CAP; ++i)
        if (r->kernel[i].end > r->kernel[i].start) ranges[n++] = r->kernel[i];
    const uint32_t base_n = n;
    const int window_available = r->allow_window && r->window.end > r->window.start;
    if (window_available) ranges[n++] = r->window;

    uint32_t name_count = r->name_count;
    int allow_window = 0, idle_dropped = 0;
    *result = (struct pv2_resident_result){.use_idle = r->use_idle, .load_exec = r->load_exec};

    for (;;) {
        int mode = r->mode | (result->load_exec ? PV2_NEED_LOAD_EXEC : 0) |
                   (result->use_idle ? PV2_NEED_IDLE : 0);
        result->need_bytes = pv2_payload_needed(r->payload, r->names, name_count, mode, needed);
        if (!result->need_bytes) return -1;
        for (uint32_t pass = 0; pass <= (uint32_t)allow_window; ++pass) {
            uint32_t na = pass ? n : base_n;
            for (uint32_t i = 0; i < na; ++i) all[i] = ranges[i];
            if (r->reserve_live) na = r->reserve_live(r->context, all, na, CAP);
            int placed;
            if (result->load_exec || r->keep_root) {
                load_exec_closure(r->payload, result->load_exec ? &r->payload->load_exec : r->keep_root);
                for (uint32_t i = 0; i < na; ++i) safe[i] = all[i];
                uint32_t (*exclude)(void *, struct pv2_range *, uint32_t, uint32_t) =
                    result->load_exec ? r->exclude_modules : r->exclude_keep;
                uint32_t ns = exclude ? exclude(r->context, safe, na, CAP) : na;
                placed = !place_split(r->payload, needed, safe, ns, all, na, CAP,
                                      r->scratch_bytes, addr, &result->scratch);
            } else {
                placed = !pv2_payload_place(r->payload, needed, all, na, r->scratch_bytes,
                                            addr, &result->scratch);
            }
            if (placed) {
                result->in_libcd = !pass;
                return 0;
            }
        }
        if (name_count > r->called_count) {
            name_count = r->called_count;
            notice(r, PV2_RESIDENT_DROP_UNCALLED);
        } else if (result->use_idle && !allow_window) {
            result->use_idle = 0;
            idle_dropped = 1;
            notice(r, PV2_RESIDENT_DROP_IDLE);
        } else if (!allow_window && window_available) {
            allow_window = 1;
            if (idle_dropped) { result->use_idle = 1; idle_dropped = 0; }
            notice(r, PV2_RESIDENT_TRY_WINDOW);
        } else if (result->use_idle) {
            result->use_idle = 0;
            notice(r, PV2_RESIDENT_DROP_IDLE);
        } else if (result->load_exec) {
            result->load_exec = 0;
            notice(r, PV2_RESIDENT_DROP_LOAD_EXEC);
        } else return -2;
    }
}

const struct pv2_payload *pv2_resident_hooks(const struct pv2_payload *variants, uint32_t variant_count,
    const struct pv2_layout_result *layout, const struct pv2_libcd_result *detected,
    struct pv2_resident_hooks *h) {
    const struct pv2_payload *payload = 0;
#ifdef PV2_TEST_STREAM_ONLY   /* A/B tests: skip the smaller 'full' variant (worker + VBlank tick) */
    for (uint32_t v = variant_count > 1 ? 1u : 0u; v < variant_count && !payload; ++v) {
#else
    for (uint32_t v = 0; v < variant_count && !payload; ++v) {
#endif
        int all = 1;
        for (uint32_t i = 0; i < layout->call_count; ++i)
            if (!implements(&variants[v], layout->calls[i].name)) all = 0;
        if (all) payload = &variants[v];
    }
    if (!payload) return 0;
    h->name_count = h->entry_count = 0;
    for (uint32_t i = 0; i < layout->call_count; ++i) {
        uint32_t k;
        for (k = 0; k < h->name_count && h->names[k] != layout->calls[i].name; ++k) { }
        if (k == h->name_count) h->names[h->name_count++] = layout->calls[i].name;
    }
    h->called_count = h->name_count;
    /* Keep original entry jumps for overlays and indirect callers. */
    for (uint32_t k = 0; k < payload->hook_count && h->entry_count < PV2_RESIDENT_ENTRY_MAX; ++k) {
        uint16_t nm = payload->hooks[k].name;
        uint32_t a = detected->count[nm] == 1 ? detected->address[nm] : 0, inside = 0, dup = 0;
        for (uint32_t r = 0; a && r < layout->range_count; ++r)
            if (a >= layout->ranges[r].start && a + 8u <= layout->ranges[r].end) inside = 1;
        for (uint32_t e = 0; e < h->entry_count; ++e) if (h->entries[e] == a) dup = 1;
        if (inside && !dup && !(a & 3u)) {
            h->entries[h->entry_count] = a;
            h->entry_names[h->entry_count++] = nm;
        }
    }
    for (uint32_t e = 0; e < h->entry_count; ++e) {
        uint32_t k;
        for (k = 0; k < h->name_count && h->names[k] != h->entry_names[e]; ++k) { }
        if (k == h->name_count && h->name_count < PV2_LAYOUT_MAX_CALLS)
            h->names[h->name_count++] = h->entry_names[e];
    }
    return payload;
}
