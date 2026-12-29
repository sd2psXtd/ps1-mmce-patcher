#include "libcd_layout.h"
#include "load_word.h"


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

/* The next instruction to look at for uses of register r, loaded at word i, after
 * the one at word k (k = i: the first one); `words`: the value is gone. An
 * unconditional jump is followed (code behind it is not reached: its registers hold
 * something else), after a call only the registers it keeps still count. */
static uint32_t follow(const pv2_image *image, uint32_t words, uint32_t i, uint32_t k, unsigned r) {
    uint32_t w = k ? load(image->bytes + 4u * (k - 1u)) : 0, pc = image_pc(image, 4u * k), to = 0;   /* k: its delay slot */
    if (w >> 26 == 2u) to = (pc & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
    else if (w >> 16 == 0x1000u) to = pc + ((uint32_t)(int32_t)(int16_t)(w & 0xffffu) << 2);
    if (to) {
        if (to >= image->base && to - image->base < image->size) return (uint32_t)(image_at(image, to) - image->bytes) / 4u;
        return k == i ? k + 1u : words;   /* data that decodes as a jump */
    }
    if ((w >> 26 == 3u || (w & 0xfc00003fu) == 9u || (w & 0xfc1e0000u) == 0x04100000u) && !(0x7cff0000u >> r & 1u)) return words;
    if ((w & 0xfc00003fu) == 8u && k != i) return words;
    return k + 1u;
}

/* The next word from p on that can matter to the reference scan outside libcd
 * ([lo, end) holds all of its functions): a J/JAL or an address in there, or
 * a LUI in reach of it or of the CD hardware. A few words more than that do no
 * harm. Of its own: this loop sees every word of the program. */
static const uint8_t *__attribute__((noinline)) next_reference(const uint8_t *p, const uint8_t *stop, uint32_t lo, uint32_t end) {
    for (const uint32_t span = end - lo; p < stop; p += 4) {
        uint32_t w = load(p);
        if ((w | 0x80000000u) - lo < span) break;   /* a KUSEG image: without bit 31 */
        if ((w << 6) - (lo << 4) < span << 4 && w >> 27 == 1u) break;
        if (w >> 26 == 15u && (lui_reaches(w, 0x1f8010b0u, 0x1f801804u) || lui_reaches(w, lo, end))) break;
    }
    return p;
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
        uint32_t w = load(image_at(image, pc)), op = w >> 26;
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

/* Sony's check for modified consoles in the games of 2000 and later: 794 instructions, the same in every one of
 * them but for addresses. It drives the CD controller by itself, which is why such a program is refused. But its first
 * function reads the region of the console's ROM, and on a European console ('E') it ends the check there, before the
 * first command. There the program runs as it is, check included. It is recognised as a whole or not at all, by a sum
 * that leaves out what the linker fills in. */
#ifndef CONSOLE_CHECK
#define CONSOLE_CHECK 0x22f1343bu
#endif
enum { CHECK_WORDS = 794 };
static int european_console;
static uint32_t check_pc;   /* where it is in this program; 0: nowhere, or the console is another one */
void pv2_libcd_layout_european(int on) { european_console = on != 0; }
static int in_check(uint32_t pc) { return check_pc && pc - check_pc < 4u * CHECK_WORDS; }
static void find_check(const pv2_image *image, uint32_t words) {
    check_pc = 0;
    if (!european_console) return;
    for (uint32_t i = 0; (i = next_word(image->bytes, i, words, 0xffe0ffffu, 0x3c00bfc8u)) < words && words - i >= CHECK_WORDS; ++i) {
        uint32_t h = 2166136261u;
        for (uint32_t k = i; k < i + CHECK_WORDS; ++k) {
            uint32_t w = load(image->bytes + 4u * k);
            const uint32_t op = w >> 26, base = w >> 21 & 31u;
            if (op >> 1 == 1u) w = op;                                                        /* j, jal */
            else if (op == 15u || (base && base != 29u && ((op >= 32u ? 0x7fffu : 0x2300u) >> (op & 31u) & 1u))) w >>= 16;   /* lui; addiu, ori, load, store */
            h = (h ^ w) * 16777619u;
        }
        if (h == CONSOLE_CHECK && (load(image->bytes + 4u * i + 4u) & 0xffffu) == 0xff52u) { check_pc = image_pc(image, 4u * i); return; }
    }
}

static void fail(struct pv2_layout_result *out, enum pv2_layout_status s, uint32_t name, uint32_t pc) {
    out->status = s; out->detail_name = name; out->detail_pc = pc;
}

/* The code between the known functions, cut behind every return: functions of the same library that no
 * signature covers. Whatever the game does not reach there does not count either (Resident Evil, Crash
 * Bandicoot in Europe: CdRead's own interrupt callback is unknown, the retry it calls is known). */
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
/* Data of libcd's driver: the names of the commands, texts of errors, tables of both and of the parameters of each
 * command (1 to 1.5 KB in most programs). Where the dead functions alone use it, it is as dead as they are. Only what
 * shows its own end counts: a text (to its NUL), a table of pointers to such texts or into dead functions (switch), at
 * most 32 numbers below 4 (one for each command). Whatever anything else points at, or behind it, stays. */
struct spots {
    const pv2_image *image; const struct pv2_layout_workspace *ws;
    uint32_t funcs, count, near;   /* near: bit n for the LUIs that reach a spot with n in their low bits */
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
    const pv2_image *image = s->image;
    uint32_t end = text_end(image, a), k, numbers_in = 0;
    const int table = !end;
    for (k = 0; k < s->count; ++k) if (s->at[k].start == a) return;
    if (k >= sizeof s->at / sizeof s->at[0] || a & 3u || a - image->base >= image->size - 256u || find_func(s->ws, s->funcs, a) >= 0) return;
    const int small = load(image_at(image, a)) < 4u;
    if (table) for (end = a; end - a < 128u; end += 4u) {
        const uint32_t w = load(image_at(image, end)), to = kseg0(w);
        const int f = find_func(s->ws, s->funcs, to);
        if (small ? w >= 4u : !text_end(image, to) && !(f >= 0 && is_dead(&s->ws->funcs[f]))) break;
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
        while (end > s->at[k].end) used(s, kseg0(load(image_at(s->image, end -= 4u))));
    }
}
static void dead_data(const pv2_image *image, uint32_t words, struct pv2_layout_workspace *ws, uint32_t n, struct pv2_layout_result *out) {
    _Static_assert(sizeof(struct spots) <= sizeof ws->refs, "room");
    struct spots *const s = (struct spots *)(void *)ws->refs;   /* the references are judged */
    uint32_t i, k;
    if (image->size < 1024u || !n) return;
    s->image = image; s->ws = ws; s->funcs = n; s->count = 0; s->near = 0;
    for (int dead = 1; dead >= 0; --dead) {   /* what the dead code uses; then the same without what anything else does */
        const uint32_t stop = dead ? (uint32_t)(image_at(image, ws->funcs[n - 1u].end) - image->bytes) / 4u : words;
        for (i = dead ? (uint32_t)(image_at(image, ws->funcs[0].start) - image->bytes) / 4u : 0;
             (i = next_word(image->bytes, i, stop, 0xfc000000u, 0x3c000000u)) < stop; ++i) {
            const uint32_t hi = load(image->bytes + 4u * i), reg = (hi >> 16) & 31u;
            if (!dead && !(s->near >> (hi & 31u) & 1u)) continue;
            const int f = find_func(ws, n, image_pc(image, 4u * i));
            if ((f >= 0 && is_dead(&ws->funcs[f])) != dead) continue;
            uint32_t left = 32u;
            for (uint32_t m = i; left-- && (m = follow(image, words, i, m, reg)) < words;) {
                const uint32_t v = load(image->bytes + 4u * m), op = v >> 26;
                if (((v >> 21) & 31u) == reg && (op == 8u || op == 9u || op == 13u || op >= 32u)) {
                    const uint32_t a = kseg0((hi << 16) + (op == 13u ? v & 0xffffu : (uint32_t)(int32_t)(int16_t)(v & 0xffffu)));
                    if (dead) add_spot(s, a); else used(s, a);
                }
                if (writes_reg(v, reg)) break;
            }
        }
    }
    for (i = 0; i < s->count; i = k) {
        uint32_t end = s->at[i].end;
        for (k = i + 1u; k < s->count && s->at[k].start <= end; ++k) if (s->at[k].end > end) end = s->at[k].end;
        /* The first numbers of the library's data, behind the addresses of the registers, stay if a list that is still empty lies before
         * those: Skullmonkeys writes that far over the end of its own. */
        const uint8_t *const p = image_at(image, s->at[i].start);
        const int behind = p - image->bytes >= 128 && load(p - 4) == 0x1f801803u && !(load(p - 20) | load(p - 40) | load(p - 72) | load(p - 128));
        if (end - s->at[i].start >= (behind ? 132u : 64u)) add_range(out, s->at[i].start, end);
    }
}

static void layout(const pv2_image *image, const struct pv2_libcd_workspace *dws,
                   const struct pv2_libcd_result *detected,
                   const uint8_t hooked_names[PV2_LIBCD_NAMES], const int unnamed,
                   struct pv2_layout_workspace *ws, struct pv2_layout_result *out) {
    uint32_t i, j, n = 0, words, at;
    int changed;
    out->status = PV2_LAYOUT_BAD_ARGUMENT;
    out->detail_name = out->detail_pc = 0;
    out->func_count = out->ref_count = out->call_count = out->live_count = 0;
    out->dead_start = out->dead_end = 0;
    out->dead_total = out->dead_ranges = out->range_count = 0;
    out->ignored_tables = out->hooked_count = 0;
    if (!image || !image->bytes || !dws || !detected || !hooked_names || !ws ||
        (image->base & 3u) || (image->size & 3u) || image->size > UINT32_MAX - image->base)
        return;
    if (detected->status != PV2_LIBCD_OK) { out->status = PV2_LAYOUT_DETECT_FAILED; return; }
    words = image_stored(image) / 4u;
    find_check(image, words);

    /* 1. Function list from accepted bodies. A conflicted name is still a
     * known libcd body; it can never be hooked but may be dead. Several copies
     * of a function (libcd linked twice; libds has some of them) are all hooked,
     * but the driver has one state: it must be there once. Identical
     * ranges accepted under several names merge into one unhookable body. */
    for (i = 0; i < detected->accepted_count; ++i) {
        const struct pv2_libcd_accept *a = &dws->accepted[i];
        struct pv2_layout_func f;
        uint32_t k, merged = 0;
        f.start = a->address; f.end = a->address + 4u * a->words; f.name = a->name;
        const uint32_t copies = detected->count[a->name];
        f.hooked = !hooked_names[a->name] || !copies || copies == UINT32_MAX ? 0 :
                   driver_name(a->name) ? (copies == 1u ? DRIVER : 0) : copies == 1u || !plain_name(a->name) ? HOOKED : 0;
        f.live = 0; f.taken = 0;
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
    if (unnamed) n = add_unnamed(image, ws, n);
    out->func_count = n;

    /* 2. Reference scan. at: the first function that ends after pc. */
    const uint32_t libcd_lo = n ? ws->funcs[0].start : 0, libcd_end = n ? ws->funcs[n - 1u].end : 0;
    for (i = 0, at = 0; i < words; ++i) {
        uint32_t pc = image_pc(image, 4u * i);
        while (at < n && ws->funcs[at].end <= pc) ++at;
        if (at == n || pc < ws->funcs[at].start) {   /* up to the next function, or word that matters */
            uint32_t to = at == n ? words : (uint32_t)(image_at(image, ws->funcs[at].start) - image->bytes) / 4u;
            i = (uint32_t)(next_reference(image->bytes + 4u * i, image->bytes + 4u * to, libcd_lo, libcd_end) - image->bytes) / 4u;
            if (i == words) break;
            pc = image_pc(image, 4u * i);
        }
        uint32_t w = load(image->bytes + 4u * i), op = w >> 26;
        int src = at < n && ws->funcs[at].start <= pc ? (int)at : -1, dst;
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
            /* a pointer only if it can have a symbol there: nobody but libcd knows its inner functions */
            if (unnamed && lit && (dst = find_func(ws, n, lit)) >= 0 && ws->funcs[dst].name != UNNAMED && inner_name(ws->funcs[dst].name)) lit = 0;
            /* ... and one further in is part of a jump table: beside another one (sll v0,v0,2 is 0x21080, hundreds of times: Sol Divide) */
            if (lit && (dst = find_func(ws, n, lit)) >= 0 && lit != ws->funcs[dst].start &&
                (!i || i + 1u == words || (load(image->bytes + 4u * i - 4u) - w + 4096u > 8192u && load(image->bytes + 4u * i + 4u) - w + 4096u > 8192u))) lit = 0;
            lkind = PV2_REF_KUSEG_LITERAL;
        }
        if (lit && (dst = find_func(ws, n, lit)) >= 0 && dst != src) {
            if (!add_ref(ws, out, pc, lit, src, dst, lkind)) goto overflow;
            /* Actua Pool looks for its files at the start and then puts a table there: a pointer to it alone, not one of
             * a list of functions (Castlevania) */
            if (i && ws->funcs[dst].name == PV2_LIBCD_CdSearchFile && load(image->bytes + 4u * (i - 1u)) >> 24 != 0x80u) ws->funcs[dst].taken = 1;
        }
        if (op == 2u || op == 3u) {
            uint32_t t = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
            /* Linked code jumps to exact KSEG0 RAM; a target in a mirror
             * (0x802...-0x807...) is data that decodes as J/JAL. */
            if (t < 0x80200000u && (dst = find_func(ws, n, kseg0(t))) >= 0 && !(unnamed && src < 0 && among_data(image, words, i)) &&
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
        } else if (op == 15u && rt &&
                   (lui_reaches(w, 0x1f8010b0u, 0x1f801804u) || (n && lui_reaches(w, ws->funcs[0].start, ws->funcs[n - 1u].end)))) {
            /* LUI rt, hi: follow consumers of rt until it is overwritten or
             * the window closes. */
            uint32_t hi = (w & 0xffffu) << 16, left = 32u;
            for (uint32_t k = i; left-- && (k = follow(image, words, i, k, rt)) < words;) {
                uint32_t v = load(image->bytes + 4u * k), vop = v >> 26;
                if (((v >> 21) & 31u) == rt &&
                    (vop == 8u || vop == 9u || vop == 13u || (vop >= 32u && vop <= 46u) ||
                     vop == 50u || vop == 58u)) {
                    uint32_t a = vop == 13u ? (hi | (v & 0xffffu))
                                            : hi + (uint32_t)(int32_t)(int16_t)(v & 0xffffu);
                    uint32_t ka = kseg0(a), phys = a & 0x1fffffffu;
                    /* Custom CD driver: CD controller (1F801800-3) or DMA3
                     * (1F8010B0-BF) addressed from code outside libcd. */
                    if (cd_register(phys) && !in_check(image_pc(image, 4u * k)) && !(v >> 26 == 40u && !((v >> 16) & 31u) && request_register(phys))) {
                        const int in = find_func(ws, n, image_pc(image, 4u * k));
                        if (in < 0) {
                            fail(out, PV2_LAYOUT_CUSTOM_CD, 0xffffffffu, image_pc(image, 4u * k));
                            return;
                        }
                        if (ws->funcs[in].name == UNNAMED) ws->funcs[in].taken = CUSTOM;   /* step 5 */
                    }
                    /* (An odd address is a number: 0x20943, what the movie library writes to the bus controller. Sol Divide lies there.) */
                    if (!(ka & 3u) && (dst = find_func(ws, n, ka)) >= 0) {
                        int csrc = find_func(ws, n, image_pc(image, 4u * k));
                        /* Outside libcd only an entry has a symbol, as for
                         * J/JAL above. An address further in is a number (a
                         * factor such as 0x80020009; 0x7efe8 in a KUSEG image)
                         * or a table's address less the smallest index; or the
                         * game changes the function there: it may stay
                         * replaced or dead, but its place is not free. The
                         * same with the start of one that only its own file
                         * can name: the end of the code before it (a loop
                         * copies a BIOS patch up to there: Ninja), and with
                         * a store: no call (Rescue Shot clears 0x1910c). */
                        if (csrc < 0 && (ka != ws->funcs[dst].start ||
                                         (unnamed && (static_name(ws->funcs[dst].name) || (vop >= 40u && vop <= 46u))))) {
                            if (!(vop >= 32u && vop <= 38u) && !(kuseg_image && a < 0x00200000u))
                                ws->funcs[dst].taken = 1;
                        } else if (!add_ref(ws, out, image_pc(image, 4u * k), ka, csrc, dst, PV2_REF_ADDR))
                            goto overflow;
                    }
                }
                if (writes_reg(v, rt)) break;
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
        if ((r->kind == PV2_REF_LITERAL && r->src < 0 && ws->funcs[r->dst].hooked != HOOKED) || r->kind == PV2_REF_KUSEG_LITERAL)
            r->deferred = 1;
    }
    do {
        changed = 0;
        for (i = 0; i < out->ref_count; ++i) {
            struct pv2_layout_ref *r = &ws->refs[i];
            struct pv2_layout_func *d = &ws->funcs[r->dst];
            if (r->src >= 0 && !ws->funcs[r->src].live) continue;
            if (d->hooked == DRIVER && !r->deferred) {
                if ((r->kind == PV2_REF_J || r->kind == PV2_REF_JAL) && r->to == d->start) d->hooked = HOOKED;
                else d->hooked = 0;   /* used in another way: must stay, step 5 judges */
                changed = 1;
            }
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
                uint32_t all_lo = t_lo[0], all_hi = t_hi[0];
                for (j = 1; j < nt; ++j) {
                    if (t_lo[j] < all_lo) all_lo = t_lo[j];
                    if (t_hi[j] > all_hi) all_hi = t_hi[j];
                }
                for (k = 0; (k = next_lui(image->bytes, k, words - 1u, all_lo, all_hi)) < words - 1u; ++k) {
                    uint32_t w = load(image->bytes + 4u * k);
                    unsigned reg = (w >> 16) & 31u;
                    uint32_t left = 32u;
                    for (m = k; left-- && (m = follow(image, words, k, m, reg)) < words;) {
                        uint32_t v = load(image->bytes + 4u * m), vop = v >> 26;
                        if (((v >> 21) & 31u) == reg &&
                            (vop == 8u || vop == 9u || vop == 13u || (vop >= 32u && vop <= 46u))) {
                            uint32_t a = kseg0(vop == 13u ? (((w & 0xffffu) << 16) | (v & 0xffffu))
                                                         : ((w & 0xffffu) << 16) +
                                                           (uint32_t)(int32_t)(int16_t)(v & 0xffffu));
                            for (j = 0; j < nt; ++j) {
                                if (a < t_lo[j] || a >= t_hi[j]) continue;
                                int s = find_func(ws, n, image_pc(image, 4u * m));
                                if (s >= 0 && !ws->funcs[s].live) ++t_dead[j]; else ++t_live[j];
                                break;
                            }
                        }
                        if (writes_reg(v, reg)) break;
                    }
                }
                for (j = 0; j < nt; ++j) {
                    if (!(t_live[j] || !t_dead[j])) continue;
                    /* No visible user and only interior targets: data that
                     * happens to hold code addresses. An interior address is
                     * only a jump-table entry, and a jump table's owner
                     * builds the table address in code (seen above); only
                     * entries (function pointers) can be used invisibly.
                     * Second pass: the entries of functions a program has no
                     * name for do not count (one word in 1 MB of pictures is
                     * enough), and one or two interior addresses are numbers
                     * even where code reads them: no jump table is so short. */
                    if ((!t_live[j] && !t_dead[j]) || (unnamed && t_hi[j] - t_lo[j] < 12u)) {
                        int entry = 0;
                        for (k = 0; k < out->ref_count && !entry; ++k)
                            if (ws->refs[k].deferred && ws->refs[k].pc >= t_lo[j] && ws->refs[k].pc < t_hi[j] &&
                                ws->refs[k].to == ws->funcs[ws->refs[k].dst].start &&
                                (!unnamed || t_live[j] || ws->funcs[ws->refs[k].dst].name == UNNAMED || !inner_name(ws->funcs[ws->refs[k].dst].name)))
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
        if (d->hooked != HOOKED) continue;
        if (r->deferred) continue;   /* KUSEG literal in a table proven dead / unused */
        if ((r->kind == PV2_REF_J || r->kind == PV2_REF_JAL) && r->to == d->start) {
            if (out->call_count >= PV2_LAYOUT_MAX_CALLS) goto overflow;
            out->calls[out->call_count++] = (struct pv2_layout_call){(r->pc & 0x1fffffu) >> 2,
                r->src < 0 && among_data(image, words, (uint32_t)(image_at(image, r->pc) - image->bytes) / 4u), d->name & 0xfffu};
            continue;
        }
        /* An address of a hooked function's entry (function pointer, e.g. a
         * callback table): the launcher keeps every replaced function's
         * first 8 bytes as "j <hook>" (entry jumps), so such a pointer
         * reaches the replacement. Interior references still refuse. */
        if (r->to == d->start && r->kind != PV2_REF_J && r->kind != PV2_REF_JAL) continue;
        /* A word outside libcd with an address further in: a number, or the
         * function's own jump table, as in step 2. */
        if (r->kind == PV2_REF_LITERAL && r->src < 0) continue;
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
        if (f->hooked == HOOKED) {
            if (out->hooked_count >= PV2_LAYOUT_MAX_HOOKED) goto overflow;
            out->hooked[out->hooked_count++] = (struct pv2_layout_call){(f->start & 0x1fffffu) >> 2, 0, f->name & 0xfffu};
        }
        if (!f->live) continue;
        ++out->live_count;
        if (f->name == UNNAMED) {   /* like the game's own code */
            if (f->taken != CUSTOM) continue;
            fail(out, PV2_LAYOUT_CUSTOM_CD, 0xffffffffu, f->start); return;
        }
        if (!f->hooked && detected->count[f->name] > 1 && plain_name(f->name)) continue;
        if (file_name(f->name) && !touches_io(image, f)) continue;
        if (hooked_names[f->name] && detected->count[f->name] != 1) {
            fail(out, PV2_LAYOUT_AMBIGUOUS_HOOK, f->name, f->start); return;
        }
        if (f->keep ? touches_io(image, f) : !transparent(image, ws, n, f)) {
            fail(out, PV2_LAYOUT_LIVE_UNSUPPORTED, f->name, f->start);
            return;
        }
    }

    out->sure_hooked = out->hooked_count;
    for (i = 0; i < n; ++i)
        if (ws->funcs[i].hooked == DRIVER && outside_name(ws->funcs[i].name) && out->hooked_count < PV2_LAYOUT_MAX_HOOKED)
            out->hooked[out->hooked_count++] = (struct pv2_layout_call){(ws->funcs[i].start & 0x1fffffu) >> 2, 0, ws->funcs[i].name & 0xfffu};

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
        uint32_t h_lo[HW_TABLES], h_hi[HW_TABLES], h_fail[HW_TABLES], nh, k, m, next = 0, gp = NO_GP;
        while (next < words) {
            uint32_t span_lo = 0xffffffffu, span_hi = 0;
            nh = 0;
            for (i = next; nh < HW_TABLES && (i = next_word(image->bytes, i, words, 0x1ffff000u, 0x1f801000u)) < words; ++i) {
                uint32_t w = load(image->bytes + 4u * i), phys = w & 0x1fffffffu, lo, hi;
                if (!((w >> 29) == 4u || (w >> 29) == 5u || (w >> 29) == 0u)) continue;
                if (!cd_register(phys)) continue;
                if (find_func(ws, n, image_pc(image, 4u * i)) >= 0) continue;   /* inside code we replace */
                lo = image_pc(image, 4u * i);
                hi = lo + 4u;
                while (lo - image->base >= 4u) {   /* extend over neighbouring words: the table */
                    uint32_t v = load(image_at(image, lo - 4u)) & 0x1fffffffu;
                    if (v < 0x1f801000u || v >= 0x1f802000u) break;
                    lo -= 4u;
                }
                h_lo[nh] = lo; h_hi[nh] = hi; h_fail[nh] = 0; ++nh;
                if (lo < span_lo) span_lo = lo;
                if (hi > span_hi) span_hi = hi;
            }
            next = i;
            if (!nh) break;
            for (k = 0; (k = next_lui(image->bytes, k, words - 1u, span_lo, span_hi)) < words - 1u; ++k) {
                uint32_t lw = load(image->bytes + 4u * k);
                unsigned reg = (lw >> 16) & 31u;
                uint32_t left = 32u;
                for (m = k; left-- && (m = follow(image, words, k, m, reg)) < words;) {
                    uint32_t v = load(image->bytes + 4u * m), vop = v >> 26;
                    if (((v >> 21) & 31u) == reg && !(reg == 28u && (vop == 8u || vop == 9u)) &&   /* the start-up code sets $gp */
                        (vop == 8u || vop == 9u || vop == 13u || (vop >= 32u && vop <= 46u))) {
                        uint32_t a = vop == 13u ? (((lw & 0xffffu) << 16) | (v & 0xffffu))
                                                : ((lw & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(v & 0xffffu);
                        /* Counts: forming an address into the table (it may be
                         * indexed), or a direct load/store of a CD / DMA3 entry.
                         * Shared register tables (libpress: DMA0-3, MDEC, DPCR)
                         * are read directly for their other entries. */
                        uint32_t ka = kseg0(a);
                        if (ka >= span_lo && ka < span_hi) {
                            uint32_t entry = ka & 3u ? 0 : load(image_at(image, ka)) & 0x1fffffffu;
                            int src = -2;
                            if (!(vop == 8u || vop == 9u || vop == 13u ||
                                  ((vop == 35u || vop == 43u) && cd_register(entry))))   /* a pointer is a word */
                                goto next_m;
                            if (vop == 9u && numbers(image, words, m, (v >> 16) & 31u)) goto next_m;
                            if (vop == 35u && request_register(entry) && only_clears(image, words, m, (v >> 16) & 31u)) goto next_m;
                            for (j = 0; j < nh; ++j) {
                                if (ka < h_lo[j] || ka >= h_hi[j] || h_fail[j]) continue;
                                if (src == -2) src = find_func(ws, n, image_pc(image, 4u * m));
                                /* the kept stream library selects / requests data on
                                 * the CD controller before each (hooked) dma_execute;
                                 * with no CD transfer those writes do nothing */
                                if ((src < 0 && !in_check(image_pc(image, 4u * m))) || (src >= 0 && ws->funcs[src].live && !ws->funcs[src].keep))
                                    h_fail[j] = image_pc(image, 4u * m);
                            }
                        }
                    }
                next_m:
                    if (writes_reg(v, reg)) break;
                }
            }
            /* The same through $gp, where a library built for small data has its tables: it loads an
             * entry (lw rt,offset(gp)) and soon accesses 0(rt). Other code may use $gp for its own ends. */
            if (gp == NO_GP) gp = gp_value(image, words);
            if (gp && gp - 0x8000u < span_hi && gp + 0x8000u > span_lo)
                for (k = 0; (k = next_word(image->bytes, k, words, 0xffe00003u, 0x8f800000u)) < words; ++k) {
                    uint32_t v = load(image->bytes + 4u * k), ka = gp + (uint32_t)(int32_t)(int16_t)(v & 0xffffu), used = 0;
                    if (ka < span_lo || ka >= span_hi || ka & 3u || !cd_register(load(image_at(image, ka)) & 0x1fffffffu)) continue;
                    int src = find_func(ws, n, image_pc(image, 4u * k));
                    if (src >= 0 && (!ws->funcs[src].live || ws->funcs[src].keep)) continue;
                    if (request_register(load(image_at(image, ka)) & 0x1fffffffu) && only_clears(image, words, k, (v >> 16) & 31u)) continue;
                    for (m = k + 1u; m < words && m <= k + 8u && !used; ++m) {
                        uint32_t x = load(image->bytes + 4u * m);
                        used = x >> 31 && ((x >> 21) & 31u) == ((v >> 16) & 31u) && !(x & 0xffffu);
                        if (writes_reg(x, (v >> 16) & 31u)) break;
                    }
                    for (j = 0; j < nh && used; ++j)
                        if (ka >= h_lo[j] && ka < h_hi[j] && !h_fail[j]) h_fail[j] = image_pc(image, 4u * k);
                }
            for (j = 0; j < nh; ++j)
                if (h_fail[j]) { fail(out, PV2_LAYOUT_CUSTOM_CD, 0xffffffffu, h_fail[j]); return; }
        }
    }

    /* 6. What is dead: the ranges of code, then the data that only such code uses. */
    for (i = 0; i < n; ) {
        uint32_t start = ws->funcs[i].start, end = ws->funcs[i].end;
        if (!is_dead(&ws->funcs[i])) { ++i; continue; }
        j = i + 1u;
        while (j < n && is_dead(&ws->funcs[j]) && ws->funcs[j].start == end) { end = ws->funcs[j].end; ++j; }
        add_range(out, start, end);
        i = j;
    }
    dead_data(image, words, ws, n, out);
    out->status = PV2_LAYOUT_OK;
    return;
overflow:
    fail(out, PV2_LAYOUT_OVERFLOW, 0, 0);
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
