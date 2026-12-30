#include "libcd_detect.h"
#include "load_word.h"

/* The same as scan_functions() in tools/libcd_scan.py; the tests compare both over the corpus.
 *
 *   1. hits: every aligned address whose words match a function body under its masks (a lookup by a 20-bit key,
 *      then a 64-bit masked hash of the whole body: the tables hold no instruction words);
 *   2. placements: a hit of a body with >= ANCHOR_FIXED fixed words gives the place of each object file with that
 *      body; the longest run of consecutive functions that all hit at their places is accepted;
 *   3. call rules: another hit is accepted if each listed J/JAL lands on the only accepted address of the named
 *      callee, again and again until nothing changes;
 *   4. a name counts only if exactly one address was accepted for it. */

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
struct pv2_rule { uint16_t offset, callee; };

#include "families/libcd_tables.inc"
#include "families/libcd_names.inc"

static const uint32_t class_mask[4] = {0xffffffffu, 0xffff0000u, 0xff000000u, 0};


static unsigned word_class(const struct pv2_body *b, unsigned i) {
    unsigned at = b->class_start + i;
    return (pv2_body_classes[at >> 2] >> ((at & 3u) * 2u)) & 3u;
}

/* Same hashes as body_hash in gen_libcd.py, with 32-bit multiplications (the PS1 has MULTU). hash1 takes four of them
 * per word, so it is computed only for a body whose hash2 fits. */
