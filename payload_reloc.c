#include "payload_reloc.h"

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

void pv2_payload_tracks(const struct pv2_payload *p, uint32_t tracks) {
    if (p->disc_config.chunk >= p->chunk_count) return;
    p->chunks[p->disc_config.chunk].size = (uint16_t)(p->disc_config.offset + PV2_DISC_TRACK_TABLE + 4u * (!tracks ? 1u : tracks > 99u ? 99u : tracks)) & 0x7fffu;
}

/* The relocations of chunk c, and what it needs, end here. */
static uint32_t relocs_end(const struct pv2_payload *p, uint32_t c) {
    return c + 1u < p->chunk_count ? p->chunks[c + 1u].first_reloc : p->reloc_count;
}
static uint32_t needs_end(const struct pv2_payload *p, uint32_t c) {
    return c + 1u < p->chunk_count ? p->chunks[c + 1u].first_need : p->need_count;
}
static void need(uint8_t needed[PV2_MAX_CHUNKS], uint16_t *list, uint32_t *n, uint32_t chunk) {
    if (needed[chunk]) return;
    needed[chunk] = 1;
    list[(*n)++] = (uint16_t)chunk;
}
uint32_t pv2_payload_needed(const struct pv2_payload *p, const uint16_t *names, uint32_t count,
                            int mode, uint8_t needed[PV2_MAX_CHUNKS]) {
    uint32_t i, k, total = 0, n = 0;
    uint16_t list[PV2_MAX_CHUNKS];      /* the needed chunks, in the order found */
    const struct pv2_symref *cfg[32];   /* up to 32 roots below */
    const int last = PV2_BURSTS_ONLY(mode);
    uint32_t roots = 0;
    if (!p || p->chunk_count > PV2_MAX_CHUNKS) return 0;
    for (i = 0; i < PV2_MAX_CHUNKS; ++i) needed[i] = 0;
    for (i = 0; i < count; ++i) {
        int found = 0;
        for (k = 0; k < p->hook_count; ++k)
            if (p->hooks[k].name == names[i]) { need(needed, list, &n, p->hooks[k].ref.chunk); found = 1; }
        if (!found) return 0;
    }
    cfg[roots++] = &p->config; cfg[roots++] = &p->session; cfg[roots++] = &p->disc_config;
    cfg[roots++] = &p->read_impl; cfg[roots++] = &p->reset_callback;
    cfg[roots++] = last ? &p->burst_last : (mode & PV2_NEED_DISC) ? &p->sector_step : &p->file_step;
    if (mode & PV2_NEED_REDIRECT) {
        cfg[roots++] = &p->base_impl; cfg[roots++] = &p->redirect_step;
        cfg[roots++] = &p->redirect; cfg[roots++] = &p->file_step;
    }
    if (mode & PV2_NEED_LOAD_EXEC) cfg[roots++] = &p->load_exec;
    if (mode & PV2_NEED_LOAD) cfg[roots++] = &p->load;
    if (mode & PV2_NEED_EXEC) cfg[roots++] = &p->exec_program;
    if (mode & PV2_NEED_IDLE) cfg[roots++] = &p->idle_thunk;
    if (mode & PV2_NEED_STREAM) { cfg[roots++] = &p->stream_config; cfg[roots++] = &p->vblank; }
    if (mode & PV2_NEED_SCAN) cfg[roots++] = &p->overlay_check;
    if (mode & PV2_NEED_AUDIO) cfg[roots++] = &p->audio;
    if (mode & PV2_NEED_MDEC) { cfg[roots++] = &p->mdec; if (mode & PV2_NEED_PACE) cfg[roots++] = &p->pace; }
    if (mode & PV2_NEED_SOUND) cfg[roots++] = &p->sound;
    if (PV2_HAS_MUSIC(mode)) cfg[roots++] = &p->music;
    if (mode & PV2_NEED_SKIP) cfg[roots++] = &p->skip;
    if (mode & PV2_NEED_CHANGE) cfg[roots++] = &p->change;
    if (mode & PV2_NEED_THREADS) cfg[roots++] = &p->thread_tick;
    if (mode & PV2_NEED_WHOLE) cfg[roots++] = &p->whole;
    if (mode & PV2_NEED_SUBQ) cfg[roots++] = &p->subq_find;
    if (mode & PV2_NEED_BURST) { cfg[roots++] = &p->burst_base; cfg[roots++] = &p->burst_step; }
    if (mode & PV2_NEED_BACK) { cfg[roots++] = &p->back; cfg[roots++] = &p->notes; }
    for (i = 0; i < roots; ++i) if (cfg[i]->chunk < p->chunk_count) need(needed, list, &n, cfg[i]->chunk);
    for (i = 0; i < n; ++i) {
        const uint32_t c = list[i];
        total += p->chunks[c].size;
        for (k = p->chunks[c].first_need; k < needs_end(p, c); ++k) need(needed, list, &n, p->needs[k]);
    }
    return total;
}

/* Order of placing: what must be at home (bit 31, bit 0) first, then the
 * largest first; the extra block counts as index chunk_count. */
static uint32_t place_key(const struct pv2_payload *p, uint32_t i, uint32_t extra_size, const struct pv2_range *home) {
    if (i == p->chunk_count) return extra_size << 1;
    return (uint32_t)p->chunks[i].size << 1 | (home && p->chunks[i].data ? 0x80000001u : 0u);
}

