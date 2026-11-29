#include "libcd_layout.h"

static uint32_t load(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* KSEG0/KSEG1 RAM alias -> KSEG0 address, else 0. */
static int kuseg_image;
void pv2_libcd_layout_kuseg(int on) { kuseg_image = on != 0; }
static uint32_t kseg0(uint32_t a) {
    uint32_t seg = a & 0xe0000000u;
    if (kuseg_image && a >= 0x00010000u && a < 0x00200000u) return 0x80000000u | a;
    if (seg != 0x80000000u && seg != 0xa0000000u) return 0;
    a &= 0x1fffffffu;
    if (a >= 0x00800000u) return 0;
    return 0x80000000u | (a & 0x001fffffu);
}

/* Function index containing address a (KSEG0), or -1. funcs sorted. */
static int find_func(const struct pv2_layout_workspace *ws, uint32_t n, uint32_t a) {
    uint32_t lo = 0, hi = n;
    if (!a) return -1;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (ws->funcs[mid].end <= a) lo = mid + 1u; else hi = mid;
    }
    return lo < n && ws->funcs[lo].start <= a ? (int)lo : -1;
}

/* addu/add/or rd=r with r as a source keeps a LUI base (indexed access:
 * "lui r,hi; addu r,r,idx; lw x,lo(r)"). */
static int index_add(uint32_t w, unsigned r) {
    uint32_t f = w & 63u;
    return (w >> 26) == 0 && (f == 32u || f == 33u || f == 37u) && ((w >> 11) & 31u) == r &&
           (((w >> 21) & 31u) == r || ((w >> 16) & 31u) == r);
}

static int writes_reg(uint32_t w, unsigned r) {
    uint32_t op = w >> 26;
    if (!r || index_add(w, r)) return 0;
    if (op == 0) {
        uint32_t f = w & 63u;
        if (f == 8u || f == 24u || f == 25u || f == 26u || f == 27u || f == 17u || f == 19u)
            return 0;                       /* jr, mult/div, mthi/mtlo */
        if (f == 9u) return ((w >> 11) & 31u) == r;   /* jalr rd */
        return ((w >> 11) & 31u) == r;
    }
    if (op == 3u) return r == 31u;
    if (op == 1u) return (((w >> 16) & 31u) == 16u || ((w >> 16) & 31u) == 17u) && r == 31u;
    if ((op >= 8u && op <= 15u) || (op >= 32u && op <= 38u)) return ((w >> 16) & 31u) == r;
    if (op == 16u || op == 18u) return ((w >> 21) & 31u) <= 2u && ((w >> 16) & 31u) == r; /* mfc/cfc */
    return 0;
}

static int add_ref(struct pv2_layout_workspace *ws, struct pv2_layout_result *out,
                   uint32_t pc, uint32_t to, int src, int dst, unsigned kind) {
    struct pv2_layout_ref *r;
    if (src == dst && src >= 0) return 1;   /* internal to one function */
    if (out->ref_count >= PV2_LAYOUT_MAX_REFS) return 0;
    r = &ws->refs[out->ref_count++];
    r->pc = pc; r->to = to; r->src = (int16_t)src; r->dst = (int16_t)dst;
    r->kind = (uint8_t)kind; r->deferred = 0;
    return 1;
}

/* A live libcd function may remain if it is a transparent wrapper: no
 * address construction, only sp-relative memory access, no indirect jumps,
 * syscalls or coprocessor access, internal branches only, and every call
 * targets a hooked entry or another live libcd function (checked itself). */
