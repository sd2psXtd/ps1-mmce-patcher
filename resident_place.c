/* SPDX-License-Identifier: MIT */
#include "resident_place.h"

static int implements(const struct pv2_payload *p, uint16_t name) {
    for (uint32_t k = 0; k < p->hook_count; ++k) if (p->hooks[k].name == name) return 1;
    return 0;
}

/* Where a resident may go: the ranges, those behind base_n only with the window. */
struct room {
    struct pv2_range ranges[PV2_RESIDENT_RANGE_CAP];
    uint32_t n, base_n;
};
/* 0 if all of it finds a place: the parts, idle poll and hooks of *result. */
static int place(const struct pv2_resident_request *r, const struct room *room, const uint16_t *names, uint32_t name_count, int allow_window,
                 uint8_t needed[PV2_MAX_CHUNKS], uint32_t addr[PV2_MAX_CHUNKS], struct pv2_resident_result *result) {
    enum { CAP = PV2_RESIDENT_RANGE_CAP };
    struct pv2_range all[CAP];
    const int mode = (r->mode & ~PV2_OPTIONAL) | result->parts | result->load_exec | (result->use_idle ? PV2_NEED_IDLE : 0);
    result->need_bytes = pv2_payload_needed(r->payload, names, name_count, mode, needed);
    if (!result->need_bytes) return -1;
    for (uint32_t pass = 0; pass < 2u * (1u + (uint32_t)allow_window); ++pass) {
        uint32_t na = pass & 2u ? room->n : room->base_n, bytes = 0;
        for (uint32_t i = 0; i < na; ++i) all[i] = room->ranges[i];
        if (r->reserve_live) na = r->reserve_live(r->context, all, na, CAP);
        for (uint32_t i = 0; i < na; ++i) if (all[i].end > all[i].start) bytes += all[i].end - all[i].start;
        if (bytes < result->need_bytes + r->scratch_bytes) { pass |= 1u; continue; }
        /* Best fit is the usual choice. A bounded retry spreads the largest chunks across the
         * ranges before dropping features or claiming the stack window. */
        if (!pv2_payload_place_fit(r->payload, needed, all, na, r->home.end ? &r->home : 0,
                                   r->scratch_bytes, addr, &result->scratch, pass & 1u)) {
            result->in_libcd = !(pass & 2u);
            return 0;
        }
        if (na < 2u) pass |= 1u;
    }
    return -2;
}