int pv2_payload_place_fit(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                      struct pv2_range *ranges, uint32_t range_count, const struct pv2_range *home, uint32_t extra_size,
                      uint32_t addr[PV2_MAX_CHUNKS], uint32_t *extra_addr, int spread) {
    uint16_t order[PV2_MAX_CHUNKS + 1];   /* no deeper than the list of pv2_payload_needed, which the same callers use */
    uint32_t i, j, r, n = p->chunk_count, count = 0;
    for (i = 0; i < n; ++i) addr[i] = 0;
    *extra_addr = 0;
    for (i = 0; i <= n; ++i) {
        const uint32_t key = place_key(p, i, extra_size, home);
        if (i < n ? !needed[i] : !extra_size) continue;
        for (j = count++; j && place_key(p, order[j - 1u], extra_size, home) < key; --j) order[j] = order[j - 1u];
        order[j] = (uint16_t)i;
    }
    for (i = 0; i < count; ++i) {
        const uint32_t best = order[i], best_size = best < n ? p->chunks[best].size : extra_size,
                       inside = place_key(p, best, extra_size, home) & 1u;
        uint32_t align = best < n ? p->chunks[best].align : 4u;
        if (!align || (align & (align - 1))) return -1;
        /* Best fit: the range that leaves the least room after the item, so that large gaps stay free for large items
         * (Spyro: Year of the Dragon had no room with first fit). */
        uint32_t pick = range_count, pick_left = 0, pick_a = 0;
        for (r = 0; r < range_count; ++r) {
            uint32_t a = (ranges[r].start + align - 1u) & ~(align - 1u);
            if (inside && (ranges[r].start < home->start || ranges[r].end > home->end)) continue;
            if (a >= ranges[r].start && a <= ranges[r].end && ranges[r].end - a >= best_size) {
                uint32_t left = ranges[r].end - a - best_size;
                if (pick == range_count || (spread ? left > pick_left : left < pick_left)) {
                    pick = r; pick_left = left; pick_a = a;
                }
            }
        }
        if (pick == range_count) return -2;
        if (best < n) addr[best] = pick_a; else *extra_addr = pick_a;
        ranges[pick].start = pick_a + best_size;
    }
    return 0;
}
int pv2_payload_place(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                      struct pv2_range *ranges, uint32_t range_count, const struct pv2_range *home, uint32_t extra_size,
                      uint32_t addr[PV2_MAX_CHUNKS], uint32_t *extra_addr) {
    return pv2_payload_place_fit(p, needed, ranges, range_count, home, extra_size, addr, extra_addr, 0);
}

int pv2_payload_install(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                        const uint32_t addr[PV2_MAX_CHUNKS],
                        uint8_t *(*map)(void *ctx, uint32_t a), void *ctx,
                        pv2_payload_fetch fetch, void *fctx) {
    enum { PART = 64 };
    struct pv2_reloc part[PART];        /* from relocation `have` on */
    uint32_t i, k, have = 0, count = 0;
    for (i = 0; i < p->chunk_count; ++i) {
        uint8_t *dst;
        if (!(needed[i] & 1u)) continue;
        if (!addr[i] || (addr[i] & (p->chunks[i].align - 1u))) return -1;
        dst = map(ctx, addr[i]);
        if (p->bytes) {
            for (k = 0; k < p->chunks[i].size; ++k) dst[k] = p->bytes[p->chunks[i].offset + k];
        } else if (!fetch || fetch(fctx, p->file_offset + p->chunks[i].offset, dst, p->chunks[i].size)) {
            return -7;
        }
    }
    for (k = 0; k < p->chunk_count; ++k) if (needed[k]) for (i = p->chunks[k].first_reloc; i < relocs_end(p, k); ++i) {
        const struct pv2_reloc *r;
        uint32_t t, w, at;
        uint8_t *field;
        if (p->relocs) r = &p->relocs[i];
        else {
            if (i - have >= count) {
                have = i; count = p->reloc_count - i < PART ? p->reloc_count - i : PART;
                if (!fetch || fetch(fctx, p->reloc_offset + i * (uint32_t)sizeof *r, (uint8_t *)part, count * (uint32_t)sizeof *r)) return -7;
            }
            r = &part[i - have];
        }
        if (r->chunk >= p->chunk_count || !needed[r->chunk] || r->word * 4u > p->chunks[k].size - 4u) return -2;
        t = addr[r->chunk] + (uint32_t)(int32_t)r->off;
        at = addr[k] + r->word * 4u;
        field = map(ctx, at);
        w = get32(field);
        switch (r->kind) {
        case PV2_RELOC_32: w = t; break;
        case PV2_RELOC_26:
            if (((at + 4u) & 0xf0000000u) != (t & 0xf0000000u)) return -3;
            w = (w & 0xfc000000u) | ((t >> 2) & 0x03ffffffu);
            break;
        case PV2_RELOC_HI16: w = (w & 0xffff0000u) | (((t + 0x8000u) >> 16) & 0xffffu); break;
        case PV2_RELOC_LO16: {
            uint32_t hi, lo;
            if (r->hi_chunk >= p->chunk_count || !needed[r->hi_chunk]) return -4;
            hi = ((addr[r->hi_chunk] + (uint32_t)(int32_t)r->hi_off + 0x8000u) >> 16) & 0xffffu;
            lo = t - (hi << 16);
            if (lo >= 0x8000u && lo < 0xffff8000u) return -5;
            w = (w & 0xffff0000u) | (lo & 0xffffu);
            break;
        }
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