static uint32_t __attribute__((noinline)) body_hash2(const struct pv2_body *b, const uint8_t *p) {
    const uint8_t *classes = pv2_body_classes + b->class_start / 4u, *end = p + 4u * b->words;
    uint32_t h = 0x9747b28cu, shift = (b->class_start & 3u) * 2u, four = *classes;
    for (; p < end; p += 4) {
        h ^= load(p) & class_mask[(four >> shift) & 3u];
        h *= 0x5bd1e995u;
        h ^= h >> 15;
        if ((shift += 2u) == 8u) { shift = 0; four = *++classes; }
    }
    return h;
}
static uint32_t body_hash1(const struct pv2_body *b, const uint8_t *p) {
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < b->words; ++i) {
        uint32_t m = load(p + 4u * i) & class_mask[word_class(b, i)];
        for (unsigned k = 0; k < 4; ++k) {
            h ^= (m >> (8u * k)) & 0xffu;
            h *= 0x01000193u;
        }
    }
    return h;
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
            w = load(image_at(image, pc));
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
static int __attribute__((noinline)) accept(struct pv2_libcd_workspace *ws, struct pv2_libcd_result *out,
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

/* Accepts the run of object members around hit i (every member matched in full at its exact offset) for each object
 * with its body. Returns 1 if anything new was accepted, -1 on overflow. */
/* An opaque body (fixed == 0): a short function of a learned object, known by name, offset and length only
 * (families/libcd_learned.json). It never hits. It continues a run and is accepted only where real members of that
 * run enclose it. */
static int opaque(uint16_t body) { return pv2_bodies[body].fixed == 0; }
static int present(const struct pv2_libcd_workspace *ws, uint32_t n, uint32_t base,
                   const struct pv2_member *p) {
    return opaque(p->body) || find_hit(ws, n, base + p->offset, p->body) >= 0;
}

static int place_runs(struct pv2_libcd_workspace *ws, struct pv2_libcd_result *out, uint32_t n, uint32_t i) {
    const uint16_t *of = &pv2_body_first[ws->hits[i].body];
    uint32_t j, k, before = out->accepted_count;
    int grew = 0;
    for (j = of[0]; j < of[1]; ++j) {
        const uint32_t at = pv2_body_member_list[j];
        const struct pv2_member *m = &pv2_members[at];
        const uint16_t *object = &pv2_object_first[m->object];
        uint32_t base = ws->hits[i].address - m->offset, first = at, last = at;
        while (first > object[0] && present(ws, n, base, &pv2_members[first - 1u])) --first;
        while (last + 1u < object[1] && present(ws, n, base, &pv2_members[last + 1u])) ++last;
        while (opaque(pv2_members[first].body)) ++first;   /* enclosed only */
        while (opaque(pv2_members[last].body)) --last;
        for (k = first; k <= last; ++k) {
            const struct pv2_member *p = &pv2_members[k];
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

static void __attribute__((noinline)) tally(const struct pv2_libcd_workspace *ws, struct pv2_libcd_result *out) {
    uint32_t i;
    for (i = 0; i < PV2_LIBCD_NAMES; ++i) { out->count[i] = 0; out->address[i] = 0; }
    for (i = 0; i < out->accepted_count; ++i) {
        uint16_t n = ws->accepted[i].name;
        if (out->count[n]++ == 0) out->address[n] = ws->accepted[i].address;
    }
    for (i = 0; i < PV2_LIBCD_NAMES; ++i) if (out->count[i] != 1) out->address[i] = 0;
}

/* Callback setters by variable (as in tools/libcd_scan.py). CdSyncCallback, CdReadyCallback and CdReadCallback differ
 * only in their variable, so placement and call rules often cannot tell them apart (Gran Turismo 2). CdInit stores
 * the default sync, ready and read callbacks in that order, or calls the setters with them, which names each variable.
 *
 * A setter's name that is resolved must write its variable; if not, a placement named a twin that merely follows, and
 * the label is dropped (Test Drive 6). A name that is not resolved takes the one setter that writes its variable, and
 * other labels of that name are dropped. */
static uint32_t __attribute__((noinline)) word_at(const pv2_image *im, uint32_t a, int *ok) {
    if (a < im->base || a - im->base > im->size - 4u) { *ok = 0; return 0; }
    return load(image_at(im, a));
}
static uint32_t setter_var(const pv2_image *im, uint32_t a) {
    int ok = 1;
    uint32_t w[5];
    for (unsigned i = 0; i < 5; ++i) w[i] = word_at(im, a + 4u * i, &ok);
    const int behind = w[3] == 0x03e00008u;   /* the store behind the return, or before it */
    const uint32_t store = w[3 + behind];
    if (!ok || w[0] >> 16 != 0x3c02u || w[1] >> 16 != 0x8c42u || w[2] >> 16 != 0x3c01u ||
        w[4 - behind] != 0x03e00008u || store >> 16 != 0xac24u) return 0;
    if ((w[0] & 0xffffu) != (w[2] & 0xffffu) || (w[1] & 0xffffu) != (store & 0xffffu)) return 0;
    return ((w[0] & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(w[1] & 0xffffu);
}
static void callbacks_by_cdinit(const pv2_image *im, struct pv2_libcd_workspace *ws, uint32_t n,
                                struct pv2_libcd_result *out) {
    static const uint16_t names[3] = {PV2_LIBCD_CdSyncCallback, PV2_LIBCD_CdReadyCallback, PV2_LIBCD_CdReadCallback};
    uint32_t stores[3], count = 0, init, size = 0, i, o, k;
    uint32_t pick[3] = {0, 0, 0};
    uint8_t wrong[3] = {0, 0, 0};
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
        const uint32_t var = ok && w >> 26 == 3u ? setter_var(im, (init & 0xf0000000u) | (w & 0x03ffffffu) << 2) : 0;
        if (var) stores[count++] = var;   /* Destruction Derby Raw */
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
            if (setter_var(im, out->address[names[k]]) == stores[k]) { pick[k] = out->address[names[k]]; continue; }
            wrong[k] = 1;
        }
        for (i = 0; i < n; ++i) {
            const struct pv2_body *b = &pv2_bodies[ws->hits[i].body];
            if (b->name != names[k] || setter_var(im, ws->hits[i].address) != stores[k]) continue;
            if (pick[k] && pick[k] != ws->hits[i].address) return;            /* not unique */
            pick[k] = ws->hits[i].address;
        }
    }
    for (k = 0; k < 3; ++k) {
        if (!pick[k] && !wrong[k]) continue;
        for (i = 0; i < out->accepted_count; ++i)
            if (ws->accepted[i].address != pick[k] ? ws->accepted[i].name == names[k]
                                                  : ws->accepted[i].name == PV2_LIBCD_CdSetDebug) {   /* the same words, too */
                ws->accepted[i] = ws->accepted[--out->accepted_count];
                --i;
            }
        for (i = 0; i < n && pick[k]; ++i)
            if (ws->hits[i].address == pick[k] && pv2_bodies[ws->hits[i].body].name == names[k]) {
                if (!accept(ws, out, names[k], pick[k], pv2_bodies[ws->hits[i].body].words)) return;
                break;
            }
    }
    tally(ws, out);
}

/* CdStatus by its variable. In Psy-Q 4.6/4.7 every function has an object of its own: CdStatus, CdMode and CdLastCom
 * are the same four words ("lui v0,hi; lbu v0,lo(v0); jr ra; nop") with no neighbours to place them (NHL Championship
 * 2000). CdControl, CdControlF and CdControlB each read CD_status, their only lbu of a global: if all that are
 * resolved read the same single variable, the one accessor that reads it is CdStatus. Otherwise nothing changes. */
static uint32_t __attribute__((noinline)) accessor_var(const pv2_image *im, uint32_t a) {
    int ok = 1;
    const uint32_t w0 = word_at(im, a, &ok), w1 = word_at(im, a + 4u, &ok), w2 = word_at(im, a + 8u, &ok);
    uint32_t low = w1;
    if (w1 == 0x03e00008u && w2 >> 16 == 0x2442u) low = w2;   /* its address: "lui v0,hi; jr ra; addiu v0,v0,lo" */
    else if (w1 >> 16 != 0x9042u || w2 != 0x03e00008u || word_at(im, a + 12u, &ok)) return 0;
    return ok && w0 >> 16 == 0x3c02u ? ((w0 & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(low & 0xffffu) : 0;
}
/* The single global that the only accepted function of a name reads with lbu (op 0x24) or writes with sb from s0-s7
 * (op 0x28), its lui within 8 words before; 0 if none, 1 if several. */
static uint32_t __attribute__((noinline)) body_var(const pv2_image *im, const struct pv2_libcd_workspace *ws,
                                                   uint32_t n, const struct pv2_libcd_result *out, uint16_t name,
                                                   uint32_t op) {
    const uint32_t start = out->address[name];
    uint32_t size = 0, var = 0, i, o, back;
    if (out->count[name] != 1) return 0;
    for (i = 0; i < n; ++i)
        if (ws->hits[i].address == start && pv2_bodies[ws->hits[i].body].name == name) {
            uint32_t sz = 4u * pv2_bodies[ws->hits[i].body].words;
            if (!size || sz < size) size = sz;
        }
    for (o = 0; o < size; o += 4u) {
        int ok = 1;
        const uint32_t w = word_at(im, start + o, &ok), base = (w >> 21) & 31u;
        if (w >> 26 != op || !base || base == 29u || (op == 0x28u && ((w >> 16) & 0x18u) != 0x10u)) continue;
        for (back = 4u; back <= 32u && back <= o; back += 4u) {
            const uint32_t v = word_at(im, start + o - back, &ok);
            if (((v >> 16) & 31u) != base && (v >> 26 || ((v >> 11) & 31u) != base)) continue;
            if (v >> 16 == (0x3c00u | base)) {                 /* else a pointer, not a variable */
                const uint32_t a = ((v & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(w & 0xffffu);
                if (var && var != a) return 1;
                var = a;
            }
            break;
        }
    }
    return var;
}
/* The one hit of a name whose variable (accessor_var) this is, or n. */
static uint32_t __attribute__((noinline)) accessor_of(const pv2_image *im, const struct pv2_libcd_workspace *ws,
                                                      uint32_t n, uint16_t name, uint32_t var) {
    uint32_t pick = n, i;
    for (i = 0; i < n; ++i) {
        if (pv2_bodies[ws->hits[i].body].name != name || accessor_var(im, ws->hits[i].address) != var) continue;
        if (pick != n && ws->hits[pick].address != ws->hits[i].address) return n;   /* not unique */
        pick = i;
    }
    return pick;
}
/* CD_status: what CdControl and its kind read; 0: not known. */
static uint32_t __attribute__((noinline)) status_var(const pv2_image *im, const struct pv2_libcd_workspace *ws, uint32_t n,
                                                     const struct pv2_libcd_result *out) {
    static const uint16_t controls[3] = {PV2_LIBCD_CdControl, PV2_LIBCD_CdControlF, PV2_LIBCD_CdControlB};
    uint32_t var = 0;
    for (uint32_t k = 0; k < 3; ++k) {
        if (out->count[controls[k]] != 1) continue;
        const uint32_t v = body_var(im, ws, n, out, controls[k], 0x24u);
        if (v <= 1u || (var && v != var)) return 0;
        var = v;
    }
    return var;
}
static void status_by_control(const pv2_image *im, struct pv2_libcd_workspace *ws, uint32_t n,
                              struct pv2_libcd_result *out) {
    uint32_t hit, pick, i, k;
    tally(ws, out);
    if (out->count[PV2_LIBCD_CdStatus] == 1) return;
    const uint32_t var = status_var(im, ws, n, out);
    if (!var || (hit = accessor_of(im, ws, n, PV2_LIBCD_CdStatus, var)) == n) return;
    pick = ws->hits[hit].address;
    /* A placement labels these twins by position. Psy-Q 4.6/4.7 links only those a program uses, in the order of
     * SYS.OBJ, so a run without CdStatus labels CdStatus as CdMode (Soul Reaver). Once that is contradicted here, no
     * CdMode or CdLastCom by position is proven: all are dropped. */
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
    accept(ws, out, PV2_LIBCD_CdStatus, pick, pv2_bodies[ws->hits[hit].body].words);
    tally(ws, out);
}

/* CdLastCom, CdMode and CdLastPos by their variables. The first two are the same accessor as CdStatus, the third
 * returns an address ("lui v0,hi; jr ra; addiu v0,v0,lo"). Not found, the game would read libcd's own copy, which
 * nobody writes any more (Tenchu 2). CD_cw stores the command it sends from a saved register, its only such byte
 * store to a variable: CD_com. CD_pos is 12 behind CD_status and, where CD_com is 17 behind it, CD_mode 16 (every
 * library of the corpus). A program may have CdLastCom and no CdStatus (Donald Duck: Quack Attack). */
static void accessors_by_command(const pv2_image *im, struct pv2_libcd_workspace *ws, uint32_t n,
                                 struct pv2_libcd_result *out) {
    static const uint16_t names[3] = {PV2_LIBCD_CdLastPos, PV2_LIBCD_CdMode, PV2_LIBCD_CdLastCom};
    tally(ws, out);
    if (out->count[PV2_LIBCD_CdStatus] > 1) return;
    const uint32_t status = out->count[PV2_LIBCD_CdStatus] ? accessor_var(im, out->address[PV2_LIBCD_CdStatus]) : status_var(im, ws, n, out);
    const uint32_t com = body_var(im, ws, n, out, PV2_LIBCD_CD_cw, 0x28u) - status;
    if (!status || (com != 16u && com != 17u)) return;
    const uint8_t behind[3] = {12u, 16u, (uint8_t)com};
    for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t hit = accessor_of(im, ws, n, names[k], status + behind[k]);
        if (hit != n && !out->count[names[k]] && (k != 1 || com == 17u))
            accept(ws, out, names[k], ws->hits[hit].address, pv2_bodies[ws->hits[hit].body].words);
    }
}

/* CdDataCallback(f) is DMACallback(3, f): an object of its own, in the oldest libraries a part of libetc, and libds
 * has the same as DsDataCallback, so nothing places it. Found by what it does: addiu sp,sp,-24; sw ra,16(sp); move
 * a1,a0; jal DMACallback; li a0,3 (addiu or ori). DMACallback is the second entry of libetc's table: lui v0; lw
 * v0,..(v0); addiu sp,sp,-24; sw ra,16(sp); lw v0,4(v0).
 *
 * Every copy counts. A part of the boot program has no libetc to look at (2002 FIFA World Cup). After the conflict
 * check: a second copy must not spoil the rules above. */
static int data_callbacks(const pv2_image *im, struct pv2_libcd_workspace *ws, struct pv2_libcd_result *out) {
    uint32_t *count = &out->count[PV2_LIBCD_CdDataCallback], *address = &out->address[PV2_LIBCD_CdDataCallback];
    const uint32_t words = image_stored(im) / 4u;
    if (*count == 0xffffffffu) return 0;
    for (uint32_t i = 4; (i = next_word(im->bytes, i, words, 0xefffffffu, 0x24040003u)) < words; ++i) {
        const uint8_t *f = im->bytes + 4u * i - 16u;
        const uint32_t a = image_pc(im, 4u * i - 16u), w = load(f + 12), to = (a & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
        int ok = 1;
        if (w >> 26 != 3u || load(f) != 0x27bdffe8u || load(f + 4) != 0xafbf0010u || load(f + 8) != 0x00802821u) continue;
        const uint32_t first = word_at(im, to, &ok);
        if (!ok) { if (out->count[PV2_LIBCD_StCdInterrupt] != 1u) continue; }
        else if (first >> 16 != 0x3c02u || word_at(im, to + 4u, &ok) >> 16 != 0x8c42u ||
            word_at(im, to + 8u, &ok) != 0x27bdffe8u || word_at(im, to + 12u, &ok) != 0xafbf0010u ||
            word_at(im, to + 16u, &ok) != 0x8c420004u || !ok) continue;
        const uint32_t before = out->accepted_count;
        if (!accept(ws, out, PV2_LIBCD_CdDataCallback, a, 9u)) return -1;
        if (out->accepted_count != before) *address = (*count)++ ? 0 : a;
    }
    return 0;
}

/* Step 3: accepts another hit if every J/JAL listed in its call rules lands on the only accepted address of the named
 * callee, until nothing changes. Returns -1 on overflow. */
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
                uint32_t w = load(image_at(image, pc));
                uint32_t target = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
                ok = (w >> 26 == 2u || w >> 26 == 3u) && out->count[rule->callee] == 1 &&
                     out->address[rule->callee] == target;
            }
            if (ok) {
                ws->hits[i].accepted = 1;
                if (!accept(ws, out, b->name, ws->hits[i].address, b->words)) {
                    return -1;
                }
                /* A body that its calls confirm and that is in only one object places its neighbours like an anchor
                 * (EVENT.OBJ of Psy-Q 4.1-4.7: CdInit and its default callbacks, all too short for one). One that is
                 * in several objects would label twins by position. */
                if (pv2_body_first[ws->hits[i].body + 1u] - pv2_body_first[ws->hits[i].body] == 1 && place_runs(ws, out, n, i) < 0) {
                    return -1;
                }
                changed = 1;
            }
        }
    } while (changed);
    return 0;
}

/* The J/JAL at offset of a body at address a goes to `to`. */
static int calls_to(const pv2_image *image, uint32_t a, uint32_t offset, uint32_t to) {
    const uint32_t pc = a + offset, w = load(image_at(image, pc));
    return (w >> 26 == 2u || w >> 26 == 3u) && (((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2)) == to;
}
/* Step 3d: nothing encloses an opaque member at either end of a learned object. It is accepted at its offset from the
 * nearest member with a body, if that one is accepted, and either every call rule of the opaque body holds (a CdReset
 * whose one call is CD_init) or, if it calls nothing, a known body's rule names it and calls just there (CdInit calls
 * CdReadCallback). */
static int opaque_edges(const pv2_image *image, struct pv2_libcd_workspace *ws, uint32_t n,
                        struct pv2_libcd_result *out) {
    uint32_t o, i, r, k;
    tally(ws, out);
    for (o = 0; o < PV2_LIBCD_OBJECTS; ++o) for (int e = 0; e < 2; ++e) {
        const struct pv2_member *m = &pv2_members[e ? pv2_object_first[o + 1u] - 1u : pv2_object_first[o]], *nb = m;
        const int in = e ? -1 : 1;
        uint32_t left = pv2_object_first[o + 1u] - pv2_object_first[o];
        while (left && opaque(nb->body)) { nb += in; --left; }
        for (; left && m != nb; m += in) {
            const struct pv2_body *b = &pv2_bodies[m->body];
            for (i = 0; i < n; ++i) {
                const uint32_t a = ws->hits[i].address - nb->offset + m->offset;
                uint32_t ok = 0;
                if (ws->hits[i].body != nb->body || !ws->hits[i].accepted) continue;
                for (k = 0; k < out->accepted_count; ++k)   /* neighbour placed under its name */
                    if (ws->accepted[k].address == ws->hits[i].address &&
                        ws->accepted[k].name == pv2_bodies[nb->body].name) ok = 1;
                if (!ok || a < image->base || a - image->base > image->size - 4u * b->words) continue;
                for (r = 0; r < b->rule_count && ok; ++r) {
                    const struct pv2_rule *rule = &pv2_rules[b->rule_start + r];
                    ok = out->count[rule->callee] == 1 && calls_to(image, a, rule->offset, out->address[rule->callee]);
                }
                if (!b->rule_count) for (k = ok = 0; k < n && !ok; ++k) {
                    const struct pv2_body *by = &pv2_bodies[ws->hits[k].body];
                    for (r = 0; r < by->rule_count && !ok; ++r) {
                        const struct pv2_rule *rule = &pv2_rules[by->rule_start + r];
                        ok = rule->callee == b->name && calls_to(image, ws->hits[k].address, rule->offset, a);
                    }
                }
                if (ok && !accept(ws, out, b->name, a, b->words)) return -1;
            }
        }
    }
    return 0;
}

/* 20-bit anchor key, identical to families/gen_libcd.py anchor_key(). */
static uint32_t anchor_key(uint32_t w) { return (w * 0x9E3779B1u) >> 12; }
/* Two bits per anchor key, its lower 13 bits and its upper 13: a word whose key lacks one is no anchor, which spares
 * the search in the anchor table for nearly every word of the program. Speed only. */
#define FILTER_WORDS (PV2_LIBCD_FILTER_BITS / 32u)
static int filtered(const uint32_t *filter, uint32_t bit) { return (filter[(bit >> 5) & (FILTER_WORDS - 1u)] >> (bit & 31u)) & 1u; }
/* The next word from p on whose key passes the filter. This loop sees every word of the program: one is looked up
 * while the next is multiplied (21 cycles a word instead of 36; reads two words past stop). */
static const uint8_t *__attribute__((noinline)) next_anchor(const uint8_t *p, const uint8_t *stop, const uint32_t *filter) {
    for (; p < stop; p += 4) {
#ifdef __mips__
        uint32_t key, bit, next;
        __asm__(".set push\n.set noreorder\n.set noat\n"
                " lw %3,0(%0)\n nop\n multu %3,%5\n lw %3,4(%0)\n"
                "1: mflo %1\n srl %2,%1,15\n andi %2,%2,%7\n multu %3,%5\n addu %2,%2,%6\n lw %2,0(%2)\n"
                " srl $1,%1,12\n srlv %2,%2,$1\n andi %2,%2,1\n bnez %2,2f\n lw %3,8(%0)\n"
                " bne %0,%4,1b\n addiu %0,%0,4\n"
                "2:\n.set pop"
                : "+r"(p), "=&r"(key), "=&r"(bit), "=&r"(next)
                : "r"(stop - 4), "r"(0x9E3779B1u), "r"(filter), "K"((FILTER_WORDS - 1u) * 4u) : "hi", "lo", "memory");
        if (p == stop) break;
#endif
        uint32_t k = anchor_key(load(p));
        if (filtered(filter, k) && filtered(filter, k >> 7)) break;
    }
    return p;
}

static void make_filter(uint32_t *filter) {
    for (uint32_t i = 0; i < FILTER_WORDS; ++i) filter[i] = 0;
    for (uint32_t i = 0; i < PV2_LIBCD_ANCHORS; ++i) {
        const uint32_t k = pv2_anchors[i].key, bits[2] = {k & (PV2_LIBCD_FILTER_BITS - 1u), k >> 7};
        for (int j = 0; j < 2; ++j) filter[bits[j] >> 5] |= 1u << (bits[j] & 31u);
    }
}
/* Step 1: the bodies whose anchor is the word at `offset`, as hits behind the n known ones. Returns the new count, more than
 * PV2_LIBCD_MAX_HITS if there is no room. */
static uint32_t hits_at(const pv2_image *image, struct pv2_libcd_workspace *ws, uint32_t n, uint32_t offset) {
    const uint32_t key = anchor_key(load(image->bytes + offset)), stored = image_stored(image);
    uint32_t lo = 0, hi = PV2_LIBCD_ANCHORS;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (pv2_anchors[mid].key < key) lo = mid + 1u; else hi = mid;
    }
    const struct pv2_body *hashed = 0;   /* the last one, its hash2 is h2 */
    for (uint32_t h2 = 0; lo < PV2_LIBCD_ANCHORS && pv2_anchors[lo].key == key; ++lo) {
        const struct pv2_body *b = &pv2_bodies[pv2_anchors[lo].body];
        const uint32_t start = offset - 4u * b->anchor;
        if (offset < 4u * b->anchor || stored - start < 4u * b->words) continue;
        /* many short bodies are alike: accessors, "call it and return" */
        if (!hashed || b->words != hashed->words || b->anchor != hashed->anchor || b->class_start != hashed->class_start)
            h2 = body_hash2(b, image->bytes + start);
        hashed = b;
        if (h2 != b->hash2 || body_hash1(b, image->bytes + start) != b->hash1) continue;
        if (n >= PV2_LIBCD_MAX_HITS) return n + 1u;
        ws->hits[n++] = (struct pv2_libcd_hit){.address = image_pc(image, start), .body = pv2_anchors[lo].body};
    }
    return n;
}
static int hit_after(const struct pv2_libcd_hit *a, const struct pv2_libcd_hit *b) {
    return a->address > b->address || (a->address == b->address && a->body > b->body);
}
static uint32_t find_hits(const pv2_image *image, struct pv2_libcd_workspace *ws) {
    const uint8_t *const stop = image->bytes + image_stored(image);
    uint32_t n = 0;
    make_filter(ws->filter);
    for (const uint8_t *p = image->bytes; (p = next_anchor(p, stop, ws->filter)) < stop; p += 4)
        if ((n = hits_at(image, ws, n, (uint32_t)(p - image->bytes))) > PV2_LIBCD_MAX_HITS) return n;
    /* Anchors are at different offsets in their bodies: nearly in order. */
    for (uint32_t i = 1, j; i < n; ++i) {
        const struct pv2_libcd_hit h = ws->hits[i];
        for (j = i; j && hit_after(&ws->hits[j - 1u], &h); --j) ws->hits[j] = ws->hits[j - 1u];
        ws->hits[j] = h;
    }
    return n;
}
static int is_accepted(const struct pv2_libcd_workspace *ws, const struct pv2_libcd_result *out, uint32_t name, uint32_t address) {
    for (uint32_t i = 0; i < out->accepted_count; ++i) if (ws->accepted[i].address == address && ws->accepted[i].name == name) return 1;
    return 0;
}
/* Step 2: placements anchored by large functions; accept contiguous runs. */
static int place_large(struct pv2_libcd_workspace *ws, uint32_t n, struct pv2_libcd_result *out) {
    uint32_t i;
    for (i = 0; i < n; ++i)
        if (pv2_bodies[ws->hits[i].body].fixed >= PV2_LIBCD_ANCHOR_FIXED && place_runs(ws, out, n, i) < 0) return -1;
    /* A hit whose (name, address) was accepted through another body counts. */
    for (i = 0; i < n; ++i) if (is_accepted(ws, out, pv2_bodies[ws->hits[i].body].name, ws->hits[i].address)) ws->hits[i].accepted = 1;
    return 0;
}
/* Step 3b. Twins: identical bodies under different names (CdGetSector / CdGetSector2) differ only in what they call, so step 2
 * can label one by its position. A label that contradicts its call rules goes if the same address has another one whose rules
 * hold. */
static void drop_twins(const pv2_image *image, struct pv2_libcd_workspace *ws, uint32_t n, struct pv2_libcd_result *out) {
    tally(ws, out);
    for (uint32_t i = 0; i < out->accepted_count; ) {
        const struct pv2_libcd_accept a = ws->accepted[i];
        uint32_t other = 0;
        if (rules_hold(image, ws, n, out, a.name, a.address) == 0)   /* else they hold, or none can be checked */
            for (uint32_t k = 0; k < out->accepted_count && !other; ++k)
                other = ws->accepted[k].address == a.address && ws->accepted[k].name != a.name &&
                        rules_hold(image, ws, n, out, ws->accepted[k].name, a.address) == 1;
        if (other) ws->accepted[i] = ws->accepted[--out->accepted_count]; else ++i;
    }
}
/* Step 4: an accepted function that calls another place than the one its callee was found at contradicts the labelling: both names
 * count as not found (UINT32_MAX). */
static void find_conflicts(const pv2_image *image, struct pv2_libcd_workspace *ws, uint32_t n, struct pv2_libcd_result *out) {
    uint8_t *const conflicted = (uint8_t *)ws->filter;   /* all hits are found: nobody needs the filter any more */
    uint32_t i;
    _Static_assert(sizeof ws->filter >= PV2_LIBCD_NAMES, "room for a flag per name");
    tally(ws, out);
    __builtin_memset(conflicted, 0, PV2_LIBCD_NAMES);
    for (i = 0; i < n; ++i) {
        const struct pv2_body *b = &pv2_bodies[ws->hits[i].body];
        if (!b->rule_count || !is_accepted(ws, out, b->name, ws->hits[i].address)) continue;
        for (uint32_t r = 0; r < b->rule_count; ++r) {
            const struct pv2_rule *rule = &pv2_rules[b->rule_start + r];
            if (out->count[rule->callee] == 1 && !calls_to(image, ws->hits[i].address, rule->offset, out->address[rule->callee]))
                conflicted[b->name] = conflicted[rule->callee] = 1;
        }
    }
    for (i = 0; i < PV2_LIBCD_NAMES; ++i) if (conflicted[i]) { out->count[i] = UINT32_MAX; out->address[i] = 0; }
}
/* Steps 2 to 4. Negative: no room for what was accepted. */
static int label_hits(const pv2_image *image, struct pv2_libcd_workspace *ws, uint32_t n, struct pv2_libcd_result *out) {
    if (place_large(ws, n, out) < 0 || call_rules(image, ws, n, out) < 0) return -1;   /* 3: call_rules */
    drop_twins(image, ws, n, out);
    callbacks_by_cdinit(image, ws, n, out);
    status_by_control(image, ws, n, out);
    /* 3c. The callback setters and CdStatus have their names only now: rules about them could not hold before (StUnSetRing of
     * Psy-Q 4.1 to 4.7 calls CdReadyCallback, a twin of the other two setters). */
    if (call_rules(image, ws, n, out) < 0 || opaque_edges(image, ws, n, out) < 0 || call_rules(image, ws, n, out) < 0) return -1;
    accessors_by_command(image, ws, n, out);     /* CD_cw is known only now */
    find_conflicts(image, ws, n, out);
    return data_callbacks(image, ws, out);
}

void pv2_libcd_detect(const pv2_image *image, struct pv2_libcd_workspace *ws,
                      struct pv2_libcd_result *out) {
    if (!out) return;
    out->status = PV2_LIBCD_BAD_ARGUMENT;
    out->hit_count = out->accepted_count = 0;
    for (uint32_t i = 0; i < PV2_LIBCD_NAMES; ++i) { out->count[i] = 0; out->address[i] = 0; }
    if (!image || !ws || (!image->bytes && image->size) || (image->base & 3u) ||
        (image->size & 3u) || image->size > UINT32_MAX - image->base)
        return;
    const uint32_t n = find_hits(image, ws);
    if (n > PV2_LIBCD_MAX_HITS) { out->status = PV2_LIBCD_HIT_OVERFLOW; return; }
    out->hit_count = n;
    out->status = label_hits(image, ws, n, out) < 0 ? PV2_LIBCD_ACCEPT_OVERFLOW : PV2_LIBCD_OK;
}
