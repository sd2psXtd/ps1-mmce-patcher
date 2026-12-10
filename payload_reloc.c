#include "payload_reloc.h"

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

uint32_t pv2_payload_needed(const struct pv2_payload *p, const uint16_t *names, uint32_t count,
                            int mode, uint8_t needed[PV2_MAX_CHUNKS]) {
    uint32_t i, k, total = 0;
    int changed;
    const struct pv2_symref *cfg[20];   /* up to 18 roots below */
    uint32_t roots = 0;
    if (!p || p->chunk_count > PV2_MAX_CHUNKS) return 0;
    for (i = 0; i < PV2_MAX_CHUNKS; ++i) needed[i] = 0;
    for (i = 0; i < count; ++i) {
        int found = 0;
        for (k = 0; k < p->hook_count; ++k)
            if (p->hooks[k].name == names[i]) { needed[p->hooks[k].ref.chunk] = 1; found = 1; }
        if (!found) return 0;
    }
    cfg[roots++] = &p->config; cfg[roots++] = &p->session; cfg[roots++] = &p->disc_config;
    cfg[roots++] = &p->read_impl; cfg[roots++] = &p->reset_callback;
    cfg[roots++] = (mode & PV2_NEED_DISC) ? &p->sector_step : &p->file_step;
    if (mode & PV2_NEED_REDIRECT) {
        cfg[roots++] = &p->base_impl; cfg[roots++] = &p->redirect_step;
        cfg[roots++] = &p->redirect; cfg[roots++] = &p->file_step;
    }
    if (mode & PV2_NEED_LOAD_EXEC) { cfg[roots++] = &p->load_exec; cfg[roots++] = &p->bios_cd_init; }
    if (mode & PV2_NEED_IDLE) cfg[roots++] = &p->idle_thunk;
    if (mode & PV2_NEED_STREAM) { cfg[roots++] = &p->stream_config; cfg[roots++] = &p->vblank; }
    if (mode & PV2_NEED_SUBQ) cfg[roots++] = &p->subq_find;
#ifdef PV2_TEST_RETURN_EXEC
    if (mode & PV2_NEED_RETURN_EXEC) cfg[roots++] = &p->returning_exec;
#endif
    for (i = 0; i < roots; ++i) if (cfg[i]->chunk < p->chunk_count) needed[cfg[i]->chunk] = 1;
    do {
        changed = 0;
        for (i = 0; i < p->reloc_count; ++i) {
            const struct pv2_reloc *r = &p->relocs[i];
            if (needed[r->chunk] && !needed[r->target_chunk]) { needed[r->target_chunk] = 1; changed = 1; }
        }
    } while (changed);
    for (i = 0; i < p->chunk_count; ++i) if (needed[i]) total += p->chunks[i].size;
    return total;
}

int pv2_payload_place(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                      struct pv2_range *ranges, uint32_t range_count, uint32_t extra_size,
                      uint32_t addr[PV2_MAX_CHUNKS], uint32_t *extra_addr) {
    static uint8_t done[PV2_MAX_CHUNKS + 1];
    uint32_t i, r, n = p->chunk_count;
    for (i = 0; i <= n; ++i) done[i] = 0;
    for (i = 0; i < n; ++i) { addr[i] = 0; if (!needed[i]) done[i] = 1; }
    if (!extra_size) done[n] = 1;
    *extra_addr = 0;
    for (;;) {
        /* Largest remaining item; the extra block counts as index n. */
        uint32_t best = 0xffffffffu, best_size = 0, size, align;
        for (i = 0; i <= n; ++i) {
            if (done[i]) continue;
            size = i < n ? p->chunks[i].size : extra_size;
            if (best == 0xffffffffu || size > best_size) { best = i; best_size = size; }
        }
        if (best == 0xffffffffu) return 0;
        align = best < n ? p->chunks[best].align : 4u;
        if (!align || (align & (align - 1))) return -1;
        /* Best fit: the range that leaves the least room after the item, so
         * large gaps stay free for large items (first fit wasted them on small
         * chunks: Spyro YotD lacked room with 81 bytes to spare in total). */
        uint32_t pick = range_count, pick_left = 0, pick_a = 0;
        for (r = 0; r < range_count; ++r) {
            uint32_t a = (ranges[r].start + align - 1u) & ~(align - 1u);
            if (a >= ranges[r].start && a <= ranges[r].end && ranges[r].end - a >= best_size) {
                uint32_t left = ranges[r].end - a - best_size;
                if (pick == range_count || left < pick_left) { pick = r; pick_left = left; pick_a = a; }
            }
        }
        if (pick == range_count) return -2;
        if (best < n) addr[best] = pick_a; else *extra_addr = pick_a;
        ranges[pick].start = pick_a + best_size;
        done[best] = 1;
    }
}

