#include "libcd_detect.h"

/* Mirrors tools/libcd_scan.py scan_functions(); host tests require identical
 * results over the corpus. Algorithm:
 *  1. hits: every aligned address whose words match a function body under its
 *     per-word mask classes (20-bit anchor key lookup, then a 64-bit masked
 *     hash of the whole body: the tables hold no instruction words);
 *  2. placements: a hit of a body with >= ANCHOR_FIXED fixed words implies an
 *     object base for each object containing that body; the maximal run of
 *     consecutive object functions that all hit at base+offset is accepted;
 *  3. call rules: a remaining hit is accepted if each listed J/JAL lands on
 *     the unique accepted address of the named callee (iterated to fixpoint);
 *  4. each name resolves only if exactly one address was accepted for it. */

struct pv2_body {   /* 20 bytes: the launcher image is tight (loader.ld) */
    uint32_t hash1, hash2;
    uint16_t words, anchor, fixed, class_start, rule_start;
    uint8_t name, rule_count;
};
/* key: anchor_key(anchor word), 20 bits; body < 4096 (gen_libcd.py checks).
 * One word each: the launcher image is tight. */
struct pv2_anchor { uint32_t key : 20, body : 12; };
/* 4 bytes (bitfields): object < 256, byte offset < 16384, body < 1024;
 * families/gen_libcd.py checks the ranges. */
struct pv2_member { uint32_t object : 8, offset : 14, body : 10; };
struct pv2_range { uint16_t start, count; };
struct pv2_rule { uint16_t offset, callee; };

#include "families/libcd_tables.inc"
#include "families/libcd_names.inc"

static const uint32_t class_mask[4] = {0xffffffffu, 0xffff0000u, 0xff000000u, 0};

static uint32_t load(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static unsigned word_class(const struct pv2_body *b, unsigned i) {
    unsigned at = b->class_start + i;
    return (pv2_body_classes[at >> 2] >> ((at & 3u) * 2u)) & 3u;
}

/* Same hash as gen_libcd.py body_hash. Multiplications are 32-bit; the PS1
 * MULTU is used by the compiler (no 64-bit arithmetic). */
static int body_matches(const struct pv2_body *b, const uint8_t *p) {
    uint32_t h1 = 0x811c9dc5u, h2 = 0x9747b28cu;
    unsigned i, k;
    for (i = 0; i < b->words; ++i) {
        uint32_t m = load(p + 4u * i) & class_mask[word_class(b, i)];
        for (k = 0; k < 4; ++k) {
            h1 ^= (m >> (8u * k)) & 0xffu;
            h1 *= 0x01000193u;
        }
        h2 ^= m;
        h2 *= 0x5bd1e995u;
        h2 ^= h2 >> 15;
    }
    return h1 == b->hash1 && h2 == b->hash2;
}

static int find_hit(const struct pv2_libcd_workspace *ws, uint32_t n,
                    uint32_t address, uint16_t body) {
    /* Hits are appended in ascending address order; binary search the first
     * hit at address, then scan the (few) bodies at that address. */
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (ws->hits[mid].address < address) lo = mid + 1u; else hi = mid;
    }
    for (; lo < n && ws->hits[lo].address == address; ++lo)
        if (ws->hits[lo].body == body) return (int)lo;
    return -1;
}

static int resolved_other(const struct pv2_libcd_result *out, uint16_t name, uint32_t address) {
    for (uint16_t k = 0; k < PV2_LIBCD_NAMES; ++k)
        if (k != name && out->count[k] == 1 && out->address[k] == address) return 1;
    return 0;
}
/* Call rules of name at address a, over the hits there with that name:
 * 1 = some body's rules all hold, 0 = rules exist and none holds,
 * -1 = no rule can be checked (no ruled body, or a callee unresolved). */