#define LOST(is, what) ((is) ? 1u << PV2_RESIDENT_DROP_##what : 0u)
int pv2_resident_place(const struct pv2_resident_request *r, uint8_t needed[PV2_MAX_CHUNKS],
                       uint32_t addr[PV2_MAX_CHUNKS], struct pv2_resident_result *result) {
    enum { CAP = PV2_RESIDENT_RANGE_CAP };
    struct room room;
    struct pv2_range *const ranges = room.ranges;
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
    room.base_n = n;
    const int window_available = r->allow_window && r->window.end > r->window.start;
    if (window_available) ranges[n++] = r->window;
    room.n = n;

    uint16_t names[PV2_RESIDENT_NAME_MAX];
    uint32_t name_count = r->name_count;
    if (name_count > PV2_RESIDENT_NAME_MAX) return -1;
    for (uint32_t i = 0; i < name_count; ++i) names[i] = r->names[i];
    int allow_window = 0, idle_dropped = 0, parts = r->mode & PV2_OPTIONAL;   /* parts: tried again at each step below */
    *result = (struct pv2_resident_result){.use_idle = r->use_idle, .load_exec = r->load_exec, .parts = parts};

    for (int failed; (failed = place(r, &room, names, name_count, allow_window, needed, addr, result)) != 0;) {
        if (failed == -1) return -1;
        if (r->sure_count && name_count > r->sure_count) {
            name_count = r->sure_count;
        } else if (result->parts & PV2_NEED_BASE) {
            result->parts &= ~PV2_NEED_BASE;       /* only in case that bursts do not work at any rate */
        } else if (result->parts & PV2_NEED_SCAN && r->may_drop_scan == 1) {
            result->parts &= ~PV2_NEED_SCAN;
        } else if (result->parts & PV2_NEED_SKIP) {
            result->parts &= ~PV2_NEED_SKIP;
        } else if (result->parts & PV2_NEED_MDEC) {
            result->parts &= ~PV2_NEED_MDEC;
        } else if (result->parts & PV2_NEED_THREADS) {
            result->parts &= ~PV2_NEED_THREADS;
        } else if (name_count > r->called_count) {
            name_count = r->called_count;
        } else if (result->parts & PV2_NEED_SOUND) {   /* it goes after the window and the idle poll (most discs have sound); each step with everything again */
            if (!allow_window && window_available) {
                allow_window = 1;
            } else if (result->use_idle) {
                result->use_idle = 0; allow_window = 0;
            } else if (r->may_drop_scan && parts & PV2_NEED_SCAN) {
                parts &= ~PV2_NEED_SCAN;
                allow_window = 0; result->use_idle = r->use_idle;
            } else {
                parts &= ~(PV2_NEED_SOUND | PV2_NEED_SKIP);
                parts |= r->mode & PV2_NEED_SCAN;
                allow_window = 0; result->use_idle = r->use_idle;
            }
            result->parts = parts; name_count = r->sure_count ? r->sure_count : r->name_count;
        } else if (result->use_idle && !allow_window) {
            result->use_idle = 0;
            idle_dropped = 1;
        } else if (!allow_window && window_available) {
            allow_window = 1;
            if (idle_dropped) { result->use_idle = 1; idle_dropped = 0; }
        } else if (result->use_idle) {
            result->use_idle = 0;
        } else if (result->parts & PV2_NEED_WHOLE) {   /* small, and no film without it */
            result->parts &= ~PV2_NEED_WHOLE;
        } else if (result->load_exec & PV2_NEED_AUDIO) {
            result->load_exec &= ~PV2_NEED_AUDIO;
        } else if (result->load_exec) {
            result->load_exec = 0;
        } else return -2;
    }
    int moved = 0;
    /* Functions the program does not call itself went all at once. A part of it that is loaded later may call one
     * (Iron & Blood: CdSyncCallback, or it waits for ever), and most are small: each that fits comes back. */
    const uint32_t all_names = r->sure_count ? r->sure_count : r->name_count;
    for (uint32_t i = name_count; i < all_names; ++i) {
        const uint16_t name = names[i];
        names[i] = names[name_count]; names[name_count] = name;
        moved = place(r, &room, names, name_count + 1u, allow_window, needed, addr, result);
        if (moved) { names[name_count] = names[i]; names[i] = name; }
        else ++name_count;
    }
    /* A smaller part may fit where a larger one that went after it was. */
    static const int again[] = {PV2_NEED_SKIP, PV2_NEED_MDEC, PV2_NEED_SCAN};
    for (uint32_t i = 0; i < 3; ++i) {
        const int part = again[i] & parts & ~result->parts;
        if (!part) continue;
        result->parts |= part;
        moved = place(r, &room, names, name_count, allow_window, needed, addr, result);
        if (moved) result->parts &= ~part;
    }
    if (moved && place(r, &room, names, name_count, allow_window, needed, addr, result)) return -2;   /* it did before */
    const int gone = r->mode & PV2_OPTIONAL & ~result->parts, starts = r->load_exec & ~result->load_exec;
    result->lost = LOST(gone & PV2_NEED_BASE, BASE) | LOST(gone & PV2_NEED_SCAN, SCAN) | LOST(gone & PV2_NEED_SOUND, SOUND) |
                   LOST(gone & PV2_NEED_MDEC, MDEC) | LOST(gone & PV2_NEED_SKIP, SKIP) | LOST(gone & PV2_NEED_WHOLE, WHOLE) | LOST(gone & PV2_NEED_THREADS, THREADS) | LOST(name_count < all_names, UNCALLED) |
                   LOST(r->use_idle && !result->use_idle, IDLE) | LOST(starts & PV2_NEED_AUDIO, AUDIO) |
                   LOST(starts & ~PV2_NEED_AUDIO, LOAD_EXEC) | (result->in_libcd ? 0u : 1u << PV2_RESIDENT_TRY_WINDOW);
    return 0;
}

const struct pv2_payload *pv2_resident_hooks(const struct pv2_payload *variants, uint32_t variant_count,
    const struct pv2_layout_result *layout,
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
        if (k < h->name_count) continue;
        if (k == PV2_RESIDENT_NAME_MAX) return 0;   /* more hooks than any payload has */
        h->names[h->name_count++] = layout->calls[i].name;
    }
    h->called_count = h->name_count;
    uint32_t sure = 0;
    /* Keep original entry jumps for overlays and indirect callers. */
    for (uint32_t k = 0; k < layout->hooked_count; ++k) {
        uint16_t nm = layout->hooked[k].name;
        if (!implements(payload, nm) && k < layout->sure_hooked) continue;   /* without it the others stay entries that do nothing */
        if (h->entry_count == PV2_RESIDENT_ENTRY_MAX) return 0;
        uint32_t a = pv2_call_pc(&layout->hooked[k]), inside = 0, dup = 0;
        for (uint32_t r = 0; a && r < layout->range_count; ++r)
            if (a >= layout->ranges[r].start && a + 8u <= layout->ranges[r].end) inside = 1;
        for (uint32_t e = 0; e < h->entry_count; ++e) if (h->entries[e] == a) dup = 1;
        if (inside && !dup && !(a & 3u)) {
            h->entries[h->entry_count] = a;
            h->entry_names[h->entry_count++] = nm;
        }
        if (k < layout->sure_hooked) sure = h->entry_count;
    }
    h->sure_count = h->name_count;
    for (uint32_t e = 0; e < h->entry_count; ++e) {
        uint32_t k;
        if (!implements(payload, h->entry_names[e])) continue;
        for (k = 0; k < h->name_count && h->names[k] != h->entry_names[e]; ++k) { }
        if (k == h->name_count && h->name_count < PV2_RESIDENT_NAME_MAX)
            h->names[h->name_count++] = h->entry_names[e];
        if (e < sure) h->sure_count = h->name_count;
    }
    return payload;
}