int pv2_payload_install(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                        const uint32_t addr[PV2_MAX_CHUNKS],
                        uint8_t *(*map)(void *ctx, uint32_t a), void *ctx,
                        pv2_payload_fetch fetch, void *fctx) {
    uint32_t i, k;
    for (i = 0; i < p->chunk_count; ++i) {
        uint8_t *dst;
        if (!needed[i]) continue;
        if (!addr[i] || (addr[i] & (p->chunks[i].align - 1u))) return -1;
        dst = map(ctx, addr[i]);
        if (p->bytes) {
            for (k = 0; k < p->chunks[i].size; ++k) dst[k] = p->bytes[p->chunks[i].offset + k];
        } else if (!fetch || fetch(fctx, p->file_offset + p->chunks[i].offset, dst, p->chunks[i].size)) {
            return -7;
        }
    }
    for (i = 0; i < p->reloc_count; ++i) {
        const struct pv2_reloc *r = &p->relocs[i];
        uint32_t t, w, at;
        uint8_t *field;
        if (!needed[r->chunk]) continue;
        if (r->chunk >= p->chunk_count || r->target_chunk >= p->chunk_count || !needed[r->target_chunk] ||
            r->offset > p->chunks[r->chunk].size - 4u)
            return -2;
        t = addr[r->target_chunk] + (uint32_t)r->target_off;
        at = addr[r->chunk] + r->offset;
        field = map(ctx, at);
        w = get32(field);
        switch (PV2_RELOC_KIND(r)) {
        case 1: w = t; break;
        case 2:
            if (((at + 4u) & 0xf0000000u) != (t & 0xf0000000u)) return -3;
            w = (w & 0xfc000000u) | ((t >> 2) & 0x03ffffffu);
            break;
        case 3: w = (w & 0xffff0000u) | (((t + 0x8000u) >> 16) & 0xffffu); break;
        case 4: {
            const struct pv2_reloc *h;
            uint32_t hi, lo;
            if (PV2_RELOC_PAIR(r) >= p->reloc_count) return -4;
            h = &p->relocs[PV2_RELOC_PAIR(r)];
            if (PV2_RELOC_KIND(h) != 3 || !needed[h->target_chunk]) return -4;
            hi = ((addr[h->target_chunk] + (uint32_t)h->target_off + 0x8000u) >> 16) & 0xffffu;
            lo = t - (hi << 16);
            if (lo >= 0x8000u && lo < 0xffff8000u) return -5;
            w = (w & 0xffff0000u) | (lo & 0xffffu);
            break;
        }
        default: return -6;
        }
        put32(field, w);
    }
    return 0;
}

uint32_t pv2_payload_address(const struct pv2_symref *ref, const uint8_t needed[PV2_MAX_CHUNKS],
                             const uint32_t addr[PV2_MAX_CHUNKS]) {
    if (ref->chunk >= PV2_MAX_CHUNKS || !needed[ref->chunk]) return 0;
    return addr[ref->chunk] + ref->offset;
}