static int rules_hold(const pv2_image *image, const struct pv2_libcd_workspace *ws, uint32_t n,
                      const struct pv2_libcd_result *out, uint16_t name, uint32_t a) {
    int result = -1;
    for (uint32_t i = 0; i < n; ++i) {
        const struct pv2_body *b = &pv2_bodies[ws->hits[i].body];
        uint32_t r, ok = 1, checkable = 1;
        if (ws->hits[i].address != a || b->name != name || !b->rule_count) continue;
        for (r = 0; r < b->rule_count; ++r) {
            const struct pv2_rule *rule = &pv2_rules[b->rule_start + r];
            uint32_t pc = a + rule->offset, w, target;
            w = load(image->bytes + (pc - image->base));
            target = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
            if (out->count[rule->callee] != 1) {
                /* callee not linked (4.6+ links single-function objects):
                 * a call to another uniquely resolved function contradicts */
                if (out->count[rule->callee] == 0 && (w >> 26 == 2u || w >> 26 == 3u) &&
                    resolved_other(out, rule->callee, target)) { ok = 0; continue; }
                checkable = 0; break;
            }
            if ((w >> 26 != 2u && w >> 26 != 3u) || target != out->address[rule->callee]) ok = 0;
        }
        if (!checkable) continue;
        if (ok) return 1;
        result = 0;
    }
    return result;
}
static int accept(struct pv2_libcd_workspace *ws, struct pv2_libcd_result *out,
                  uint16_t name, uint32_t address, uint16_t words) {
    uint32_t i;
    for (i = 0; i < out->accepted_count; ++i)
        if (ws->accepted[i].name == name && ws->accepted[i].address == address) {
            if (words < ws->accepted[i].words) ws->accepted[i].words = words;
            return 1;
        }
    if (out->accepted_count >= PV2_LIBCD_MAX_ACCEPTED) return 0;
    ws->accepted[out->accepted_count].name = name;
    ws->accepted[out->accepted_count].address = address;
    ws->accepted[out->accepted_count].words = words;
    ++out->accepted_count;
    return 1;
}

/* Accept the contiguous run of object members around hit i (every member
 * matched in full at its exact object offset) for each object holding its
 * body. Returns 1 if anything new was accepted, -1 on overflow. */
/* An opaque body (fixed == 0: a learned object's short function, stored as
 * name, offset and length only, families/libcd_learned.json) never hits; it
 * continues a run and is accepted only where real members of the same run
 * enclose it. */
static int opaque(uint16_t body) { return pv2_bodies[body].fixed == 0; }
static int present(const struct pv2_libcd_workspace *ws, uint32_t n, uint32_t base,
                   const struct pv2_member *p) {
    return opaque(p->body) || find_hit(ws, n, base + p->offset, p->body) >= 0;
}

static int place_runs(struct pv2_libcd_workspace *ws, struct pv2_libcd_result *out, uint32_t n, uint32_t i) {
    const struct pv2_range *br = &pv2_body_members[ws->hits[i].body];
    uint32_t j, k, before = out->accepted_count;
    int grew = 0;
    for (j = 0; j < br->count; ++j) {
        const struct pv2_member *m = &pv2_members[pv2_body_member_list[br->start + j]];
        const struct pv2_range *or_ = &pv2_object_members[m->object];
        uint32_t base = ws->hits[i].address - m->offset;
        uint32_t first = pv2_body_member_list[br->start + j] - or_->start, last = first;
        while (first > 0 && present(ws, n, base, &pv2_members[or_->start + first - 1u])) --first;
        while (last + 1u < or_->count && present(ws, n, base, &pv2_members[or_->start + last + 1u])) ++last;
        while (opaque(pv2_members[or_->start + first].body)) ++first;   /* enclosed only */
        while (opaque(pv2_members[or_->start + last].body)) --last;
        for (k = first; k <= last; ++k) {
            const struct pv2_member *p = &pv2_members[or_->start + k];
            if (!opaque(p->body)) {
                int h = find_hit(ws, n, base + p->offset, p->body);
                if (!ws->hits[h].accepted) grew = 1;
                ws->hits[h].accepted = 1;
            }
            if (!accept(ws, out, pv2_bodies[p->body].name, base + p->offset, pv2_bodies[p->body].words))
                return -1;
        }
    }
    return grew || out->accepted_count != before;
}

static void tally(const struct pv2_libcd_workspace *ws, struct pv2_libcd_result *out) {
    uint32_t i;
    for (i = 0; i < PV2_LIBCD_NAMES; ++i) { out->count[i] = 0; out->address[i] = 0; }
    for (i = 0; i < out->accepted_count; ++i) {
        uint16_t n = ws->accepted[i].name;
        if (out->count[n]++ == 0) out->address[n] = ws->accepted[i].address;
    }
    for (i = 0; i < PV2_LIBCD_NAMES; ++i) if (out->count[i] != 1) out->address[i] = 0;
}

