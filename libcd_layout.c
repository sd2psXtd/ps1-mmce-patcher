#include "libcd_layout.h"
#include "load_word.h"

/* One analysis: what every step of it needs. A step returns 1 if the program is refused (then `out` says why). */
struct analysis {
    const pv2_image *image; uint32_t words;       /* words in memory */
    const struct pv2_libcd_result *detected; const uint8_t *hooked_names;
    int unnamed;                                  /* the second pass, see layout() */
    struct pv2_layout_workspace *ws; uint32_t n;  /* n: functions, sorted by address */
    struct pv2_layout_result *out;
};
static int fail(struct pv2_layout_result *out, enum pv2_layout_status s, uint32_t name, uint32_t pc) {
    out->status = s; out->detail_name = name; out->detail_pc = pc;
    return 1;
}
static int overflow(const struct analysis *an) { return fail(an->out, PV2_LAYOUT_OVERFLOW, 0, 0); }
static int custom_cd(struct pv2_layout_result *out, uint32_t pc) { return fail(out, PV2_LAYOUT_CUSTOM_CD, 0xffffffffu, pc); }
/* The word in memory at a guest address. */
static uint32_t word_index(const pv2_image *image, uint32_t a) { return (uint32_t)(image_at(image, a) - image->bytes) / 4u; }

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
static int find_func(const struct analysis *an, uint32_t a) {
    const struct pv2_layout_workspace *const ws = an->ws;
    const uint32_t n = an->n;
    uint32_t lo = 0, hi = n;
    if (!a || !n || a < ws->funcs[0].start || a >= ws->funcs[n - 1u].end) return -1;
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

/* The next instruction to look at for uses of register r, loaded at word i, after the one at word k (k = i: the first
 * one); `words`: the value is gone. An unconditional jump is followed, as the code behind it is not reached that way;
 * after a call only the registers it keeps still count. */
static uint32_t follow(const pv2_image *image, uint32_t words, uint32_t i, uint32_t k, unsigned r) {
    uint32_t w = k ? load(image->bytes + 4u * (k - 1u)) : 0, pc = image_pc(image, 4u * k), to = 0;   /* k: its delay slot */
    if (w >> 26 == 2u) to = (pc & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
    else if (w >> 16 == 0x1000u) to = pc + ((uint32_t)(int32_t)(int16_t)(w & 0xffffu) << 2);
    if (to) {
        if (to >= image->base && to - image->base < image->size) return word_index(image, to);
        return k == i ? k + 1u : words;   /* data that decodes as a jump */
    }
    if ((w >> 26 == 3u || (w & 0xfc00003fu) == 9u || (w & 0xfc1e0000u) == 0x04100000u) && !(0x7cff0000u >> r & 1u)) return words;
    if ((w & 0xfc00003fu) == 8u && k != i) return words;
    return k + 1u;
}

/* The addresses that code builds from a LUI: every use of its register until something else is written to it, 32
 * instructions at most. op: addi, addiu, ori, or a load, store or coprocessor access (32 and up). */
struct built { uint32_t lui, at, left; uint32_t reg, word, op, address; };   /* at: the word with that use */
static struct built built_from(uint32_t lui) { return (struct built){.lui = lui, .at = lui, .left = 32u}; }
static int next_built(const struct analysis *an, struct built *b) {
    const pv2_image *const image = an->image;
    const uint32_t words = an->words, lui = b->lui, w = load(image->bytes + 4u * lui), reg = (w >> 16) & 31u;
    uint32_t at = b->at, left = b->left;
    while (left-- && (at = follow(image, words, lui, at, reg)) < words) {
        const uint32_t v = load(image->bytes + 4u * at), op = v >> 26;
        if (writes_reg(v, reg)) left = 0;   /* the last use */
        if (((v >> 21) & 31u) != reg || !(op == 8u || op == 9u || op == 13u || op >= 32u)) continue;
        *b = (struct built){lui, at, left, reg, v, op, (w << 16) + (op == 13u ? v & 0xffffu : (uint32_t)(int32_t)(int16_t)(v & 0xffffu))};
        return 1;
    }
    return 0;
}

/* The next word from p on that can matter to the reference scan outside libcd ([lo, end) holds all of its functions):
 * a J/JAL or an address in there, or a LUI in reach of it or of the CD hardware. A few words more than that do no
 * harm. This loop sees every word of the program. */
static const uint8_t *__attribute__((noinline)) next_reference(const uint8_t *p, const uint8_t *stop, uint32_t lo, uint32_t end) {
    for (const uint32_t span = end - lo; p < stop; p += 4) {
        uint32_t w = load(p);
        if ((w | 0x80000000u) - lo < span) break;   /* a KUSEG image: without bit 31 */
        if ((w << 6) - (lo << 4) < span << 4 && w >> 27 == 1u) break;
        if (w >> 26 == 15u && (lui_reaches(w, 0x1f8010b0u, 0x1f801804u) || lui_reaches(w, lo, end))) break;
    }
    return p;
}

static int add_ref(const struct analysis *an, uint32_t pc, uint32_t to, int src, int dst, unsigned kind) {
    if (src == dst && src >= 0) return 0;   /* internal to one function */
    if (an->out->ref_count >= PV2_LAYOUT_MAX_REFS) return overflow(an);
    an->ws->refs[an->out->ref_count++] = (struct pv2_layout_ref){pc, to, (int16_t)src, (int16_t)dst, (uint8_t)kind, 0};
    return 0;
}

/* A live libcd function may stay if it only passes on: it builds no address, uses memory through $sp only, has no
 * indirect jump, syscall or coprocessor access, branches only inside itself, and calls nothing but hooked entries or
 * other live libcd functions, which are checked themselves. */
static int transparent(const struct analysis *an, const struct pv2_layout_func *f) {
    const struct pv2_layout_func *const funcs = an->ws->funcs;
    uint32_t pc;
    for (pc = f->start; pc < f->end; pc += 4u) {
        uint32_t w = load(image_at(an->image, pc)), op = w >> 26;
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
            int d = find_func(an, t);
            if (d < 0 || funcs[d].start != t || !(funcs[d].hooked || funcs[d].live))
                return 0;
        } else if (op == 4u || op == 5u || op == 6u || op == 7u ||
                   (op == 1u && (rt == 0 || rt == 1 || rt == 16 || rt == 17))) {
            uint32_t t = pc + 4u + ((uint32_t)(int32_t)(int16_t)(w & 0xffffu) << 2);
            if (t < f->start || t >= f->end) return 0;
        }
    }
    return 1;
}

/* The streaming library (St* and CdRead2) stays if it is there. The boot EXE often never calls it, but film players
 * loaded later do, by address (Need for Speed III). Its ring is in libcd's own variables, and it reaches the hardware
 * only through hooked functions (CdControl, CdReady, dma_execute), so it need not be one that only passes on. It must
 * not touch I/O registers itself. */
/* CD controller (1F801800-3) or its DMA channel (1F8010B0-BF); physical address. */
static int cd_register(uint32_t a) { return (a >= 0x1f801800u && a < 0x1f801804u) || (a >= 0x1f8010b0u && a < 0x1f8010c0u); }
/* A program that stores 0 in the index and the request register (EA's start of a movie, Sony's end of one)
 * drops data the drive holds for it. The drive holds none: such a store does nothing. */
static int request_register(uint32_t a) { return a == 0x1f801800u || a == 0x1f801803u; }
static int leaves(uint32_t w) { return w >> 26 == 2u || w >> 26 == 3u || w == 0x03e00008u; }   /* j, jal, jr ra */
/* Is the address in a register the base of a table of numbers: added to an index, then halfwords read? libspu's table, less
 * the index that the compiler has taken out of it, may be in the middle of libcd's (Power Rangers). */
static int numbers(const pv2_image *image, uint32_t words, uint32_t k, uint32_t reg) {
    uint32_t sum = 0;
    for (const uint32_t end = k + 24u; ++k < words && k < end;) {
        const uint32_t v = load(image->bytes + 4u * k), rs = (v >> 21) & 31u;
        if (sum && v >> 31 && rs == sum) return ((v >> 26) & 3u) == 1u;   /* lh, lhu, sh */
        if ((v & 0xfc0007ffu) == 0x21u && (rs == reg || ((v >> 16) & 31u) == reg)) sum = (v >> 11) & 31u;
    }
    return 0;
}
/* Nothing but such a store (sb zero,0(r)) uses the pointer that word k loads into register r. */
static int only_clears(const pv2_image *image, uint32_t words, uint32_t k, unsigned r) {
    uint32_t seen = 0, last = 0;
    if (k && leaves(load(image->bytes + 4u * (k - 1u)))) return 0;   /* loaded for the function that is called */
    for (uint32_t left = 16u; left-- && !last && ++k < words; ) {
        const uint32_t w = load(image->bytes + 4u * k), op = w >> 26;
        last = leaves(load(image->bytes + 4u * (k - 1u)));           /* w is its delay slot */
        if (w == (0xa0000000u | r << 21)) { seen = 1; continue; }
        if (op == 2u || op == 3u) continue;
        if (((w >> 21) & 31u) == r) return 0;
        if (((w >> 16) & 31u) == r && !(op >= 8u && op <= 15u) && !(op >= 32u && op <= 38u)) return 0;
        if (writes_reg(w, r)) break;
    }
    return (int)seen;
}
/* What the start-up code loads into $gp (lui, addiu within the next three words); 0: nothing. */
enum { NO_GP = 1 };
static uint32_t gp_value(const pv2_image *image, uint32_t words) {
    for (uint32_t i = 0; (i = next_word(image->bytes, i, words, 0xffff0000u, 0x3c1c0000u)) < words; ++i)
        for (uint32_t k = i + 1u; k < words && k < i + 4u; ++k) {
            uint32_t w = load(image->bytes + 4u * k);
            if (w >> 16 == 0x279cu) return kseg0((load(image->bytes + 4u * i) << 16) + (uint32_t)(int32_t)(int16_t)(w & 0xffffu));
        }
    return 0;
}
static int keep_stream = 1;
void pv2_libcd_layout_keep_stream(int on) { keep_stream = on != 0; }
static int keep_name(uint16_t name) {
    return keep_stream && (name == PV2_LIBCD_CdRead2 || (name >= PV2_LIBCD_StCdInterrupt && name <= PV2_LIBCD_StUnSetRing) ||
                           name == PV2_LIBCD_data_ready_callback || name == PV2_LIBCD_init_ring_status ||
                           name == PV2_LIBCD_mem2mem);
}
/* The driver below libcd's functions; the names are sorted. */
enum { HOOKED = 1, DRIVER = 2 };
static int driver_name(uint16_t name) { return name <= PV2_LIBCD_CD_vol; }
/* Dead as it may look, code that a game loads later calls this one of the driver by its address (NASCAR
 * 2000's menu, 1Xtreme): its entry stays a door to the replacement. */
static int outside_name(uint16_t name) { return name == PV2_LIBCD_CD_initvol; }
/* CdIntToPos / CdPosToInt only convert between an LBA and the caller's BCD position: no libcd state,
 * no hardware. Linked twice (a second library's copy: Tekken 3) every copy stays as it is. */
static int plain_name(uint16_t name) { return name == PV2_LIBCD_CdIntToPos || name == PV2_LIBCD_CdPosToInt; }
/* Not one of the functions a program may call (Cd...., St....). */
static int inner_name(uint16_t name) {
    const char *t = pv2_libcd_name_text[name];
    return !((t[0] == 'C' && t[1] == 'd') || (t[0] == 'S' && t[1] == 't'));
}
/* The interrupt side of the driver, static in Sony's file. */
static int static_name(uint16_t name) { return name == PV2_LIBCD_getintr || name == PV2_LIBCD_callback; }
/* The file system below CdSearchFile. Alive without it, it is libds' copy (DsSearchFile: Phat Air), which
 * reads through libds. */
static int file_name(uint16_t name) {
    return name == PV2_LIBCD_cmp || name == PV2_LIBCD_CD_newmedia || name == PV2_LIBCD_CD_searchdir || name == PV2_LIBCD_CD_cachefile;
}
static int touches_io(const pv2_image *image, const struct pv2_layout_func *f) {
    for (uint32_t pc = f->start; pc < f->end; pc += 4u) {
        uint32_t w = load(image_at(image, pc)), hi = w & 0xffffu;
        if (w >> 26 == 15u && (hi == 0x1f80u || hi == 0xbf80u || hi == 0x9f80u)) return 1;
    }
    return 0;
}

/* Both Sony checks have the same 767-word drive routine after a 27- or 4-word
 * initialiser. Fingerprint the entire pair, ignoring linker addresses only.
 * Exempt exactly its own accesses (docs/MODCHIP_CHECK.md). */
#ifndef CONSOLE_CHECK
#define CONSOLE_CHECK 0x22f1343bu
#define DIRECT_CHECK 0xb52ded90u
#endif
enum { CHECK_WORDS = 794, DIRECT_WORDS = 771, DRIVE_WORDS = 767 };
static uint32_t drive_pc;
static int in_check(uint32_t pc) { return drive_pc && pc - drive_pc < 4u * DRIVE_WORDS; }
static uint32_t find_check(const pv2_image *image, uint32_t words) {
    drive_pc = 0;
    /* The branch ten words into the dispatcher bounds its state table. */
    for (uint32_t j = 0; (j = next_word(image->bytes, j, words, ~0u, 0x1040023au)) < words; ++j) {
        if (j < 14 || words - j < DRIVE_WORDS - 10u) continue;
        uint32_t i = j - 14u, expected = DIRECT_CHECK;
        if (load(image->bytes + 4u * i) != 0x24020001u) {
            if (i < CHECK_WORDS - DIRECT_WORDS) continue;
            i -= CHECK_WORDS - DIRECT_WORDS;
            if (load(image->bytes + 4u * i) != 0x3c03bfc8u ||
                load(image->bytes + 4u * i + 4u) != 0x9063ff52u) continue;
            expected = CONSOLE_CHECK;
        }
        uint32_t h = 2166136261u;
        for (uint32_t k = i; k != j + DRIVE_WORDS - 10u; ++k) {
            uint32_t w = load(image->bytes + 4u * k);
            const uint32_t op = w >> 26, base = w >> 21 & 31u;
            if (op >> 1 == 1u) w = op;                                                        /* j, jal */
            else if (op == 15u || (base && base != 29u && ((op >= 32u ? 0x7fffu : 0x2300u) >> (op & 31u) & 1u))) w >>= 16;   /* lui; addiu, ori, load, store */
            h = (h ^ w) * 16777619u;
        }
        if (h == expected) {
            drive_pc = image_pc(image, 4u * (j - 10u));
            return image_pc(image, 4u * i);
        }
    }
    return 0;
}

/* The code between the known functions, cut behind every return: functions of the same library without a signature.
 * What the game does not reach there does not count (Resident Evil: CdRead's own interrupt callback is unknown, the
 * retry it calls is known). */
enum { UNNAMED = 0xffff, GAP = 16384, CUSTOM = 2 };
static int instruction(uint32_t w) {
    const uint32_t op = w >> 26, rt = w >> 16 & 31u;
    if (!op) return (w & 63u) < 32u ? 0x0f0f33ddu >> (w & 31u) & 1u : 0xcffu >> (w & 31u) & 1u;
    if (op == 1u) return !(rt & 14u);
    if (op == 6u || op == 7u) return !rt;
    return op < 16u || op == 16u || op == 18u || (op >= 32u && op <= 46u) || op == 50u || op == 58u;
}
/* Words that are no instruction within eight words of it: a J/JAL there is data. */
static int among_data(const pv2_image *image, uint32_t words, uint32_t i) {
    for (uint32_t k = i < 8u ? 0 : i - 8u; k < words && k <= i + 8u; ++k) if (!instruction(load(image->bytes + 4u * k))) return 1;
    return 0;
}
static uint32_t add_unnamed(const pv2_image *image, struct pv2_layout_workspace *ws, uint32_t n) {
    const uint32_t known = n;
    if (n && n < PV2_LAYOUT_MAX_FUNCS && ws->funcs[0].start > image->base + 8u) {   /* the one before them, too */
        uint32_t from = ws->funcs[0].start - 8u;
        while (from > image->base + 4u && ws->funcs[0].start - from < GAP && instruction(load(image_at(image, from))) &&
               load(image_at(image, from - 8u)) != 0x03e00008u) from -= 4u;
        if (from >= image->base + 8u && load(image_at(image, from - 8u)) == 0x03e00008u && instruction(load(image_at(image, from))))
            ws->funcs[n++] = (struct pv2_layout_func){.start = from, .end = ws->funcs[0].start, .name = UNNAMED, .taken = 1};
    }
    for (uint32_t g = 1; g < known; ++g) {   /* behind the known ones, sorted below */
        const uint32_t start = ws->funcs[g - 1u].end, end = ws->funcs[g].start, before = n;
        if (end - start > GAP) continue;
        for (uint32_t pc = start, from = start; pc < end; pc += 4u) {
            const uint32_t w = load(image_at(image, pc));
            if (!instruction(w) || n >= PV2_LAYOUT_MAX_FUNCS) { n = before; break; }
            if ((pc < start + 4u || load(image_at(image, pc - 4u)) != 0x03e00008u || pc - 4u < from) && pc + 4u != end) continue;
            ws->funcs[n++] = (struct pv2_layout_func){.start = from, .end = pc + 4u, .name = UNNAMED, .taken = 1};
            from = pc + 4u;
        }
    }
    for (uint32_t i = known; i < n; ++i) {
        const struct pv2_layout_func f = ws->funcs[i];
        uint32_t j = i;
        for (; j && ws->funcs[j - 1u].start > f.start; --j) ws->funcs[j] = ws->funcs[j - 1u];
        ws->funcs[j] = f;
    }
    return n;
}

static int is_dead(const struct pv2_layout_func *f) { return !f->live && !f->taken; }
static void add_range(struct pv2_layout_result *out, uint32_t start, uint32_t end) {
    uint32_t k, small = 0;
    out->dead_total += end - start; ++out->dead_ranges;
    if (end - start > out->dead_end - out->dead_start) { out->dead_start = start; out->dead_end = end; }
    if (out->range_count < PV2_LAYOUT_MAX_RANGES) small = out->range_count++;
    else {
        for (k = 1; k < PV2_LAYOUT_MAX_RANGES; ++k)
            if (out->ranges[k].end - out->ranges[k].start < out->ranges[small].end - out->ranges[small].start) small = k;
        if (end - start <= out->ranges[small].end - out->ranges[small].start) return;
    }
    out->ranges[small].start = start; out->ranges[small].end = end;
}
/* Data of libcd's driver: names of commands, texts of errors, tables of both and of each command's parameters. What
 * only dead functions use is dead as well. Only what shows its own end counts: a text (to its NUL), a table of
 * pointers to such texts or into dead functions (switch), at most 32 numbers below 4 (one for each command). Whatever
 * anything else points at, or behind it, stays. */
struct spots {
    const struct analysis *an;
    uint32_t count, near;   /* near: bit n for the LUIs that reach a spot with n in their low bits */
    struct { uint32_t start, end; } at[256];
};
static uint32_t text_end(const pv2_image *image, uint32_t a) {
    if (a & 3u || a - image->base >= image->size - 256u) return 0;
    const uint8_t *s = image_at(image, a), *p = s;
    while (p - s < 250 && ((*p >= 32u && *p < 127u) || *p == 9u || *p == 10u)) ++p;
    return !*p && p - s > 3 ? (a + (uint32_t)(p - s) + 4u) & ~3u : 0;
}
/* a: an address that dead code makes. */
static void add_spot(struct spots *s, uint32_t a) {
    const pv2_image *image = s->an->image;
    uint32_t end = text_end(image, a), k, numbers_in = 0;
    const int table = !end;
    for (k = 0; k < s->count; ++k) if (s->at[k].start == a) return;
    if (k >= sizeof s->at / sizeof s->at[0] || a & 3u || a - image->base >= image->size - 256u || find_func(s->an, a) >= 0) return;
    const int small = load(image_at(image, a)) < 4u;
    if (table) for (end = a; end - a < 128u; end += 4u) {
        const uint32_t w = load(image_at(image, end)), to = kseg0(w);
        const int f = find_func(s->an, to);
        if (small ? w >= 4u : !text_end(image, to) && !(f >= 0 && is_dead(&s->an->ws->funcs[f]))) break;
        numbers_in += w != 0;
    }
    if (end == a || (table && small && (end - a < 128u || numbers_in < 4u))) return;   /* variables */
    for (; k && s->at[k - 1u].start > a; --k) s->at[k] = s->at[k - 1u];
    s->at[k].start = a; s->at[k].end = end; ++s->count;
    s->near |= 3u << ((a >> 16) & 31u);
    if (table) for (; a < end; a += 4u) add_spot(s, kseg0(load(image_at(image, a))));
}
/* Something else uses a: that spot ends there, and what the rest of it points at (a table) is in use as well. */
static void used(struct spots *s, uint32_t a) {
    for (uint32_t k = 0; k < s->count; ++k) {
        if (a < s->at[k].start || a >= s->at[k].end) continue;
        uint32_t end = s->at[k].end;
        s->at[k].end = a & ~3u;
        while (end > s->at[k].end) used(s, kseg0(load(image_at(s->an->image, end -= 4u))));
    }
}
static void dead_data(const struct analysis *an) {
    const pv2_image *const image = an->image;
    const struct pv2_layout_func *const funcs = an->ws->funcs;
    _Static_assert(sizeof(struct spots) <= sizeof an->ws->refs, "room");
    struct spots *const s = (struct spots *)(void *)an->ws->refs;   /* the references are judged */
    uint32_t i, k;
    if (image->size < 1024u || !an->n) return;
    s->an = an; s->count = 0; s->near = 0;
    for (int dead = 1; dead >= 0; --dead) {   /* what the dead code uses; then the same without what anything else does */
        const uint32_t stop = dead ? word_index(image, funcs[an->n - 1u].end) : an->words;
        for (i = dead ? word_index(image, funcs[0].start) : 0; (i = next_word(image->bytes, i, stop, 0xfc000000u, 0x3c000000u)) < stop; ++i) {
            if (!dead && !(s->near >> (load(image->bytes + 4u * i) & 31u) & 1u)) continue;
            const int f = find_func(an, image_pc(image, 4u * i));
            if ((f >= 0 && is_dead(&funcs[f])) != dead) continue;
            for (struct built b = built_from(i); next_built(an, &b); ) if (dead) add_spot(s, kseg0(b.address)); else used(s, kseg0(b.address));
        }
    }
    for (i = 0; i < s->count; i = k) {
        uint32_t end = s->at[i].end;
        for (k = i + 1u; k < s->count && s->at[k].start <= end; ++k) if (s->at[k].end > end) end = s->at[k].end;
        /* The first numbers of the library's data, behind the addresses of the registers, stay if a list that is still empty lies before
         * those: Skullmonkeys writes that far over the end of its own. */
        const uint8_t *const p = image_at(image, s->at[i].start);
        const int behind = p - image->bytes >= 128 && load(p - 4) == 0x1f801803u && !(load(p - 20) | load(p - 40) | load(p - 72) | load(p - 128));
        if (end - s->at[i].start >= (behind ? 132u : 64u)) add_range(an->out, s->at[i].start, end);
    }
}

/* Step 1: the functions, from the accepted bodies. A name in conflict is still a libcd body: never hooked, but it may
 * be dead. Several copies of a function are all hooked, but the driver has one state: it must be there once. The same
 * range under several names becomes one body that is not hooked. */
static int insert_function(struct analysis *an, struct pv2_layout_func f) {
    struct pv2_layout_func *const funcs = an->ws->funcs;
    uint32_t i, merged = 0;
    for (i = 0; i < an->n; ++i)
        if (funcs[i].start == f.start && funcs[i].end == f.end) {
            if (funcs[i].name != f.name) funcs[i].hooked = 0;
            merged = 1;
        }
    if (merged) return 0;
    if (an->n >= PV2_LAYOUT_MAX_FUNCS) return overflow(an);
    for (i = an->n++; i && funcs[i - 1u].start > f.start; --i) funcs[i] = funcs[i - 1u];
    funcs[i] = f;
    return 0;
}
/* A body inside another (SDK versions label statics differently: StCdInterrupt2 inside CdRead2 since 4.1) becomes part
 * of it; a reference to its entry is then one into the middle. Bodies that overlap in part are refused. */
static int merge_nested(struct analysis *an) {
    struct pv2_layout_func *const funcs = an->ws->funcs;
    for (uint32_t i = 1; i < an->n; ) {
        struct pv2_layout_func *prev = &funcs[i - 1u], *cur = &funcs[i];
        if (cur->start >= prev->end) { ++i; continue; }
        if (cur->end > prev->end && cur->start != prev->start) return fail(an->out, PV2_LAYOUT_OVERLAP, cur->name, cur->start);
        if (cur->end > prev->end) { prev->end = cur->end; prev->hooked = 0; }
        if (cur->start == prev->start && cur->name != prev->name) prev->hooked = 0;
        --an->n;
        for (uint32_t j = i; j < an->n; ++j) funcs[j] = funcs[j + 1u];
    }
    return 0;
}
static int collect_functions(struct analysis *an, const struct pv2_libcd_accept *accepted) {
    for (uint32_t i = 0; i < an->detected->accepted_count; ++i) {
        const struct pv2_libcd_accept *a = &accepted[i];
        const uint32_t copies = an->detected->count[a->name];
        struct pv2_layout_func f = {.start = a->address, .end = a->address + 4u * a->words, .name = a->name};
        f.hooked = !an->hooked_names[a->name] || !copies || copies == UINT32_MAX ? 0 :
                   driver_name(a->name) ? (copies == 1u ? DRIVER : 0) : copies == 1u || !plain_name(a->name) ? HOOKED : 0;
        f.keep = !f.hooked && keep_name(a->name);
        if (insert_function(an, f)) return 1;
    }
    if (merge_nested(an)) return 1;
    if (an->unnamed) an->n = add_unnamed(an->image, an->ws, an->n);
    an->out->func_count = an->n;
    return 0;
}

/* Step 2: what refers to these functions. Each of the next three looks at word i, which lies in function `src` (-1: none). */

/* The word as an address, a pointer. In a program for KSEG0 exact addresses only: words 0xa0... and 0x802... to
 * 0x807... are often sb/lb instructions and count only where code builds them. Aligned ones only, as no function
 * begins elsewhere. */
static int pointer_reference(struct analysis *an, uint32_t i, int src) {
    const uint8_t *const p = an->image->bytes + 4u * i;
    const uint32_t w = load(p);
    uint32_t to = w >= 0x80000000u && w < 0x80200000u && !(w & 3u) ? w : 0;
    unsigned kind = PV2_REF_LITERAL;
    int dst;
    if (kuseg_image && w >= 0x00010000u && w < 0x00200000u && !(w & 3u)) {
        /* In a KUSEG image such a word is also a common instruction (sll rd,rt,sa). Inside a libcd body it is one: Psy-Q code has
         * no literals in it. Elsewhere it is judged like one in a table (step 3), even if it points at a hooked function. */
        to = src < 0 ? 0x80000000u | w : 0;
        kind = PV2_REF_KUSEG_LITERAL;
        if (to && (dst = find_func(an, to)) >= 0) {
            const struct pv2_layout_func *d = &an->ws->funcs[dst];
            /* a pointer only if it can have a symbol there: nobody but libcd knows its inner functions */
            if (an->unnamed && d->name != UNNAMED && inner_name(d->name)) to = 0;
            /* ... and one further in is part of a jump table: beside another one (sll v0,v0,2 is 0x21080, hundreds of times: Sol Divide) */
            if (to != d->start && (!i || i + 1u == an->words || (load(p - 4) - w + 4096u > 8192u && load(p + 4) - w + 4096u > 8192u))) to = 0;
        }
    }
    if (!to || (dst = find_func(an, to)) < 0 || dst == src) return 0;
    /* Actua Pool looks for its files at the start and then puts a table there: a pointer to it alone, not one of
     * a list of functions (Castlevania) */
    if (i && an->ws->funcs[dst].name == PV2_LIBCD_CdSearchFile && load(p - 4) >> 24 != 0x80u) an->ws->funcs[dst].taken = 1;
    return add_ref(an, image_pc(an->image, 4u * i), to, src, dst, kind);
}
/* The word as a jump, call or branch. */
static int jump_reference(struct analysis *an, uint32_t i, int src) {
    const uint32_t w = load(an->image->bytes + 4u * i), op = w >> 26, rt = (w >> 16) & 31u, pc = image_pc(an->image, 4u * i);
    if (op == 2u || op == 3u) {
        /* Linked code jumps to exact KSEG0 addresses, and from outside libcd to a function's entry: nothing else has a
         * symbol there. Any other target is data that looks like a jump. */
        const uint32_t t = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
        const int dst = t < 0x80200000u ? find_func(an, kseg0(t)) : -1;
        if (dst < 0 || (src < 0 && (kseg0(t) != an->ws->funcs[dst].start || (an->unnamed && among_data(an->image, an->words, i))))) return 0;
        return add_ref(an, pc, kseg0(t), src, dst, op);
    }
    if (op == 4u || op == 5u || ((op == 6u || op == 7u) && rt == 0) || (op == 1u && (rt == 0 || rt == 1 || rt == 16 || rt == 17))) {
        /* A branch never crosses object files (Psy-Q has no relocation for it): one from outside is data. */
        const uint32_t t = kseg0(pc + 4u + ((uint32_t)(int32_t)(int16_t)(w & 0xffffu) << 2));
        const int dst = src >= 0 ? find_func(an, t) : -1;
        if (dst >= 0) return add_ref(an, pc, t, src, dst, PV2_REF_BRANCH);
    }
    return 0;
}
/* The word as a LUI: the addresses that code builds from it. */
static int built_references(struct analysis *an, uint32_t i) {
    for (struct built b = built_from(i); next_built(an, &b); ) {
        if (b.op > 46u && b.op != 50u && b.op != 58u) continue;
        const uint32_t to = kseg0(b.address), phys = b.address & 0x1fffffffu, pc = image_pc(an->image, 4u * b.at);
        const int src = find_func(an, pc), dst = to & 3u ? -1 : find_func(an, to);   /* an odd address is a number: 0x20943, what the movie
                                                                                       * library writes to the bus controller (Sol Divide) */
        if (cd_register(phys) && !in_check(pc) && !(b.op == 40u && !((b.word >> 16) & 31u) && request_register(phys))) {
            if (src < 0) return custom_cd(an->out, pc);
            if (an->ws->funcs[src].name == UNNAMED) an->ws->funcs[src].taken = CUSTOM;   /* step 5 */
        }
        if (dst < 0) continue;
        /* From outside libcd only an entry has a symbol. An address further in is a number, or a table's address less
         * the smallest index; or the game changes the function there. So the function may stay replaced or dead, but
         * its place is not free. The same for the start of one that only its own file can name: the end of the code
         * before it (a loop copies a BIOS patch up to there: Ninja), and for a store, which is no call. */
        struct pv2_layout_func *const d = &an->ws->funcs[dst];
        const int store = b.op >= 40u && b.op <= 46u, reads = b.op >= 32u && b.op <= 38u;
        if (src < 0 && (to != d->start || (an->unnamed && (static_name(d->name) || store)))) {
            if (!reads && !(kuseg_image && b.address < 0x00200000u)) d->taken = 1;
        } else if (add_ref(an, pc, to, src, dst, PV2_REF_ADDR)) return 1;
    }
    return 0;
}
static int scan_references(struct analysis *an) {
    const pv2_image *const image = an->image;
    const struct pv2_layout_func *const funcs = an->ws->funcs;
    const uint32_t n = an->n, lo = n ? funcs[0].start : 0, end = n ? funcs[n - 1u].end : 0;
    for (uint32_t i = 0, at = 0; i < an->words; ++i) {   /* at: the first function that ends after pc */
        uint32_t pc = image_pc(image, 4u * i);
        while (at < n && funcs[at].end <= pc) ++at;
        if (at == n || pc < funcs[at].start) {   /* up to the next function, or word that matters */
            const uint32_t to = at == n ? an->words : word_index(image, funcs[at].start);
            i = (uint32_t)(next_reference(image->bytes + 4u * i, image->bytes + 4u * to, lo, end) - image->bytes) / 4u;
            if (i == an->words) break;
            pc = image_pc(image, 4u * i);
        }
        const uint32_t w = load(image->bytes + 4u * i);
        const int src = at < n && funcs[at].start <= pc ? (int)at : -1;
        if (pointer_reference(an, i, src) || jump_reference(an, i, src)) return 1;
        if (w >> 26 == 15u && (w >> 16) & 31u && (lui_reaches(w, 0x1f8010b0u, 0x1f801804u) || (n && lui_reaches(w, lo, end))) &&
            built_references(an, i)) return 1;
    }
    return 0;
}

/* Step 3: what is alive, until nothing changes any more. */

/* A table: neighbouring words outside libcd that point into it. If code builds its address, and only code of dead libcd functions
 * does, it is as dead as they are. deferred: 1: in a table to be judged; 2: judged this round; 0: a reference like any other. */
struct table { uint32_t lo, hi, dead, live; };   /* dead, live: such places in dead code, elsewhere */
static int in_table(const struct pv2_layout_ref *r, const struct table *t) { return r->deferred && r->pc >= t->lo && r->pc < t->hi; }
static struct table table_around(const struct analysis *an, uint32_t pc) {
    struct table t = {pc, pc + 4u, 0, 0};
    for (uint32_t k = 0; k < an->out->ref_count; ++k) {
        const struct pv2_layout_ref *r = &an->ws->refs[k];
        if (!r->deferred) continue;
        if (r->pc == t.lo - 4u) t.lo -= 4u;
        else if (r->pc == t.hi) t.hi += 4u;
        else continue;
        k = UINT32_MAX;   /* from the start again */
    }
    return t;
}
static void count_table_users(const struct analysis *an, struct table *t, uint32_t count) {
    uint32_t lo = t[0].lo, hi = t[0].hi, j;
    for (j = 1; j < count; ++j) { if (t[j].lo < lo) lo = t[j].lo; if (t[j].hi > hi) hi = t[j].hi; }
    for (uint32_t i = 0; (i = next_lui(an->image->bytes, i, an->words - 1u, lo, hi)) < an->words - 1u; ++i)
        for (struct built b = built_from(i); next_built(an, &b); ) {
            const uint32_t a = kseg0(b.address);
            if (b.op > 46u) continue;
            for (j = 0; j < count; ++j) {
                if (a < t[j].lo || a >= t[j].hi) continue;
                const int s = find_func(an, image_pc(an->image, 4u * b.at));
                if (s >= 0 && !an->ws->funcs[s].live) ++t[j].dead; else ++t[j].live;
                break;
            }
        }
}
/* May something alive use the table? */
static int table_alive(const struct analysis *an, const struct table *t) {
    if (!t->live && t->dead) return 0;
    if ((t->live || t->dead) && !(an->unnamed && t->hi - t->lo < 12u)) return 1;
    /* No user to be seen: only the entry of a function can be used so. A pointer further in belongs to a jump table,
     * and code builds the address of that. Second pass: nor do entries count that a program has no name for (one word
     * in 1 MB of pictures is enough), and one or two pointers further in are numbers even where code reads them, as
     * no jump table is so short. */
    for (uint32_t k = 0; k < an->out->ref_count; ++k) {
        const struct pv2_layout_ref *r = &an->ws->refs[k];
        const struct pv2_layout_func *d = &an->ws->funcs[r->dst];
        if (in_table(r, t) && r->to == d->start && (!an->unnamed || t->live || d->name == UNNAMED || !inner_name(d->name))) return 1;
    }
    return 0;
}
/* Judge every table with what is alive now. Up to TABLES of them share a scan of the program: that is what takes time (about 1 s
 * for 1 MB on the PS1). Returns 1 if one is alive: its pointers count from now on. */
static int judge_tables(struct analysis *an) {
    enum { TABLES = 16 };
    struct table t[TABLES];
    struct pv2_layout_ref *const refs = an->ws->refs;
    const uint32_t count = an->out->ref_count;
    int changed = 0;
    for (uint32_t found = TABLES; found == TABLES; ) {
        uint32_t i, k;
        for (i = found = 0; i < count && found < TABLES; ++i) {
            if (refs[i].deferred != 1u) continue;
            t[found] = table_around(an, refs[i].pc);
            for (k = 0; k < count; ++k) if (in_table(&refs[k], &t[found])) refs[k].deferred = 2u;
            ++found;
        }
        if (!found) break;
        count_table_users(an, t, found);
        for (i = 0; i < found; ++i) {
            if (!table_alive(an, &t[i])) continue;
            for (k = 0; k < count; ++k) if (in_table(&refs[k], &t[i])) refs[k].deferred = 0;
            changed = 1;
        }
    }
    for (uint32_t i = 0; i < count; ++i) if (refs[i].deferred) refs[i].deferred = 1u;
    return changed;
}
static int is_call(const struct pv2_layout_ref *r, const struct pv2_layout_func *to) {
    return (r->kind == PV2_REF_J || r->kind == PV2_REF_JAL) && r->to == to->start;
}
static int from_dead(const struct analysis *an, const struct pv2_layout_ref *r) { return r->src >= 0 && !an->ws->funcs[r->src].live; }
static void find_live(struct analysis *an) {
    struct pv2_layout_func *const funcs = an->ws->funcs;
    struct pv2_layout_ref *const refs = an->ws->refs, *const end = refs + an->out->ref_count, *r;
    int changed;
    for (uint32_t i = 0; i < an->n; ++i) if (funcs[i].keep) funcs[i].live = 1;   /* the stream library */
    for (r = refs; r < end; ++r)
        if ((r->kind == PV2_REF_LITERAL && r->src < 0 && funcs[r->dst].hooked != HOOKED) || r->kind == PV2_REF_KUSEG_LITERAL) r->deferred = 1;
    do {
        changed = 0;
        for (r = refs; r < end; ++r) {
            struct pv2_layout_func *const d = &funcs[r->dst];
            if (r->deferred || from_dead(an, r)) continue;
            if (d->hooked == DRIVER) { d->hooked = is_call(r, d) ? HOOKED : 0; changed = 1; }   /* 0: used in another way: must stay, step 5 judges */
            if (!d->hooked && !d->live) d->live = changed = 1;
        }
    } while (changed || judge_tables(an));
}

/* Step 4: the calls of hooked functions. Any other use of one must be harmless. */
static int collect_calls(struct analysis *an) {
    struct pv2_layout_result *const out = an->out;
    for (uint32_t i = 0; i < out->ref_count; ++i) {
        const struct pv2_layout_ref *r = &an->ws->refs[i];
        const struct pv2_layout_func *d = &an->ws->funcs[r->dst];
        if (r->deferred || from_dead(an, r) || d->hooked != HOOKED) continue;
        if (is_call(r, d)) {
            if (out->call_count >= PV2_LAYOUT_MAX_CALLS) return overflow(an);
            out->calls[out->call_count++] = (struct pv2_layout_call){(r->pc & 0x1fffffu) >> 2,
                r->src < 0 && among_data(an->image, an->words, word_index(an->image, r->pc)), d->name & 0xfffu};
            continue;
        }
        /* A pointer to the entry reaches the replacement: the launcher puts "j <hook>" there. A word outside libcd that points
         * further in is a number, or the function's own jump table (step 2). */
        if (r->kind != PV2_REF_J && r->kind != PV2_REF_JAL && r->to == d->start) continue;
        if (r->kind == PV2_REF_LITERAL && r->src < 0) continue;
        return fail(out, PV2_LAYOUT_HOOKED_REFERENCE, d->name, r->pc);
    }
    for (uint32_t i = 0; i < out->ref_count; ++i) out->ignored_tables += an->ws->refs[i].deferred;
    return 0;
}

/* Step 5: the hooked functions, and whether every other live one can stay as it is. */
static void add_hooked(struct pv2_layout_result *out, const struct pv2_layout_func *f) {
    out->hooked[out->hooked_count++] = (struct pv2_layout_call){(f->start & 0x1fffffu) >> 2, 0, f->name & 0xfffu};
}
static int judge_live(struct analysis *an) {
    struct pv2_layout_result *const out = an->out;
    const struct pv2_layout_func *f, *const end = an->ws->funcs + an->n;
    for (f = an->ws->funcs; f < end; ++f) {
        if (f->hooked == HOOKED) {
            if (out->hooked_count >= PV2_LAYOUT_MAX_HOOKED) return overflow(an);
            add_hooked(out, f);
        }
        if (!f->live) continue;
        ++out->live_count;
        if (f->name == UNNAMED) {   /* like the game's own code */
            if (f->taken == CUSTOM) return custom_cd(out, f->start);
            continue;
        }
        const uint32_t copies = an->detected->count[f->name];
        if (!f->hooked && copies > 1u && plain_name(f->name)) continue;
        if (file_name(f->name) && !touches_io(an->image, f)) continue;
        if (an->hooked_names[f->name] && copies != 1u) return fail(out, PV2_LAYOUT_AMBIGUOUS_HOOK, f->name, f->start);
        if (f->keep ? touches_io(an->image, f) : !transparent(an, f)) return fail(out, PV2_LAYOUT_LIVE_UNSUPPORTED, f->name, f->start);
    }
    out->sure_hooked = out->hooked_count;
    for (f = an->ws->funcs; f < end; ++f)
        if (f->hooked == DRIVER && outside_name(f->name) && out->hooked_count < PV2_LAYOUT_MAX_HOOKED) add_hooked(out, f);
    return 0;
}

/* Step 5b: tables of the drive's registers (words 1F801800-3 or 1F8010B0-BF, in any segment). Only libcd code that is
 * replaced may use one; anything else is a CD driver that the hooks do not serve. Up to HW_TABLES of them share a
 * scan of the program: one scan for each took 45 s for 1 MB on the PS1. The first one with a bad user is reported,
 * with the first of those. */
enum { HW_TABLES = 64 };
struct hw_tables { uint32_t count, lo, hi; struct { uint32_t lo, hi, user; } at[HW_TABLES]; };
static uint32_t register_at(const pv2_image *image, uint32_t a) { return load(image_at(image, a)) & 0x1fffffffu; }
/* The tables from word i on; returns the word to go on with. */
static uint32_t find_hw_tables(const struct analysis *an, uint32_t i, struct hw_tables *t) {
    const pv2_image *const image = an->image;
    t->count = 0; t->lo = UINT32_MAX; t->hi = 0;
    for (; t->count < HW_TABLES && (i = next_word(image->bytes, i, an->words, 0x1ffff000u, 0x1f801000u)) < an->words; ++i) {
        const uint32_t w = load(image->bytes + 4u * i), segment = w >> 29, pc = image_pc(image, 4u * i);
        if ((segment != 4u && segment != 5u && segment) || !cd_register(w & 0x1fffffffu) || find_func(an, pc) >= 0) continue;
        uint32_t lo = pc;
        while (lo - image->base >= 4u && register_at(image, lo - 4u) - 0x1f801000u < 0x1000u) lo -= 4u;   /* the words before it, too */
        t->at[t->count].lo = lo; t->at[t->count].hi = pc + 4u; t->at[t->count++].user = 0;
        if (lo < t->lo) t->lo = lo;
        if (pc + 4u > t->hi) t->hi = pc + 4u;
    }
    return i;
}
/* The code at pc uses the entry at a. The stream library that stays may: it selects the data before each dma_execute, which is
 * hooked; with no transfer from the drive these writes do nothing. */
static void hw_table_user(const struct analysis *an, struct hw_tables *t, uint32_t a, uint32_t pc) {
    const int src = find_func(an, pc);
    if (src >= 0 && (!an->ws->funcs[src].live || an->ws->funcs[src].keep)) return;
    for (uint32_t j = 0; j < t->count; ++j) if (a >= t->at[j].lo && a < t->at[j].hi && !t->at[j].user) t->at[j].user = pc;
}
static void hw_users_by_lui(const struct analysis *an, struct hw_tables *t) {
    for (uint32_t i = 0; (i = next_lui(an->image->bytes, i, an->words - 1u, t->lo, t->hi)) < an->words - 1u; ++i)
        for (struct built b = built_from(i); next_built(an, &b); ) {
            const uint32_t a = kseg0(b.address), rt = (b.word >> 16) & 31u, pc = image_pc(an->image, 4u * b.at);
            if (b.op > 46u || a < t->lo || a >= t->hi || (b.reg == 28u && b.op < 10u)) continue;   /* the start-up code sets $gp */
            /* What counts is an address into the table, which may be indexed, and a load or store of an entry for the drive. Tables
             * with the registers of others, too (libpress: DMA, MDEC), are read directly for those. */
            const uint32_t entry = a & 3u ? 0 : register_at(an->image, a);
            if (b.op >= 32u && !((b.op == 35u || b.op == 43u) && cd_register(entry))) continue;
            if (b.op == 9u && numbers(an->image, an->words, b.at, rt)) continue;
            if (b.op == 35u && request_register(entry) && only_clears(an->image, an->words, b.at, rt)) continue;
            if (!in_check(pc)) hw_table_user(an, t, a, pc);
        }
}
/* The same through $gp, where a library built for small data has its tables: it loads an entry (lw rt,offset(gp)) and soon
 * accesses 0(rt). Other code may use $gp for its own ends. */
static void hw_users_by_gp(const struct analysis *an, struct hw_tables *t, uint32_t gp) {
    const pv2_image *const image = an->image;
    if (!gp || gp - 0x8000u >= t->hi || gp + 0x8000u <= t->lo) return;
    for (uint32_t i = 0; (i = next_word(image->bytes, i, an->words, 0xffe00003u, 0x8f800000u)) < an->words; ++i) {
        const uint32_t v = load(image->bytes + 4u * i), rt = (v >> 16) & 31u, a = gp + (uint32_t)(int32_t)(int16_t)(v & 0xffffu);
        if (a < t->lo || a >= t->hi || a & 3u || !cd_register(register_at(image, a))) continue;
        if (request_register(register_at(image, a)) && only_clears(image, an->words, i, rt)) continue;
        for (uint32_t m = i + 1u; m < an->words && m <= i + 8u; ++m) {
            const uint32_t x = load(image->bytes + 4u * m);
            if (x >> 31 && ((x >> 21) & 31u) == rt && !(x & 0xffffu)) { hw_table_user(an, t, a, image_pc(image, 4u * i)); break; }
            if (writes_reg(x, rt)) break;
        }
    }
}
static int judge_hw_tables(const struct analysis *an) {
    struct hw_tables t;
    uint32_t gp = NO_GP;
    for (uint32_t next = 0; next < an->words; ) {
        next = find_hw_tables(an, next, &t);
        if (!t.count) break;
        if (gp == NO_GP) gp = gp_value(an->image, an->words);
        hw_users_by_lui(an, &t);
        hw_users_by_gp(an, &t, gp);
        for (uint32_t j = 0; j < t.count; ++j) if (t.at[j].user) return custom_cd(an->out, t.at[j].user);
    }
    return 0;
}

/* Step 6: what is dead: the code, then the data that only such code uses. */
static void dead_code(const struct analysis *an) {
    const struct pv2_layout_func *f = an->ws->funcs, *const end = f + an->n;
    while (f < end) {
        if (!is_dead(f)) { ++f; continue; }
        const uint32_t start = f->start;
        uint32_t stop;
        do stop = f++->end; while (f < end && is_dead(f) && f->start == stop);
        add_range(an->out, start, stop);
    }
}

/* Library code on both sides of 256 KiB without the end of a function: the program keeps its start-up part behind its
 * data and later loads over it (Marvel vs. Capcom: CdSearchFile, 383 KiB). The smaller side is no room for anything.
 * Below that nothing is known to do so: Darkstalkers 3 (94 KiB) uses both sides and needs the room of both. */
static void start_part(const struct analysis *an) {
    struct pv2_layout_func *const f = an->ws->funcs;
    enum { APART = 0x40000 };
    for (uint32_t k = 1; k < an->n; ++k) {
        if ((int32_t)(f[k].start - f[k - 1u].end) < APART) continue;
        const uint32_t stop = word_index(an->image, f[k].start);
        uint32_t i = word_index(an->image, f[k - 1u].end), from;
        do { from = i; i = next_word(an->image->bytes, i, stop, ~0u, 0x03e00008u) + 1u; } while (i <= stop && i - from <= APART / 4u);
        if (i - from <= APART / 4u) continue;
        for (uint32_t j = f[k - 1u].end - f[0].start < f[an->n - 1u].end - f[k].start ? 0 : k, end = j ? an->n : k; j < end; ++j) f[j].taken = 1;
    }
}

/* unnamed: also with the functions between the known ones that have no name (add_unnamed). */
static void layout(const pv2_image *image, const struct pv2_libcd_workspace *dws,
                   const struct pv2_libcd_result *detected,
                   const uint8_t hooked_names[PV2_LIBCD_NAMES], const int unnamed,
                   struct pv2_layout_workspace *ws, struct pv2_layout_result *out) {
    out->status = PV2_LAYOUT_BAD_ARGUMENT;
    out->detail_name = out->detail_pc = 0;
    out->func_count = out->ref_count = out->call_count = out->live_count = 0;
    out->dead_start = out->dead_end = 0;
    out->dead_total = out->dead_ranges = out->range_count = 0;
    out->check_pc = 0;
    out->ignored_tables = out->hooked_count = 0;
    if (!image || !image->bytes || !dws || !detected || !hooked_names || !ws ||
        (image->base & 3u) || (image->size & 3u) || image->size > UINT32_MAX - image->base)
        return;
    if (detected->status != PV2_LIBCD_OK) { out->status = PV2_LAYOUT_DETECT_FAILED; return; }
    struct analysis an = {.image = image, .words = image_stored(image) / 4u, .detected = detected, .hooked_names = hooked_names,
                          .unnamed = unnamed, .ws = ws, .out = out};
    out->check_pc = find_check(image, an.words);
    if (collect_functions(&an, dws->accepted) || scan_references(&an)) return;
    find_live(&an);
    if (collect_calls(&an) || judge_live(&an) || judge_hw_tables(&an)) return;
    start_part(&an);
    dead_code(&an);
    dead_data(&an);
    out->status = PV2_LAYOUT_OK;
}

void pv2_libcd_layout(const pv2_image *image, const struct pv2_libcd_workspace *dws,
                      const struct pv2_libcd_result *detected,
                      const uint8_t hooked_names[PV2_LIBCD_NAMES],
                      struct pv2_layout_workspace *ws, struct pv2_layout_result *out) {
    if (!out) return;
    layout(image, dws, detected, hooked_names, 0, ws, out);
    if (out->status != PV2_LAYOUT_LIVE_UNSUPPORTED && out->status != PV2_LAYOUT_CUSTOM_CD && out->status != PV2_LAYOUT_AMBIGUOUS_HOOK &&
        out->status != PV2_LAYOUT_HOOKED_REFERENCE) return;
    const uint32_t status = out->status, name = out->detail_name, pc = out->detail_pc;
    layout(image, dws, detected, hooked_names, 1, ws, out);
    if (out->status != PV2_LAYOUT_OK) fail(out, (enum pv2_layout_status)status, name, pc);
}