static int transparent(const pv2_image *image, const struct pv2_layout_workspace *ws,
                       uint32_t n, const struct pv2_layout_func *f) {
    uint32_t pc;
    for (pc = f->start; pc < f->end; pc += 4u) {
        uint32_t w = load(image->bytes + (pc - image->base)), op = w >> 26;
        unsigned rs = (w >> 21) & 31u, rt = (w >> 16) & 31u;
        if (op == 15u || (op >= 16u && op <= 19u) || op >= 48u) return 0;
        if (op >= 32u && op <= 46u && rs != 29u) return 0;
        if (op == 0) {
            uint32_t fn = w & 63u;
            if (fn == 9u || fn == 12u || fn == 13u) return 0;
            if (fn == 8u && rs != 31u) return 0;
        }
        if (op == 2u || op == 3u) {
            uint32_t t = kseg0(((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2));
            int d = find_func(ws, n, t);
            if (d < 0 || ws->funcs[d].start != t || !(ws->funcs[d].hooked || ws->funcs[d].live))
                return 0;
        } else if (op == 4u || op == 5u || op == 6u || op == 7u ||
                   (op == 1u && (rt == 0 || rt == 1 || rt == 16 || rt == 17))) {
            uint32_t t = pc + 4u + ((uint32_t)(int32_t)(int16_t)(w & 0xffffu) << 2);
            if (t < f->start || t >= f->end) return 0;
        }
    }
    return 1;
}

/* Streaming library (Psy-Q libcd St* + CdRead2): kept in place when present.
 * The boot EXE often never calls it; FMV players loaded later do, by absolute
 * address (NFS III). It manages its ring in libcd's own variables and reaches
 * the hardware only through hooked functions (CdControl, CdReady,
 * dma_execute, ...), so it may stay although it is not a transparent
 * wrapper; it must not touch I/O registers itself. */
static int keep_stream = 1;
void pv2_libcd_layout_keep_stream(int on) { keep_stream = on != 0; }
static int keep_name(uint16_t name) {
    return keep_stream && (name == PV2_LIBCD_CdRead2 || (name >= PV2_LIBCD_StCdInterrupt && name <= PV2_LIBCD_StUnSetRing) ||
                           name == PV2_LIBCD_data_ready_callback || name == PV2_LIBCD_init_ring_status ||
                           name == PV2_LIBCD_mem2mem);
}
static int touches_io(const pv2_image *image, const struct pv2_layout_func *f) {
    for (uint32_t pc = f->start; pc < f->end; pc += 4u) {
        uint32_t w = load(image->bytes + (pc - image->base)), hi = w & 0xffffu;
        if (w >> 26 == 15u && (hi == 0x1f80u || hi == 0xbf80u || hi == 0x9f80u)) return 1;
    }
    return 0;
}

static void fail(struct pv2_layout_result *out, enum pv2_layout_status s, uint32_t name, uint32_t pc) {
    out->status = s; out->detail_name = name; out->detail_pc = pc;
}

void pv2_libcd_layout(const pv2_image *image, const struct pv2_libcd_workspace *dws,
                      const struct pv2_libcd_result *detected,
                      const uint8_t hooked_names[PV2_LIBCD_NAMES],
                      struct pv2_layout_workspace *ws, struct pv2_layout_result *out) {
    uint32_t i, j, n = 0, words;
    int changed;
    if (!out) return;
    out->status = PV2_LAYOUT_BAD_ARGUMENT;
    out->detail_name = out->detail_pc = 0;
    out->func_count = out->ref_count = out->call_count = out->live_count = 0;
    out->dead_start = out->dead_end = 0;
    out->dead_total = out->dead_ranges = out->range_count = 0;
    out->ignored_tables = 0;
    if (!image || !image->bytes || !dws || !detected || !hooked_names || !ws ||
        (image->base & 3u) || (image->size & 3u) || image->size > UINT32_MAX - image->base)
        return;
    if (detected->status != PV2_LIBCD_OK) { out->status = PV2_LAYOUT_DETECT_FAILED; return; }
    words = (uint32_t)(image->size / 4u);

    /* 1. Function list from accepted bodies. A conflicted name is still a
     * known libcd body; it can never be hooked but may be dead. Identical
     * ranges accepted under several names merge into one unhookable body. */
    for (i = 0; i < detected->accepted_count; ++i) {
        const struct pv2_libcd_accept *a = &dws->accepted[i];
        struct pv2_layout_func f;
        uint32_t k, merged = 0;
        f.start = a->address; f.end = a->address + 4u * a->words; f.name = a->name;
        f.hooked = hooked_names[a->name] && detected->count[a->name] == 1;
        f.live = 0; f.pad = 0;
        f.keep = !f.hooked && keep_name(a->name);
        for (k = 0; k < n; ++k)
            if (ws->funcs[k].start == f.start && ws->funcs[k].end == f.end) {
                if (ws->funcs[k].name != f.name) ws->funcs[k].hooked = 0;
                merged = 1;
            }
        if (merged) continue;
        if (n >= PV2_LAYOUT_MAX_FUNCS) { fail(out, PV2_LAYOUT_OVERFLOW, 0, 0); return; }
        /* insertion sort by start */
        j = n;
        while (j > 0 && ws->funcs[j - 1].start > f.start) { ws->funcs[j] = ws->funcs[j - 1]; --j; }
        ws->funcs[j] = f;
        ++n;
    }
    /* A body nested inside another (SDK versions label statics differently,
     * e.g. StCdInterrupt2 inside 4.1+ CdRead2) merges into the outer body;
     * references to the inner entry then count as interior references.
     * Partial overlap is refused. */
    for (i = 1; i < n; ) {
        struct pv2_layout_func *prev = &ws->funcs[i - 1], *cur = &ws->funcs[i];
        if (cur->start >= prev->end) { ++i; continue; }
        if (cur->end <= prev->end || cur->start == prev->start) {
            if (cur->end > prev->end) { prev->end = cur->end; prev->hooked = 0; }
            if (cur->start == prev->start && cur->name != prev->name) prev->hooked = 0;
            for (j = i; j + 1u < n; ++j) ws->funcs[j] = ws->funcs[j + 1u];
            --n;
            continue;
        }
        fail(out, PV2_LAYOUT_OVERLAP, cur->name, cur->start); return;
    }
    out->func_count = n;

    /* 2. Reference scan. */
    for (i = 0; i < words; ++i) {
        uint32_t pc = image->base + 4u * i, w = load(image->bytes + 4u * i), op = w >> 26;
        int src = find_func(ws, n, pc), dst;
        unsigned rt = (w >> 16) & 31u;
        /* Raw literal words: exact KSEG0 RAM only. KSEG1 (0xa0...) and
         * mirror (0x802...-0x807...) words collide with common sb/lb
         * encodings and are only meaningful as code-built addresses.
         * Word-aligned only: libcd bodies hold instructions, not byte
         * data, and an unaligned word cannot be a code pointer (an odd
         * data constant such as 0x8005405d made CD_cw live in 20 EXEs). */
        uint32_t lit = (w >= 0x80000000u && w < 0x80200000u && !(w & 3u)) ? w : 0;
        unsigned lkind = PV2_REF_LITERAL;
        /* KUSEG image: a word 0x00010000-0x001fffff is also a common
         * instruction (SPECIAL with rs = 0: sll rd,rt,sa ...). Inside a libcd
         * body it is one (no literal pools in Psy-Q code); elsewhere it is a
         * KUSEG literal, judged like a deferred table literal even when it
         * points at a hooked function (see step 3). */
        if (kuseg_image && w >= 0x00010000u && w < 0x00200000u && !(w & 3u)) {
            lit = src < 0 ? 0x80000000u | w : 0;
            lkind = PV2_REF_KUSEG_LITERAL;
        }
        if (lit && (dst = find_func(ws, n, lit)) >= 0 && dst != src)
            if (!add_ref(ws, out, pc, lit, src, dst, lkind)) goto overflow;
        if (op == 2u || op == 3u) {
            uint32_t t = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
            /* Linked code jumps to exact KSEG0 RAM; a target in a mirror
             * (0x802...-0x807...) is data that decodes as J/JAL. */
            if (t < 0x80200000u && (dst = find_func(ws, n, kseg0(t))) >= 0 &&
                /* outside libcd, only a function's entry has a symbol: a
                 * J/JAL to an interior address there is data, too */
                (src >= 0 || kseg0(t) == ws->funcs[dst].start))
                if (!add_ref(ws, out, pc, kseg0(t), src, dst, op)) goto overflow;
        } else if (op == 4u || op == 5u || ((op == 6u || op == 7u) && rt == 0) ||
                   (op == 1u && (rt == 0 || rt == 1 || rt == 16 || rt == 17))) {
            uint32_t t = pc + 4u + ((uint32_t)(int32_t)(int16_t)(w & 0xffffu) << 2);
            /* A PC-relative branch never crosses object files (Psy-Q has no
             * external PC16 relocation): one from outside libcd into a libcd
             * function is data that decodes as a branch (graphics, tables). */
            if (src >= 0 && (dst = find_func(ws, n, kseg0(t))) >= 0)
                if (!add_ref(ws, out, pc, kseg0(t), src, dst, PV2_REF_BRANCH)) goto overflow;
        } else if (op == 15u && rt) {
            /* LUI rt, hi: follow consumers of rt until it is overwritten, a
             * jump's delay slot ends, or the window closes. */
            uint32_t k, hi = (w & 0xffffu) << 16, stop = 0;
            for (k = i + 1u; k < words && k <= i + 32u && !stop; ++k) {
                uint32_t v = load(image->bytes + 4u * k), vop = v >> 26;
                if (((v >> 21) & 31u) == rt &&
                    (vop == 8u || vop == 9u || vop == 13u || (vop >= 32u && vop <= 46u) ||
                     vop == 50u || vop == 58u)) {
                    uint32_t a = vop == 13u ? (hi | (v & 0xffffu))
                                            : hi + (uint32_t)(int32_t)(int16_t)(v & 0xffffu);
                    uint32_t ka = kseg0(a), phys = a & 0x1fffffffu;
                    /* Custom CD driver: CD controller (1F801800-3) or DMA3
                     * (1F8010B0-BF) addressed from code outside libcd. */
                    if (((phys >= 0x1f801800u && phys < 0x1f801804u) || (phys >= 0x1f8010b0u && phys < 0x1f8010c0u)) &&
                        find_func(ws, n, image->base + 4u * k) < 0) {
                        fail(out, PV2_LAYOUT_CUSTOM_CD, 0xffffffffu, image->base + 4u * k);
                        return;
                    }
                    if ((dst = find_func(ws, n, ka)) >= 0) {
                        int csrc = find_func(ws, n, image->base + 4u * k);
                        /* KUSEG image: a built value 0x00010000-0x001fffff is
                         * as likely a plain integer (Tomb Raider III: 0x7efe8
                         * in several versions, inside a different libcd body
                         * each). Outside libcd only an entry has a symbol, as
                         * for J/JAL above: an interior target is a number. */
                        if (kuseg_image && a < 0x00200000u && csrc < 0 && ka != ws->funcs[dst].start) {
                            /* not a reference */
                        } else if (!add_ref(ws, out, image->base + 4u * k, ka, csrc, dst, PV2_REF_ADDR))
                            goto overflow;
                    }
                }
                if (writes_reg(v, rt)) stop = 1;
                if (vop == 2u || (vop == 0 && ((v & 63u) == 8u))) {
                    if (k + 1u < words && writes_reg(load(image->bytes + 4u * (k + 1u)), rt)) stop = 1;
                    k += 1u;   /* include the delay slot, then stop */
                    stop = 1;
                }
            }
        }
    }

    for (i = 0; i < n; ++i) if (ws->funcs[i].keep) ws->funcs[i].live = 1;   /* stream library roots */
    /* 3. Liveness to a fixpoint. A literal pointer located outside libcd code
     * is deferred: it is ignored only if it belongs to a run of such
     * pointers ("table") whose every code-built reference comes from dead
     * libcd functions, and at least one such reference exists. */
    for (i = 0; i < out->ref_count; ++i) {
        struct pv2_layout_ref *r = &ws->refs[i];
        if ((r->kind == PV2_REF_LITERAL && r->src < 0 && !ws->funcs[r->dst].hooked) || r->kind == PV2_REF_KUSEG_LITERAL)
            r->deferred = 1;
    }
    do {
        changed = 0;
        for (i = 0; i < out->ref_count; ++i) {
            struct pv2_layout_ref *r = &ws->refs[i];
            struct pv2_layout_func *d = &ws->funcs[r->dst];
            if (r->src >= 0 && !ws->funcs[r->src].live) continue;
            if (d->hooked) continue;               /* judged after the fixpoint */
            if (r->deferred) continue;
            if (!d->live) { d->live = 1; changed = 1; }
        }
        if (!changed) {
            /* Re-examine deferred table literals against current liveness.
             * A table is a maximal run of adjacent deferred literal words;
             * tables are disjoint, and clearing one never changes another's
             * extent, so each is judged once per round. Up to TABLES tables
             * share one scan of the image for code-built references (the
             * scan is the cost: ~1 s per scan for a 1 MB EXE on the PS1). */
            enum { TABLES = 16 };
            uint32_t t_lo[TABLES], t_hi[TABLES], t_dead[TABLES], t_live[TABLES], nt, k, m;
            for (;;) {
                nt = 0;
                for (i = 0; i < out->ref_count && nt < TABLES; ++i) {
                    struct pv2_layout_ref *r = &ws->refs[i];
                    uint32_t lo, hi;
                    if (r->deferred != 1u) continue;   /* 2: judged this round */
                    lo = hi = r->pc;
                    for (k = 0; k < out->ref_count; ++k) {
                        if (!ws->refs[k].deferred) continue;
                        if (ws->refs[k].pc == lo - 4u) { lo -= 4u; k = (uint32_t)-1; }
                    }
                    for (k = 0; k < out->ref_count; ++k) {
                        if (!ws->refs[k].deferred) continue;
                        if (ws->refs[k].pc == hi + 4u) { hi += 4u; k = (uint32_t)-1; }
                    }
                    hi += 4u;
                    for (k = 0; k < out->ref_count; ++k)
                        if (ws->refs[k].deferred && ws->refs[k].pc >= lo && ws->refs[k].pc < hi) ws->refs[k].deferred = 2u;
                    t_lo[nt] = lo; t_hi[nt] = hi; t_dead[nt] = t_live[nt] = 0; ++nt;
                }
                if (!nt) break;
                /* code-built references to the tables from anywhere */
                for (k = 0; k + 1u < words; ++k) {
                    uint32_t w = load(image->bytes + 4u * k);
                    unsigned reg = (w >> 16) & 31u;
                    if ((w >> 26) != 15u || !reg) continue;
                    for (m = k + 1u; m < words && m <= k + 32u; ++m) {
                        uint32_t v = load(image->bytes + 4u * m), vop = v >> 26;
                        if (((v >> 21) & 31u) == reg &&
                            (vop == 8u || vop == 9u || vop == 13u || (vop >= 32u && vop <= 46u))) {
                            uint32_t a = kseg0(vop == 13u ? (((w & 0xffffu) << 16) | (v & 0xffffu))
                                                         : ((w & 0xffffu) << 16) +
                                                           (uint32_t)(int32_t)(int16_t)(v & 0xffffu));
                            for (j = 0; j < nt; ++j) {
                                if (a < t_lo[j] || a >= t_hi[j]) continue;
                                int s = find_func(ws, n, image->base + 4u * m);
                                if (s >= 0 && !ws->funcs[s].live) ++t_dead[j]; else ++t_live[j];
                                break;
                            }
                        }
                        /* switch idiom "lui r,hi; addu r,r,index; lw x,lo(r)":
                         * r stays the table base plus an index */
                        if (vop == 0 && (v & 63u) == 0x21u && ((v >> 11) & 31u) == reg &&
                            (((v >> 21) & 31u) == reg || ((v >> 16) & 31u) == reg))
                            continue;
                        if (writes_reg(v, reg)) break;
                    }
                }
                for (j = 0; j < nt; ++j) {
                    if (!(t_live[j] || !t_dead[j])) continue;
                    /* No visible user and only interior targets: data that
                     * happens to hold code addresses. An interior address is
                     * only a jump-table entry, and a jump table's owner
                     * builds the table address in code (seen above); only
                     * entries (function pointers) can be used invisibly. */
                    if (!t_live[j] && !t_dead[j]) {
                        int entry = 0;
                        for (k = 0; k < out->ref_count && !entry; ++k)
                            if (ws->refs[k].deferred && ws->refs[k].pc >= t_lo[j] && ws->refs[k].pc < t_hi[j] &&
                                ws->refs[k].to == ws->funcs[ws->refs[k].dst].start)
                                entry = 1;
                        if (!entry) continue;
                    }
                    /* Table may be used by live code (or its users are not
                     * visible): its targets stay reachable. */
                    for (k = 0; k < out->ref_count; ++k)
                        if (ws->refs[k].deferred && ws->refs[k].pc >= t_lo[j] && ws->refs[k].pc < t_hi[j])
                            ws->refs[k].deferred = 0;
                    changed = 1;
                }
            }
            for (i = 0; i < out->ref_count; ++i) if (ws->refs[i].deferred) ws->refs[i].deferred = 1u;
        }
    } while (changed);

    /* 4. Judge references to hooked functions and collect call sites. */
    for (i = 0; i < out->ref_count; ++i) {
        const struct pv2_layout_ref *r = &ws->refs[i];
        const struct pv2_layout_func *d = &ws->funcs[r->dst];
        if (r->src >= 0 && !ws->funcs[r->src].live) continue;
        if (!d->hooked) continue;
        if (r->deferred) continue;   /* KUSEG literal in a table proven dead / unused */
        if ((r->kind == PV2_REF_J || r->kind == PV2_REF_JAL) && r->to == d->start) {
            if (out->call_count >= PV2_LAYOUT_MAX_CALLS) goto overflow;
            out->calls[out->call_count].pc = r->pc;
            out->calls[out->call_count].name = d->name;
            out->calls[out->call_count].reserved = 0;
            ++out->call_count;
            continue;
        }
        /* An address of a hooked function's entry (function pointer, e.g. a
         * callback table): the launcher keeps every replaced function's
         * first 8 bytes as "j <hook>" (entry jumps), so such a pointer
         * reaches the replacement. Interior references still refuse. */
        if (r->to == d->start && r->kind != PV2_REF_J && r->kind != PV2_REF_JAL) continue;
        fail(out, PV2_LAYOUT_HOOKED_REFERENCE, d->name, r->pc);
        return;
    }
    /* Ignored deferred literals that still point at a table proven dead. */
    for (i = 0; i < out->ref_count; ++i)
        if (ws->refs[i].deferred) ++out->ignored_tables;

    /* 5. Live functions must be supported; a referenced hooked name that is
     * not unique cannot be hooked. */
    for (i = 0; i < n; ++i) {
        const struct pv2_layout_func *f = &ws->funcs[i];
        if (!f->live) continue;
        ++out->live_count;
        /* CdIntToPos / CdPosToInt (identified by signature) only convert
         * between an LBA and the caller's BCD position buffer: no libcd
         * state, no hardware. Linked twice (a second library's copy:
         * Tekken 3, Syphon Filter 2) they cannot be hooked by name, and need
         * not be: every copy stays as it is. */
        if (!f->hooked && detected->count[f->name] > 1 &&
            (f->name == PV2_LIBCD_CdIntToPos || f->name == PV2_LIBCD_CdPosToInt))
            continue;
        if (hooked_names[f->name] && detected->count[f->name] != 1) {
            fail(out, PV2_LAYOUT_AMBIGUOUS_HOOK, f->name, f->start); return;
        }
        if (f->keep ? touches_io(image, f) : !transparent(image, ws, n, f)) {
            fail(out, PV2_LAYOUT_LIVE_UNSUPPORTED, f->name, f->start);
            return;
        }
    }

    /* 5b. CD hardware pointer tables (literal 1F801800-3 / DMA3 1F8010B0-BF
     * words, any KSEG alias) may only be addressed by replaced libcd code.
     * A table addressed from anywhere else means an unrecognised CD driver
     * (e.g. an undetected libcd variant) that our hooks cannot serve. */
    /* Up to HW_TABLES ranges (in image order) share one scan of the image;
     * the first range with a bad reference reports its first one, as if each
     * range had its own scan (~50 such words per game: one scan each made
     * this step ~45 s of a 1 MB EXE's layout on the PS1). */
    {
        enum { HW_TABLES = 64 };
        uint32_t h_lo[HW_TABLES], h_hi[HW_TABLES], h_fail[HW_TABLES], nh, k, m, next = 0;
        while (next < words) {
            uint32_t span_lo = 0xffffffffu, span_hi = 0;
            nh = 0;
            for (i = next; i < words && nh < HW_TABLES; ++i) {
                uint32_t w = load(image->bytes + 4u * i), phys = w & 0x1fffffffu, lo, hi;
                if (!((w >> 29) == 4u || (w >> 29) == 5u || (w >> 29) == 0u)) continue;
                if (!((phys >= 0x1f801800u && phys < 0x1f801804u) || (phys >= 0x1f8010b0u && phys < 0x1f8010c0u))) continue;
                if (find_func(ws, n, image->base + 4u * i) >= 0) continue;   /* inside code we replace */
                lo = image->base + 4u * i;
                hi = lo + 4u;
                while (lo - image->base >= 4u) {   /* extend over neighbouring words: the table */
                    uint32_t v = load(image->bytes + (lo - 4u - image->base)) & 0x1fffffffu;
                    if (v < 0x1f801000u || v >= 0x1f802000u) break;
                    lo -= 4u;
                }
                h_lo[nh] = lo; h_hi[nh] = hi; h_fail[nh] = 0; ++nh;
                if (lo < span_lo) span_lo = lo;
                if (hi > span_hi) span_hi = hi;
            }
            next = i;
            if (!nh) break;
            for (k = 0; k + 1u < words; ++k) {
                uint32_t lw = load(image->bytes + 4u * k);
                unsigned reg = (lw >> 16) & 31u;
                if ((lw >> 26) != 15u || !reg) continue;
                for (m = k + 1u; m < words && m <= k + 32u; ++m) {
                    uint32_t v = load(image->bytes + 4u * m), vop = v >> 26;
                    if (((v >> 21) & 31u) == reg &&
                        (vop == 8u || vop == 9u || vop == 13u || (vop >= 32u && vop <= 46u))) {
                        uint32_t a = vop == 13u ? (((lw & 0xffffu) << 16) | (v & 0xffffu))
                                                : ((lw & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(v & 0xffffu);
                        /* Counts: forming an address into the table (it may be
                         * indexed), or a direct load/store of a CD / DMA3 entry.
                         * Shared register tables (libpress: DMA0-3, MDEC, DPCR)
                         * are read directly for their other entries. */
                        uint32_t ka = kseg0(a);
                        if (ka >= span_lo && ka < span_hi) {
                            uint32_t entry = load(image->bytes + (ka - image->base)) & 0x1fffffffu;
                            int src = -2;
                            if (!(vop == 8u || vop == 9u || vop == 13u || (entry >= 0x1f801800u && entry < 0x1f801804u) ||
                                  (entry >= 0x1f8010b0u && entry < 0x1f8010c0u)))
                                goto next_m;
                            for (j = 0; j < nh; ++j) {
                                if (ka < h_lo[j] || ka >= h_hi[j] || h_fail[j]) continue;
                                if (src == -2) src = find_func(ws, n, image->base + 4u * m);
                                /* the kept stream library selects / requests data on
                                 * the CD controller before each (hooked) dma_execute;
                                 * with no CD transfer those writes do nothing */
                                if (src < 0 || (ws->funcs[src].live && !ws->funcs[src].keep))
                                    h_fail[j] = image->base + 4u * m;
                            }
                        }
                    }
                next_m:
                    if (writes_reg(v, reg)) break;
                }
            }
            for (j = 0; j < nh; ++j)
                if (h_fail[j]) { fail(out, PV2_LAYOUT_CUSTOM_CD, 0xffffffffu, h_fail[j]); return; }
        }
    }

    /* 6. Largest contiguous dead range. */
    for (i = 0; i < n; ) {
        uint32_t start = ws->funcs[i].start, end = ws->funcs[i].end;
        if (ws->funcs[i].live) { ++i; continue; }
        j = i + 1u;
        while (j < n && !ws->funcs[j].live && ws->funcs[j].start == end) { end = ws->funcs[j].end; ++j; }
        out->dead_total += end - start; ++out->dead_ranges;
        if (out->range_count < PV2_LAYOUT_MAX_RANGES) {
            out->ranges[out->range_count].start = start; out->ranges[out->range_count].end = end;
            ++out->range_count;
        } else {
            uint32_t k, small = 0;
            for (k = 1; k < PV2_LAYOUT_MAX_RANGES; ++k)
                if (out->ranges[k].end - out->ranges[k].start < out->ranges[small].end - out->ranges[small].start)
                    small = k;
            if (end - start > out->ranges[small].end - out->ranges[small].start) {
                out->ranges[small].start = start; out->ranges[small].end = end;
            }
        }
        if (end - start > out->dead_end - out->dead_start) { out->dead_start = start; out->dead_end = end; }
        i = j;
    }
    out->status = PV2_LAYOUT_OK;
    return;
overflow:
    fail(out, PV2_LAYOUT_OVERFLOW, 0, 0);
}