/* Callback setters by variable (mirrored in tools/libcd_scan.py): the
 * setters (CdSyncCallback, CdReadyCallback, CdReadCallback) are twins that
 * differ only in their variable, so placement and call rules often cannot
 * tell them apart (Psy-Q 4.6/4.7 single-function objects; Gran Turismo 2,
 * where none of the three resolves). CdInit stores the default sync, ready
 * and read callbacks in that order, which names each variable. A setter name
 * that is already resolved must write its CdInit variable (else nothing
 * changes: fail closed); an unresolved name takes the one setter hit that
 * writes its variable, and other labels of that name are dropped. */
static uint32_t word_at(const pv2_image *im, uint32_t a, int *ok) {
    if (a < im->base || a - im->base > im->size - 4u) { *ok = 0; return 0; }
    return load(im->bytes + (a - im->base));
}
static uint32_t setter_var(const pv2_image *im, uint32_t a) {
    int ok = 1;
    uint32_t w[5];
    for (unsigned i = 0; i < 5; ++i) w[i] = word_at(im, a + 4u * i, &ok);
    if (!ok || w[0] >> 16 != 0x3c02u || w[1] >> 16 != 0x8c42u || w[2] >> 16 != 0x3c01u ||
        w[3] != 0x03e00008u || w[4] >> 16 != 0xac24u) return 0;
    if ((w[0] & 0xffffu) != (w[2] & 0xffffu) || (w[1] & 0xffffu) != (w[4] & 0xffffu)) return 0;
    return ((w[0] & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(w[1] & 0xffffu);
}
static void callbacks_by_cdinit(const pv2_image *im, struct pv2_libcd_workspace *ws, uint32_t n,
                                struct pv2_libcd_result *out) {
    static const uint16_t names[3] = {PV2_LIBCD_CdSyncCallback, PV2_LIBCD_CdReadyCallback, PV2_LIBCD_CdReadCallback};
    uint32_t stores[3], count = 0, init, size = 0, i, o, k;
    uint32_t pick[3] = {0, 0, 0};
    tally(ws, out);
    if (out->count[PV2_LIBCD_CdInit] != 1) return;
    init = out->address[PV2_LIBCD_CdInit];
    for (i = 0; i < n; ++i)
        if (ws->hits[i].address == init && pv2_bodies[ws->hits[i].body].name == PV2_LIBCD_CdInit) {
            uint32_t s = 4u * pv2_bodies[ws->hits[i].body].words;
            if (!size || s < size) size = s;
        }
    for (o = 0; o < size && count < 3; o += 4u) {
        int ok = 1;
        uint32_t w = word_at(im, init + o, &ok);
        if (!ok || w >> 26 != 0x2bu || ((w >> 21) & 31u) != 1u || ((w >> 16) & 31u) == 0) continue;
        for (uint32_t back = 4u; back <= 12u; back += 4u) {
            uint32_t v = word_at(im, init + o - back, &ok);
            if (ok && v >> 16 == 0x3c01u) {
                stores[count++] = ((v & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(w & 0xffffu);
                break;
            }
            ok = 1;
        }
    }
    if (count != 3 || stores[0] == stores[1] || stores[1] == stores[2] || stores[0] == stores[2]) return;
    for (k = 0; k < 3; ++k) {
        if (out->count[names[k]] == 1) {
            if (setter_var(im, out->address[names[k]]) != stores[k]) return;   /* contradiction */
            continue;
        }
        for (i = 0; i < n; ++i) {
            const struct pv2_body *b = &pv2_bodies[ws->hits[i].body];
            if (b->name != names[k] || setter_var(im, ws->hits[i].address) != stores[k]) continue;
            if (pick[k] && pick[k] != ws->hits[i].address) return;            /* not unique */
            pick[k] = ws->hits[i].address;
        }
    }
    for (k = 0; k < 3; ++k) {
        if (!pick[k]) continue;
        for (i = 0; i < out->accepted_count; ++i)
            if (ws->accepted[i].name == names[k] && ws->accepted[i].address != pick[k]) {
                ws->accepted[i] = ws->accepted[--out->accepted_count];
                --i;
            }
        for (i = 0; i < n; ++i)
            if (ws->hits[i].address == pick[k] && pv2_bodies[ws->hits[i].body].name == names[k]) {
                if (!accept(ws, out, names[k], pick[k], pv2_bodies[ws->hits[i].body].words)) return;
                break;
            }
    }
    tally(ws, out);
}

/* CdStatus by its variable. Psy-Q 4.6/4.7 split SYS.OBJ into one object per
 * function: CdStatus, CdMode and CdLastCom are then identical 4-word
 * accessors ("lui v0,hi; lbu v0,lo(v0); jr ra; nop") with no neighbours to
 * place them, so none resolves (NHL Championship 2000 polls CdStatus for the
 * motor bit after every CdRead). CdControl, CdControlF and CdControlB each
 * read CD_status, their only lbu of a global: when every resolved one of them
 * reads the same single variable, the one accessor hit reading it is
 * CdStatus. Anything else changes nothing (fail closed). */
static uint32_t accessor_var(const pv2_image *im, uint32_t a) {
    int ok = 1;
    uint32_t w0 = word_at(im, a, &ok), w1 = word_at(im, a + 4u, &ok);
    if (!ok || w0 >> 16 != 0x3c02u || w1 >> 16 != 0x9042u || word_at(im, a + 8u, &ok) != 0x03e00008u ||
        word_at(im, a + 12u, &ok) != 0 || !ok) return 0;
    return ((w0 & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(w1 & 0xffffu);
}
/* The single global a body reads with lbu (lui base within 8 words before);
 * 0 if none, 1 if several. */
static uint32_t body_lbu_var(const pv2_image *im, const struct pv2_libcd_workspace *ws, uint32_t n,
                             uint16_t name, uint32_t start) {
    uint32_t size = 0, var = 0, i, o, back;
    for (i = 0; i < n; ++i)
        if (ws->hits[i].address == start && pv2_bodies[ws->hits[i].body].name == name) {
            uint32_t sz = 4u * pv2_bodies[ws->hits[i].body].words;
            if (!size || sz < size) size = sz;
        }
    for (o = 0; o < size; o += 4u) {
        int ok = 1;
        uint32_t w = word_at(im, start + o, &ok), base = (w >> 21) & 31u;
        if (!ok || w >> 26 != 0x24u || !base || base == 29u) continue;
        for (back = 4u; back <= 32u && back <= o; back += 4u) {
            uint32_t v = word_at(im, start + o - back, &ok);
            if (ok && v >> 16 == (0x3c00u | base)) {
                uint32_t a = ((v & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(w & 0xffffu);
                if (var && var != a) return 1;
                var = a;
                break;
            }
        }
    }
    return var;
}
static void status_by_control(const pv2_image *im, struct pv2_libcd_workspace *ws, uint32_t n,
                              struct pv2_libcd_result *out) {
    static const uint16_t controls[3] = {PV2_LIBCD_CdControl, PV2_LIBCD_CdControlF, PV2_LIBCD_CdControlB};
    uint32_t var = 0, pick = 0, words = 0, i, k;
    tally(ws, out);
    if (out->count[PV2_LIBCD_CdStatus] == 1) return;
    for (k = 0; k < 3; ++k) {
        uint32_t v;
        if (out->count[controls[k]] != 1) continue;
        v = body_lbu_var(im, ws, n, controls[k], out->address[controls[k]]);
        if (v <= 1u || (var && v != var)) return;
        var = v;
    }
    if (!var) return;
    for (i = 0; i < n; ++i) {
        if (pv2_bodies[ws->hits[i].body].name != PV2_LIBCD_CdStatus || accessor_var(im, ws->hits[i].address) != var)
            continue;
        if (pick && pick != ws->hits[i].address) return;   /* not unique */
        pick = ws->hits[i].address; words = pv2_bodies[ws->hits[i].body].words;
    }
    if (!pick) return;
    /* A placement run labels these twins by position. Psy-Q 4.6/4.7 links
     * only the accessors it uses, in SYS.OBJ order, so a run of the 4.1-4.4
     * SYS.OBJ layout that lacks CdStatus labels CdStatus as CdMode (Soul
     * Reaver). Contradicted here, every positional CdMode / CdLastCom label
     * on an accessor is unproven: drop them all (unresolved, not hooked). */
    for (i = 0; i < out->accepted_count; ++i)
        if (ws->accepted[i].address == pick && ws->accepted[i].name != PV2_LIBCD_CdStatus) {
            for (k = 0; k < out->accepted_count; ++k)
                if ((ws->accepted[k].name == PV2_LIBCD_CdMode || ws->accepted[k].name == PV2_LIBCD_CdLastCom) &&
                    accessor_var(im, ws->accepted[k].address)) {
                    ws->accepted[k] = ws->accepted[--out->accepted_count];
                    --k;
                }
            break;
        }
    for (i = 0; i < out->accepted_count; ++i)
        if (ws->accepted[i].name == PV2_LIBCD_CdStatus && ws->accepted[i].address != pick) {
            ws->accepted[i] = ws->accepted[--out->accepted_count];
            --i;
        }
    accept(ws, out, PV2_LIBCD_CdStatus, pick, (uint16_t)words);
    tally(ws, out);
}

/* Step 3: accept a remaining hit when every J/JAL listed in its call rules
 * lands on the unique accepted address of the named callee, to a fixpoint.
 * Returns -1 on overflow. */
static int call_rules(const pv2_image *image, struct pv2_libcd_workspace *ws, uint32_t n,
                      struct pv2_libcd_result *out) {
    uint32_t i;
    int changed;
    do {
        changed = 0;
        tally(ws, out);
        for (i = 0; i < n; ++i) {
            const struct pv2_body *b = &pv2_bodies[ws->hits[i].body];
            uint32_t r, ok = b->rule_count != 0;
            if (ws->hits[i].accepted || !ok) continue;
            for (r = 0; r < b->rule_count && ok; ++r) {
                const struct pv2_rule *rule = &pv2_rules[b->rule_start + r];
                uint32_t pc = ws->hits[i].address + rule->offset;
                uint32_t w = load(image->bytes + (pc - image->base));
                uint32_t target = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
                ok = (w >> 26 == 2u || w >> 26 == 3u) && out->count[rule->callee] == 1 &&
                     out->address[rule->callee] == target;
            }
            if (ok) {
                ws->hits[i].accepted = 1;
                if (!accept(ws, out, b->name, ws->hits[i].address, b->words)) {
                    return -1;
                }
                /* A body confirmed by its calls and found in only one
                 * object places its object neighbours like an anchor (Psy-Q
                 * 4.1-4.7 EVENT.OBJ: CdInit and its default callbacks, all
                 * below the anchor size). Bodies shared by several objects
                 * (the identical callback setters) would label twins by
                 * position. */
                if (pv2_body_members[ws->hits[i].body].count == 1 && place_runs(ws, out, n, i) < 0) {
                    return -1;
                }
                changed = 1;
            }
        }
    } while (changed);
    return 0;
}

/* Step 3d: an opaque member at either end of a learned object cannot be
 * enclosed. It is accepted where its object neighbour is accepted at the
 * matching offset and every call rule of the opaque body holds (its JALs land
 * on the uniquely resolved callees): e.g. a CdReset whose one call is CD_init. */
static int opaque_edges(const pv2_image *image, struct pv2_libcd_workspace *ws, uint32_t n,
                        struct pv2_libcd_result *out) {
    uint32_t o, e, i, r;
    tally(ws, out);
    for (o = 0; o < PV2_LIBCD_OBJECTS; ++o) {
        const struct pv2_range *or_ = &pv2_object_members[o];
        if (or_->count < 2) continue;
        for (e = 0; e < 2; ++e) {
            const struct pv2_member *m = &pv2_members[or_->start + (e ? or_->count - 1u : 0u)];
            const struct pv2_member *nb = &pv2_members[or_->start + (e ? or_->count - 2u : 1u)];
            const struct pv2_body *b = &pv2_bodies[m->body];
            if (!opaque(m->body) || !b->rule_count || opaque(nb->body)) continue;
            for (i = 0; i < n; ++i) {
                uint32_t base, a, ok = 1, k;
                if (ws->hits[i].body != nb->body || !ws->hits[i].accepted) continue;
                base = ws->hits[i].address - nb->offset;
                a = base + m->offset;
                for (k = 0, ok = 0; k < out->accepted_count; ++k)   /* neighbour placed under its name */
                    if (ws->accepted[k].address == ws->hits[i].address &&
                        ws->accepted[k].name == pv2_bodies[nb->body].name) ok = 1;
                if (!ok || a < image->base || a - image->base > image->size - 4u * b->words) continue;
                for (r = 0; r < b->rule_count && ok; ++r) {
                    const struct pv2_rule *rule = &pv2_rules[b->rule_start + r];
                    uint32_t pc = a + rule->offset, w = load(image->bytes + (pc - image->base));
                    uint32_t target = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
                    ok = (w >> 26 == 2u || w >> 26 == 3u) && out->count[rule->callee] == 1 &&
                         out->address[rule->callee] == target;
                }
                if (ok && !accept(ws, out, b->name, a, b->words)) return -1;
            }
        }
    }
    return 0;
}

/* 20-bit anchor key, identical to families/gen_libcd.py anchor_key(). */
static uint32_t anchor_key(uint32_t w) { return (w * 0x9E3779B1u) >> 12; }
/* One bit per hash bucket of the anchor keys, built on first use: a key
 * whose bit is clear is no anchor, so the binary search over the anchor
 * table is skipped for nearly every word of the image (it was most of the
 * detection time, ~10 s for a 1 MB EXE on the PS1). Speed only. */
#define ANCHOR_BITS 4096u
static uint32_t anchor_filter[ANCHOR_BITS / 32u];
static int anchor_filter_ready;
static unsigned anchor_bucket(uint32_t k) { return k & (ANCHOR_BITS - 1u); }

void pv2_libcd_detect(const pv2_image *image, struct pv2_libcd_workspace *ws,
                      struct pv2_libcd_result *out) {
    size_t offset;
    uint32_t n = 0, i, j;
    if (!out) return;
    out->status = PV2_LIBCD_BAD_ARGUMENT;
    out->hit_count = out->accepted_count = 0;
    for (i = 0; i < PV2_LIBCD_NAMES; ++i) { out->count[i] = 0; out->address[i] = 0; }
    if (!image || !ws || (!image->bytes && image->size) || (image->base & 3u) ||
        (image->size & 3u) || image->size > UINT32_MAX - image->base)
        return;

    /* 1. Hits, in ascending address order. */
    if (!anchor_filter_ready) {
        for (i = 0; i < PV2_LIBCD_ANCHORS; ++i) {
            unsigned b = anchor_bucket(pv2_anchors[i].key);
            anchor_filter[b >> 5] |= 1u << (b & 31u);
        }
        anchor_filter_ready = 1;
    }
    for (offset = 0; offset + 4u <= image->size; offset += 4u) {
        uint32_t w = anchor_key(load(image->bytes + offset));
        uint32_t lo = 0, hi = PV2_LIBCD_ANCHORS, b = anchor_bucket(w);
        if (!(anchor_filter[b >> 5] & (1u << (b & 31u)))) continue;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2u;
            if (pv2_anchors[mid].key < w) lo = mid + 1u; else hi = mid;
        }
        for (; lo < PV2_LIBCD_ANCHORS && pv2_anchors[lo].key == w; ++lo) {
            uint16_t bi = pv2_anchors[lo].body;
            const struct pv2_body *b = &pv2_bodies[bi];
            size_t start;
            if (offset < 4u * b->anchor) continue;
            start = offset - 4u * b->anchor;
            if (image->size - start < 4u * b->words) continue;
            if (!body_matches(b, image->bytes + start)) continue;
            if (n >= PV2_LIBCD_MAX_HITS) { out->status = PV2_LIBCD_HIT_OVERFLOW; return; }
            ws->hits[n].address = image->base + (uint32_t)start;
            ws->hits[n].body = bi;
            ws->hits[n].accepted = 0;
            ++n;
        }
    }
    /* Anchors at different offsets can append out of order; insertion sort
     * (n is bounded and nearly sorted). */
    for (i = 1; i < n; ++i) {
        struct pv2_libcd_hit h = ws->hits[i];
        j = i;
        while (j > 0 && (ws->hits[j - 1].address > h.address ||
                         (ws->hits[j - 1].address == h.address && ws->hits[j - 1].body > h.body))) {
            ws->hits[j] = ws->hits[j - 1];
            --j;
        }
        ws->hits[j] = h;
    }
    out->hit_count = n;

    /* 2. Placements anchored by large functions; accept contiguous runs. */
    for (i = 0; i < n; ++i) {
        if (pv2_bodies[ws->hits[i].body].fixed < PV2_LIBCD_ANCHOR_FIXED) continue;
        if (place_runs(ws, out, n, i) < 0) { out->status = PV2_LIBCD_ACCEPT_OVERFLOW; return; }
    }
    /* A hit whose (name, address) was accepted through another body counts. */
    for (i = 0; i < n; ++i)
        for (j = 0; j < out->accepted_count && !ws->hits[i].accepted; ++j)
            if (ws->accepted[j].address == ws->hits[i].address &&
                ws->accepted[j].name == pv2_bodies[ws->hits[i].body].name)
                ws->hits[i].accepted = 1;

    /* 3. Call rules to a fixpoint. */
    if (call_rules(image, ws, n, out) < 0) { out->status = PV2_LIBCD_ACCEPT_OVERFLOW; return; }

    /* 3b. Twins: identical bodies under different names (CdGetSector /
     * CdGetSector2) differ only in their call targets, so a placement run
     * (step 2) can label a twin by position. If an accepted (name, address)
     * contradicts its call rules while the same address is also accepted
     * under another name whose rules hold, drop the contradicted label. */
    tally(ws, out);
    for (i = 0; i < out->accepted_count; ++i) {
        uint32_t a = ws->accepted[i].address, k, other = 0;
        int rules_here = rules_hold(image, ws, n, out, ws->accepted[i].name, a);
        if (rules_here != 0) continue;           /* holds, or no checkable rule */
        for (k = 0; k < out->accepted_count && !other; ++k)
            if (k != i && ws->accepted[k].address == a && ws->accepted[k].name != ws->accepted[i].name &&
                rules_hold(image, ws, n, out, ws->accepted[k].name, a) == 1)
                other = 1;
        if (!other) continue;
        ws->accepted[i] = ws->accepted[--out->accepted_count];
        --i;
    }

    callbacks_by_cdinit(image, ws, n, out);
    status_by_control(image, ws, n, out);
    /* 3c. The callback setters and CdStatus are resolved only now, so rules
     * naming them could not hold in step 3 (Psy-Q 4.1-4.7 StUnSetRing: its
     * one rule calls CdReadyCallback, a twin of the other two setters until
     * callbacks_by_cdinit names it). Run the rules once more. */
    if (call_rules(image, ws, n, out) < 0) { out->status = PV2_LIBCD_ACCEPT_OVERFLOW; return; }
    if (opaque_edges(image, ws, n, out) < 0) { out->status = PV2_LIBCD_ACCEPT_OVERFLOW; return; }

    /* 4. Conflict check: an accepted function whose rule callee resolved
     * uniquely elsewhere contradicts the labelling. Both names become
     * conflicted (count = UINT32_MAX), i.e. unresolved. */
    tally(ws, out);
    {
        static uint8_t conflicted[PV2_LIBCD_NAMES];
        for (i = 0; i < PV2_LIBCD_NAMES; ++i) conflicted[i] = 0;
        for (i = 0; i < n; ++i) {
            const struct pv2_body *b = &pv2_bodies[ws->hits[i].body];
            uint32_t r, a = ws->hits[i].address, accepted_here = 0;
            if (!b->rule_count) continue;
            for (j = 0; j < out->accepted_count; ++j)
                if (ws->accepted[j].name == b->name && ws->accepted[j].address == a)
                    accepted_here = 1;
            if (!accepted_here) continue;
            for (r = 0; r < b->rule_count; ++r) {
                const struct pv2_rule *rule = &pv2_rules[b->rule_start + r];
                uint32_t pc = a + rule->offset, w, target;
                if (out->count[rule->callee] != 1) continue;
                w = load(image->bytes + (pc - image->base));
                target = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
                if ((w >> 26 != 2u && w >> 26 != 3u) || target != out->address[rule->callee]) {
                    conflicted[b->name] = 1;
                    conflicted[rule->callee] = 1;
                }
            }
        }
        for (i = 0; i < PV2_LIBCD_NAMES; ++i)
            if (conflicted[i]) { out->count[i] = 0xffffffffu; out->address[i] = 0; }
    }
    out->status = PV2_LIBCD_OK;
}

#ifdef PV2_LIBCD_BODY_KEYS
int pv2_libcd_body_key(const struct pv2_libcd_workspace *ws,
                       const struct pv2_libcd_result *result, uint32_t hit,
                       uint16_t *name, uint32_t *hash1, uint32_t *hash2,
                       uint16_t *words) {
    const struct pv2_body *body;
    uint32_t i;
    if (!ws || !result || result->status != PV2_LIBCD_OK || hit >= result->hit_count ||
        !name || !hash1 || !hash2 || !words) return 0;
    body = &pv2_bodies[ws->hits[hit].body];
    for (i = 0; i < result->accepted_count; ++i)
        if (ws->accepted[i].name == body->name &&
            ws->accepted[i].address == ws->hits[hit].address) {
            *name = body->name; *hash1 = body->hash1; *hash2 = body->hash2;
            *words = body->words;
            return 1;
        }
    return 0;
}
#endif
