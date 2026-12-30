/* SPDX-License-Identifier: MIT */
#include "image_facts.h"
#include "load_word.h"

static pv2_image image_of(const struct pv2_program *p) { return (pv2_image){p->data, p->size, p->base, p->hole_at, p->hole}; }
static uint32_t word_at(const pv2_image *im, uint32_t a) { return load(image_at(im, a)); }
static uint32_t jump_target(uint32_t pc, uint32_t w) { return ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2); }

/* libetc's ResetCallback, for the resident's CdInit (payload/v2_sdk.c). The original CdInit calls it two functions
 * down (CdReset, CD_init), after puts and printf. It is the fourth entry of libetc's table: lui v0; lw v0,..(v0);
 * addiu sp,sp,-24; sw ra,16(sp); lw v0,12(v0). */
static uint32_t reset_callback(const pv2_image *im, uint32_t function, unsigned deeper) {
    for (unsigned level = 0; level <= deeper; ++level)
        for (uint32_t pc = function; pc >= im->base && pc - im->base < im->size - 20u && pc < function + 1024u; pc += 4u) {
            uint32_t w = word_at(im, pc), to = jump_target(pc, w);
            if (w == 0x03e00008u) break;                                 /* jr ra */
            if (w >> 26 != 3u || to < im->base || to - im->base >= im->size - 20u) continue;
            if (level) { if ((to = reset_callback(im, to, level - 1u)) != 0) return to; }
            else if (word_at(im, to) >> 16 == 0x3c02u && word_at(im, to + 4u) >> 16 == 0x8c42u && word_at(im, to + 8u) == 0x27bdffe8u &&
                     word_at(im, to + 12u) == 0xafbf0010u && word_at(im, to + 16u) == 0x8c42000cu) return to;
        }
    return 0;
}

/* A library on libcd's driver (libds) stores its callbacks in the driver's variables CD_cbsync and
 * CD_cbready, side by side. The driver's wait loops call them through a pointer, CD_cbready first
 * (interrupt bit 2, then bit 1). The address of CD_cbsync; 0: not found. */
static uint32_t callback_slots(const pv2_image *im, uint32_t function) {
    uint32_t high[32] = {0}, from[32] = {0}, first = 0;
    for (uint32_t pc = function; pc - im->base < im->size && pc < function + 1024u; pc += 4u) {
        const uint32_t w = word_at(im, pc), rs = (w >> 21) & 31u, rt = (w >> 16) & 31u, op = w >> 26;
        if (w == 0x03e00008u) break;                                 /* jr ra */
        if (op == 15u) high[rt] = w << 16;
        else if (op == 35u) { from[rt] = high[rs] ? high[rs] + (uint32_t)(int32_t)(int16_t)w : 0; high[rt] = 0; }
        else if ((w & 0xfc00003fu) == 9u && from[rs]) {              /* jalr */
            if (first) return from[rs] + 4u == first ? from[rs] : 0;
            first = from[rs];
        }
    }
    return 0;
}

/* The variable that CdSyncCallback or CdReadyCallback puts its argument in: "lui; sw a0". 0: not found. */
static uint32_t kept_in(const pv2_image *im, const struct pv2_libcd_result *found, uint32_t name) {
    uint32_t high = 0, pc = found->address[name];
    for (const uint32_t end = pc + 40u; found->count[name] == 1 && pc < end && pc - im->base < im->size; pc += 4u) {
        const uint32_t w = word_at(im, pc);
        if (w >> 26 == 15u) high = w << 16;
        else if (high && (w >> 16 & 0xfc1fu) == 0xac04u) return high + (uint32_t)(int32_t)(int16_t)w;
    }
    return 0;
}
/* Code that stays makes this address: "lui; addiu, lw or sw". */
static uint32_t named(const pv2_image *im, const uint32_t *w, uint32_t words, const struct pv2_layout_result *layout, uint32_t a) {
    for (uint32_t i = 0; (i = next_word((const uint8_t *)w, i, words, 0xffe0ffffu, 0x3c000000u | (a + 0x8000u) >> 16)) < words; ++i)
        for (uint32_t k = i + 1u; k < words && k < i + 6u; ++k) {
            const uint32_t pc = image_pc(im, 4u * k);
            uint32_t r = 0;
            if ((w[k] >> 21 & 31u) != (w[i] >> 16 & 31u) || (w[k] ^ a) & 0xffffu) continue;
            while (r < layout->range_count && pc - layout->ranges[r].start >= layout->ranges[r].end - layout->ranges[r].start) ++r;
            if (r == layout->range_count) return 1;
        }
    return 0;
}

/* libds: the word that is 1 while a DsRead runs (Psy-Q 4.1 to 4.7); 0: none. DsRead loads it
 * first of all, then stores size, buffer and count 32, 28 and 24 bytes below it. */
static uint32_t ds_reading(const uint32_t *w, uint32_t words) {
    for (uint32_t i = 24; (i = next_word((const uint8_t *)w, i, words, 0xffffffffu, 0xae14ffe8u)) < words; ++i) {
        if (w[i - 2u] != 0xae13ffe4u || w[i - 3u] != 0xae02ffe0u) continue;
        for (uint32_t k = i - 1u; k > i - 24u; --k)
            if (w[k] >> 16 == 0x2610u && w[k - 1u] >> 16 == 0x3c10u)
                return (w[k - 1u] << 16) + (uint32_t)(int32_t)(int16_t)w[k];
    }
    return 0;
}

/* The other half of StCdInterrupt, for the end of its DMA. The tables lack it for some versions of the movie library
 * (one in eight of the programs that have it). It is what CdRead2 passes to CdDataCallback; 0: not found. */
static uint32_t data_ready(const pv2_image *im, const struct pv2_libcd_result *found) {
    const uint32_t function = found->address[PV2_LIBCD_CdRead2], callee = found->address[PV2_LIBCD_CdDataCallback];
    if (found->count[PV2_LIBCD_CdRead2] != 1 || found->count[PV2_LIBCD_CdDataCallback] != 1) return 0;
    uint32_t high = 0, at = 0, call = 0;
    for (uint32_t pc = function; pc - im->base < im->size && pc < function + 256u; pc += 4u) {
        const uint32_t w = word_at(im, pc);
        if (w >> 16 == 0x3c04u) { high = w << 16; at = 0; }             /* lui a0 */
        else if (w >> 16 == 0x2484u && !at) at = pv2_kuseg_fold(high + (uint32_t)(int32_t)(int16_t)w);   /* addiu a0,a0 */
        if (call) return !(at & 3u) && at >= im->base && at - im->base < im->size ? at : 0;   /* that was the delay slot */
        if (w == 0x03e00008u) break;                                 /* jr ra */
        call = w >> 26 == 3u && jump_target(pc, w) == callee;
    }
    return 0;
}

/* Psy-Q BIOS call stubs of the functions looked at below, found in one pass: "li t2,table; jr t2; li t1,fn", or each
 * register with "and rt,rt,zero; ori rt,rt,n", the last one in front of the jump or behind it. */
enum { STUBS = 32 };
struct stub { uint32_t at; uint8_t table, fn; };
static uint32_t find_stubs(const uint32_t *w, uint32_t words, struct stub *out) {
    uint32_t n = 0;
    for (uint32_t i = 1; (i = next_word((const uint8_t *)w, i, words - 1u, 0xffffffffu, 0x01400008u)) < words - 1u; ++i) {   /* jr $t2 */
        uint32_t x = w[i + 1u], fn = 0xffffu, table = 0, first = i;
        if (x >> 16 == 0x2409u || x >> 16 == 0x3529u) fn = x & 0xffffu;
        for (uint32_t k = i; k && i - k < 4u && x != 0x01405024u && x >> 16 != 0x240au;) {   /* and t2,t2,zero or li t2 is the first */
            x = w[--k];
            if (x >> 16 == 0x240au || x >> 16 == 0x354au) table = x & 0xffffu;
            else if ((x >> 16 == 0x2409u || x >> 16 == 0x3529u) && fn == 0xffffu) fn = x & 0xffffu;
            else if (x != 0x01405024u && x != 0x01204824u) break;
            first = k;
        }
        if (table == 0xa0u ? fn - 0x41u > 2u && fn != 0x34u && fn != 0x51u && fn != 0x71u && fn != 0x72u && fn != 0x9cu
                           : (table != 0xb0u || (fn && fn != 8u)) && (table != 0xc0u || (fn != 2u && fn != 8u))) continue;
        if (n == STUBS) return STUBS + 1u;
        out[n++] = (struct stub){first, (uint8_t)table, (uint8_t)fn};
    }
    return n;
}
/* The next J/JAL to a stub from word k; `words` if none. */
static uint32_t next_call(const uint32_t *w, uint32_t k, uint32_t words, uint32_t stub) {
    return next_word((const uint8_t *)w, k, words, 0xfbffffffu, 0x08000000u | ((stub >> 2) & 0x03ffffffu));
}
static void kernel_cut(struct pv2_image_facts *f, uint32_t start, uint32_t end, uint32_t exact) {
    for (uint32_t i = 0; i < f->kernel_cuts; ++i)
        if (f->kernel_cut[i].start == start && f->kernel_cut[i].end == end && f->kernel_cut[i].exact == exact) return;
    if (f->kernel_cuts == PV2_FACTS_KERNEL_CUTS) {
        f->kernel_cuts = 1; f->kernel_cut[0] = (struct pv2_kernel_cut){0x80000000u, 0x80010000u, 0};
        return;
    }
    f->kernel_cut[f->kernel_cuts++] = (struct pv2_kernel_cut){start, end, exact};
}
/* What a call passes in register *reg: the constant made for it in front of the call or in its delay slot, *reg is 0 then.
 * Else *at is where the search ended: at something else that sets or loses *reg, or at the first instruction of the function. */
static uint32_t argument(const uint32_t *w, uint32_t words, uint32_t call, uint32_t *reg, uint32_t *at) {
    uint32_t value = 0, r = *reg, k = w[call] >> 26 == 0x2bu ? call - 1u : call + 1u;   /* or what a store stores */
    for (; r && k < words; k = k > call ? call - 1u : k - 1u) {
        const uint32_t x = w[k], op = x >> 26;
        if (k < call && (x >> 15 == 0x4f7bu || (r < 16u && k && w[k - 1u] >> 26 == 3u))) break;   /* addiu sp,sp,-n; a call: it keeps s0 to s7 */
        if ((x >> (op ? 16 : 11) & 31u) != r || (op && op - 8u >= 8u && op >> 3 != 4u)) continue;   /* does not set it */
        if (op == 15u) { value += x << 16; r = 0; }
        else if (op == 9u || op == 13u) { value += op == 9u ? (uint32_t)(int32_t)(int16_t)x : x & 0xffffu; r = x >> 21 & 31u; }
        else if ((x & 0xfc1f07ffu) == 0x21u) r = x >> 21 & 31u;      /* move */
        else break;
    }
    *reg = r; *at = k;
    return value;
}
/* Handlers of events that the kernel calls itself (OpenEvent with EvMdINTR: timers mostly) run with the kernel's $gp:
 * 0x8000f440 in the first BIOS versions, 0x8000f450 in all others. A handler compiled with small data then uses the
 * kernel's memory there instead of the program's own (Battle Stations' timer). 1 disc in 17 has one. */
#define KERNEL_GP 0x8000f440u
struct reach { uint32_t low, high; };   /* one for each KB of 0x80008000-0x8000ffff */
static void kernel_gp_use(const pv2_image *im, struct reach *r, uint32_t function, uint32_t deeper) {
    enum { LONGEST = 4096 };
    if (function & 3u || function - im->base >= im->size) return;
    const uint8_t *p = image_at(im, function), *end = im->bytes + image_stored(im);
    if (!load(p)) return;                                            /* not a function: a table that is filled later */
    if (end - p > LONGEST) end = p + LONGEST;
    for (uint32_t w = 0, ends = 0; ends < 2u && p < end; ends += ends || w == 0x03e00008u, p += 4) {   /* with the delay slot of jr ra */
        w = load(p);
        if (w >> 16 == 0x3c1cu) return;                              /* it sets its own */
        if (w >> 26 == 3u && deeper) kernel_gp_use(im, r, jump_target(0x80000000u, w), deeper - 1u);
        if ((w >> 21 & 31u) != 28u || (w >> 26 != 9u && w >> 29 != 4u && w >> 29 != 5u)) continue;   /* addiu, load or store */
        const uint32_t a = KERNEL_GP + (uint32_t)(int32_t)(int16_t)w;
        if (a - 0x80008000u >= 0x8000u) continue;
        struct reach *part = r + (a >> 10 & 31u);
        if (!part->high || a < part->low) part->low = a;
        if (a > part->high) part->high = a;
    }
}
/* The same for a program that puts itself into the kernel's chain of interrupts (SysEnqIntRP; the pad library of 1995
 * in NBA Shoot Out). The second and the third word of the element at `chain` are its functions, there from the start
 * or stored by the program. */
static void kernel_chain_use(const pv2_image *im, struct reach *r, const uint32_t *w, uint32_t words, uint32_t chain) {
    for (uint32_t a = chain + 4u; a <= chain + 8u; a += 4u) {
        if (!(a & 3u) && a - im->base < im->size) kernel_gp_use(im, r, pv2_kuseg_fold(word_at(im, a)), 4);
        for (uint32_t i = 0; (i = next_word((const uint8_t *)w, i, words, 0xfc00ffffu, 0xac000000u | (a & 0xffffu))) < words; ++i) {
            uint32_t k = i, reg = w[i] >> 16 & 31u, at;
            while (k && i - k < 8u && w[--k] >> 16 != (0x3c00u | (w[i] >> 21 & 31u))) { }
            if ((w[k] ^ (0x3c000000u | (w[i] >> 21 & 31u) << 16)) != (a + 0x8000u) >> 16) continue;
            const uint32_t handler = argument(w, words, i, &reg, &at);
            if (!reg) kernel_gp_use(im, r, pv2_kuseg_fold(handler), 4);
        }
    }
}
/* w[i] is lui r,0x8000 or 0xa000: an ori to it that makes an address there, and the access through that, also by way of a variable on
 * the stack (a menu compiled without optimisation keeps the address there and adds an index to it). */
static void kernel_register_use(const uint32_t *w, uint32_t words, uint32_t i, uint32_t base, struct pv2_image_facts *f) {
    uint32_t held = 0, address = 0, slot = 0;   /* held: the registers with the address; slot: the store that saved it */
    for (uint32_t j = i + 1u; j < words && j <= i + 72u; ++j) {
        const uint32_t x = w[j], op = x >> 26, rs = (x >> 21) & 31u, rt = (x >> 16) & 31u;
        if (!address) {
            if (op == 0x0du && rs == ((w[i] >> 16) & 31u)) {
                address = 0x80000000u | (x & 0xffffu); held = 1u << rt;
                if (address < 0x80008000u || address >= base) return;
            } else if (j == i + 5u) return;
            continue;
        }
        if (op >= 0x20u && op <= 0x2eu && (held >> rs & 1u)) {
            const uint32_t a = (address + (uint32_t)(int32_t)(int16_t)x) & ~3u;
            if (a >= 0x80008000u && a < 0x80010000u) kernel_cut(f, a & ~127u, (a & ~127u) + 128u, 1);
            if (op >= 0x28u || !slot) return;   /* saved, it may yet be written to */
        }
        if (op == 0x2bu && (held >> rt & 1u) && (rs == 29u || rs == 30u) && !slot) slot = x;
        const uint32_t to = !op ? (x >> 11) & 31u : op == 3u || (op >= 0x28u && op <= 0x2eu) ? 0u : rt;   /* the register it changes */
        const int copy = (!op && (x & 0x3fu) == 0x21u && ((held >> rs | held >> rt) & 1u)) ||
                         (slot && op == 0x23u && !((x ^ slot) & 0x03e0ffffu));
        held = copy ? held | 1u << to : held & ~(1u << to);
        held &= ~1u;
        if (!slot && (!held || j > i + 14u)) return;
    }
}
static void kernel_use(const pv2_image *im, const uint32_t *w, uint32_t words, const struct stub *stubs, uint32_t stub_count,
                       struct pv2_image_facts *f) {
    for (uint32_t s = 0; s < stub_count && !f->removes_cd_driver; ++s)
        /* or it only starts the next program, and with the BIOS's LoadExec, which is replaced (Rise 2) */
        if ((stubs[s].fn == 0x72u || (stubs[s].fn == 0x51u && f->status == PV2_FACTS_NO_CALLS)) && next_call(w, 0, words, image_pc(im, 4u * stubs[s].at)) < words) f->removes_cd_driver = 1;
    if (!f->removes_cd_driver) return;   /* no kernel RAM is ever used then */
    /* The program's own accesses to 0x80008000-0x8000ffff: lui 0x8001/0xa001 with a negative offset (Wing Commander
     * IV). A range it writes is not free at all. One it only reads cannot hurt a resident; only the bytes read are
     * left alone. */
    for (uint32_t i = 0; (i = next_word((const uint8_t *)w, i, words, 0xfc00dfffu, 0x3c008001u)) < words; ++i) {
        uint32_t rt = (w[i] >> 16) & 31u;
        if (!rt) continue;
        for (uint32_t j = i + 1; j < words && j <= i + 5; ++j) {
            uint32_t op = w[j] >> 26, rs = (w[j] >> 21) & 31u;
            if (op >= 0x20 && op <= 0x2e && rs == rt) {
                uint32_t a = (0x80010000u + (uint32_t)(int32_t)(int16_t)(w[j] & 0xffffu)) & ~3u;
                /* Its own data is no matter of the kernel. The entry in the header of a program at 0x80010000, which it reads together with
                 * that header (Urban Chaos): the whole sector. */
                if (a < 0x80010000u && a < im->base) kernel_cut(f, a - 64u, a == 0x8000f810u ? 0x80010000u : a + 64u, op < 0x28);
                break;
            }
            if (((w[j] >> 16) & 31u) == rt && op != 0 && !(op >= 0x28 && op <= 0x2e)) break;
        }
    }
    /* The same with the address in a register (lui 0x8000; ori): 0x8000df00 is where the menu of Sony's demo discs leaves word for the
     * programs it starts. Only if it is the base of an access, 0x8000ff00 and the like are colour masks (Syphon Filter). */
    for (uint32_t i = 0; (i = next_word((const uint8_t *)w, i, words, 0xffe0dfffu, 0x3c008000u)) < words; ++i)
        kernel_register_use(w, words, i, im->base, f);
    /* C(08h) SysInitMemory(addr, size): the program makes the kernel's heap there, and the BIOS allocates from it
     * (Metal Gear Solid). The address is only an argument, so the scan above does not see it. The arguments of every
     * caller are cut out. If one cannot be resolved, or a caller allocates from the heap that is there already
     * (Monster Rancher), the whole upper kernel area is.
     * Sony's library makes it at 0xa000e800, 4 KB, for new tables. They would stay there for all programs that run later, over a
     * resident (Destruction Derby Raw). The patcher puts them back to where they are now (heap_at), so only what they take is cut
     * out; for unknown numbers it is what SYSTEM.CNF asks for, as those come from GetConf. */
    uint32_t heap = 0, allocates = 0, at;
    struct reach reach[32];
    __builtin_memset(reach, 0, sizeof reach);
    for (uint32_t i = 0; i < stub_count; ++i) {
        const uint32_t stub = image_pc(im, 4u * stubs[i].at);
        if (stubs[i].table == 0xa0u) {
            /* A(34h) free(p) marks the word in front of p: the last one of the kernel's memory for a program that gives away its
             * own start at 0x80010000 (Risk). */
            if (stubs[i].fn == 0x34u && next_call(w, 0, words, stub) < words) kernel_cut(f, 0x8000fffcu, 0x80010000u, 1);
            continue;
        }
        for (uint32_t j = 0; (j = next_call(w, j, words, stub)) < words; ++j) {
            if (stubs[i].table == 0xc0u && stubs[i].fn == 2u) {
                uint32_t r = 5, chain = argument(w, words, j, &r, &at);
                if (!r) kernel_chain_use(im, reach, w, words, pv2_kuseg_fold(chain));
            } else if (stubs[i].table == 0xc0u) {
                uint32_t r = 4, start = argument(w, words, j, &r, &at), n = 5, size = argument(w, words, j, &n, &at);
                heap = 1;
                if (!r && !n && start == 0xa000e800u && size == 0x1000u) {
                    uint32_t k = j + 1u, threads = 0;
                    while (w[k] != 0x3484e800u && k > 8u) --k;
                    f->heap_at = image_pc(im, 4u * k);
                    while (k && w[k] >> 15 != 0x4f7bu) --k;          /* addiu sp,sp,-n */
                    for (uint32_t c = 0, first = image_pc(im, 4u * k); (c = next_call(w, c, words, first)) < words; ++c) {
                        r = 5; n = argument(w, words, c, &r, &at);   /* SetConf's: events, threads, stack */
                        if (!r && n > threads) threads = n;
                    }
                    kernel_cut(f, 0x8000e000u, 0x8000e300u + threads * 0xc0u, 1);
                    continue;
                }
                if (!r && !n && size && (start >> 16 == 0x8000u || start >> 16 == 0xa000u)) kernel_cut(f, start & 0x9fffffffu, (start & 0x9fffffffu) + size, 1);
                else kernel_cut(f, 0x8000e000u, 0x80010000u, 0);
            } else if (stubs[i].fn) {   /* the handler, or an argument of the function that opens the event */
                uint32_t r = 7, handler = argument(w, words, j, &r, &at);
                if (!r) kernel_gp_use(im, reach, pv2_kuseg_fold(handler), 4);
                else for (uint32_t c = 0, open = image_pc(im, 4u * at), from = r; at < words && (c = next_call(w, c, words, open)) < words; ++c) {
                    r = from; handler = argument(w, words, c, &r, &at);
                    if (!r) kernel_gp_use(im, reach, pv2_kuseg_fold(handler), 4);
                }
            } else allocates = 1;
        }
    }
    if (allocates && !heap) kernel_cut(f, 0x8000e000u, 0x80010000u, 0);
    for (uint32_t i = 0; i < 32u; ++i) if (reach[i].high) kernel_cut(f, reach[i].low & ~15u, (reach[i].high & ~15u) + 64u, 1);
}

int pv2_overlay_entry(const struct pv2_program *p) {
    const pv2_image im = image_of(p);
    if (p->entry < p->base || p->entry + 16u > p->base + p->size || (p->entry & 3u)) return 0;
    return (word_at(&im, p->entry) >> 16) == 0x3c1cu && (word_at(&im, p->entry + 4u) >> 16) == 0x279cu &&
           (word_at(&im, p->entry + 8u) >> 26) == 2u && !word_at(&im, p->entry + 12u);
}
/* Lowest RAM address in [0x80010000, below) that the code builds (lui + addiu/ori/load/store, or a lui alone): KSEG0
 * and KSEG1; KUSEG only in a module linked there, as elsewhere 0x0001xxxx is a number. */
static uint32_t low_reference(const struct pv2_program *p, const uint32_t *w, uint32_t words, uint32_t below) {
    uint32_t found = 0;
    for (uint32_t i = 0; (i = next_lui(p->data, i, words, 0x80000000u, below)) < words; ++i) {
        uint32_t rt = (w[i] >> 16) & 31u, hi = (w[i] & 0xffffu) << 16, a = hi;
        if (!((hi >= 0x80000000u && hi < 0x80200000u) || (hi >= 0xa0000000u && hi < 0xa0200000u) ||
              (p->kuseg && hi < 0x00200000u))) continue;
        for (uint32_t j = i + 1u; j < words && j <= i + 6u; ++j) {
            uint32_t x = w[j], op = x >> 26, rs = (x >> 21) & 31u;
            if (rs == rt && (op == 0x09u || (op >= 0x20u && op <= 0x2eu))) { a = hi + (uint32_t)(int32_t)(int16_t)(x & 0xffffu); break; }
            if (rs == rt && op == 0x0du) { a = hi | (x & 0xffffu); break; }
        }
        a = 0x80000000u | (a & 0x1fffffffu);
        if (a >= 0x80010000u && a < below && (!found || a < found)) found = a;
    }
    return found;
}
static uint32_t writes_from(const struct pv2_program *p, const pv2_image *im, const uint32_t *w, uint32_t words) {
    struct pv2_crt0 c;
    uint32_t lo = p->base;
    /* no Psy-Q start-up: all of RAM, unless it runs as a subroutine overlay
     * of its loader (memory from the loader's heap) */
    if ((pv2_crt0_analyse(im, p->entry, &c) || pv2_kuseg_fold(c.heap_base) < p->base) &&
        !pv2_overlay_entry(p)) lo = 0x80010000u;
    uint32_t below = lo > 0x80010000u ? low_reference(p, w, words, lo) : 0;
    return below ? below & ~3u : lo;
}

/* A piece of code that the program copies somewhere to load the next program over itself, with BIOS stubs of its own
 * (the pinball games of Wildfire): a stub of LoadExec with a jump beside it to where a copy would have it, and one of
 * _96_init or _96_remove that is called just as far off. Returns that stub of _96_init. */
static uint32_t copied_loader(const pv2_image *im, const uint32_t *w, uint32_t words, const struct stub *stubs, uint32_t stub_count, uint32_t *init) {
    enum { REACH = 96 };
    for (uint32_t i = 0; i < stub_count; ++i) {
        const uint32_t at = stubs[i].at, from = at > REACH ? at - REACH : 0, to = words - at > REACH ? at + REACH : words;
        for (uint32_t q = from; stubs[i].fn == 0x51u && q < to; ++q) {
            const uint32_t target = 0x80000000u | (w[q] & 0x03ffffffu) << 2, off = image_pc(im, 4u * at) - target;
            uint32_t found = 0;
            if (w[q] >> 27 != 1u || target - im->base < image_pc(im, 4u * words) - im->base) continue;
            for (uint32_t k = 0; k < stub_count; ++k) {
                if ((stubs[k].fn != 0x71u && stubs[k].fn != 0x72u) || stubs[k].at < from || stubs[k].at >= to) continue;
                const uint32_t stub = image_pc(im, 4u * stubs[k].at);
                if (next_call(w, from, to, stub - off) == to) continue;
                found = 1;
                if (stubs[k].fn == 0x71u) *init = stub;
            }
            if (found) return 1;
        }
    }
    return 0;
}

/* The calls (J/JAL) of Psy-Q's BIOS stubs (li t2,0xa0; jr t2; li t1,fn) of LoadExec (A0h:51h) and Load (42h); of
 * LoadTest (41h) the stub itself, if it has just this form; the stubs of _96_init (71h) in use; is there a call of
 * Exec (43h)? One of SetConf (9Ch) makes the kernel's tables again, maybe larger, and they grow into what is free
 * behind them (Space Hulk: 16 threads). */
static void exec_sites(const pv2_image *im, const uint32_t *w, uint32_t words, const struct stub *stubs, uint32_t stub_count,
                       struct pv2_image_facts *f) {
    uint32_t inits = 0;
    f->exec_sites = 0;
    for (uint32_t i = 0; i < stub_count; ++i) {
        uint32_t fn = stubs[i].fn;
        if (fn != 0x51u && fn - 0x41u > 1u && fn != 0x71u && fn != 0x43u && fn != 0x9cu) continue;
        for (uint32_t k = 0; (k = next_call(w, k, words, image_pc(im, 4u * stubs[i].at))) < words; ++k) {
            const uint32_t *stub = w + stubs[i].at;
            const int usual = stub[0] == 0x240a00a0u && stub[1] == 0x01400008u;   /* li $t2,0xa0; jr $t2 */
            if (fn == 0x43u) { f->starts_programs = 1; if (usual) f->exec_stub = image_pc(im, 4u * stubs[i].at); break; }
            if (fn == 0x9cu) { kernel_cut(f, 0x8000e000u, 0x80010000u, 0); break; }
            uint32_t pc = image_pc(im, 4u * k), dead = 0;
            for (uint32_t r = 0; r < f->layout.range_count; ++r)
                if (pc >= f->layout.ranges[r].start && pc < f->layout.ranges[r].end) dead = 1;
            if (dead) continue;
            if (fn == 0x71u) { if (inits < 2u) f->cd_init[inits++] = image_pc(im, 4u * stubs[i].at); break; }
            if (f->exec_sites == PV2_FACTS_EXEC_SITES) break;
            if (fn == 0x41u) { if (!usual) break; pc = image_pc(im, 4u * stubs[i].at); }
            f->exec_function[f->exec_sites] = (uint8_t)fn; f->exec_site[f->exec_sites++] = pc;
            if (fn == 0x41u) break;
        }
    }
    /* Load and Exec without stubs, one behind the other: the piece of Namco Museum Vol. 4 that loads the next program over the one it is copied from */
    for (uint32_t k = 10; (k = next_word((const uint8_t *)w, k, words, ~0u, 0x24090043u)) < words; ++k)
        if (w[k - 9u] == 0x24090042u && w[k - 10u] == 0x0140f809u && f->exec_sites < PV2_FACTS_EXEC_SITES) {
            f->exec_function[f->exec_sites] = 0x43u; f->exec_site[f->exec_sites++] = image_pc(im, 4u * k - 40u);
        }
    uint32_t init = 0;
    f->copied_loader = copied_loader(im, w, words, stubs, stub_count, &init);
    if (init && inits < 2u) f->cd_init[inits] = init;
}

/* A program that takes the address of the kernel's thread table from its place (0x110) and writes the status register
 * of a thread (0x94 in an entry) soon after. Capcom's games count from 1 there and write one entry too far (Mega
 * Man). */
static uint32_t thread_table(const uint32_t *w, uint32_t words) {
    for (uint32_t i = 1; (i = next_word((const uint8_t *)w, i, words, 0xfc00feffu, 0x8c000010u)) < words; ++i) {   /* lw 0x10 or 0x110 */
        const uint32_t imm = w[i] & 0xffffu, base = (w[i] >> 21) & 31u;
        uint32_t found = imm == 0x110u && !base;
        for (uint32_t k = i; base && !found && k-- && i - k < 40u;)
            if (imm == 0x10u) found = (w[k] & ~0x10000000u) == (0x24000100u | base << 16);   /* li base,0x100 */
            else if ((w[k] >> 16) == (0x3c00u | base)) { found = (w[k] & 0xdfffu) == 0x8000u; break; }
        for (uint32_t k = i + 1u; found && k < words && k - i < 40u; ++k)
            if ((w[k] & 0xfc00ffffu) == 0xac000094u) return 1;
    }
    return 0;
}

/* A program that goes back to the caller of Exec by itself, with what Exec kept in its header (Destruction Derby Raw):
 * li $v0,1; lw $ra,52($a0); then sp, fp, gp; jr $ra; lw $s0,56($a0). 0: none. */
static uint32_t own_return(const pv2_image *im, const uint32_t *w, uint32_t words) {
    const uint32_t k = next_word((const uint8_t *)w, 1, words, 0xffffffffu, 0x8c9f0034u);
    return k + 5u < words && w[k - 1u] == 0x24020001u && w[k + 5u] == 0x8c900038u ? image_pc(im, 4u * k - 4u) : 0;
}

/* The frame of the function a call is in, and where it makes it: a function that calls has one. */
static uint32_t frame_of(const pv2_image *im, uint32_t call, uint32_t *start) {
    for (uint32_t pc = call + 4u; pc >= im->base && call + 4u - pc < 16384u; pc -= 4u) {
        const uint32_t w = pc - im->base < im->size ? word_at(im, pc) : 0;
        if (w >> 15 == 0x4f7bu) { *start = pc; return 0x10000u - (w & 0xffffu); }   /* addiu sp,sp,-n */
    }
    return 0;
}
/* libcd's callbacks run on libetc's interrupt stack, which has 4 KiB; the resident's has less. Some programs take a
 * sector into a local array in their ready callback (Gran Turismo 2): the largest frame that holds one, of a function
 * that calls CdGetSector itself or through one that only passes it on. */
static uint32_t sector_frame(const pv2_image *im, const uint32_t *w, uint32_t words, const struct pv2_layout_result *layout) {
    enum { SECTOR = 2048u, STACK = 4096u, SMALL = 128u, PASSING = 8u };
    uint32_t best = 0, passing[PASSING], n = 0, start = 0;
    for (uint32_t i = 0; i < layout->call_count; ++i) {
        const uint32_t name = layout->calls[i].name;
        if (name != PV2_LIBCD_CdGetSector && name != PV2_LIBCD_CdGetSector2 && name != PV2_LIBCD_CD_getsector && name != PV2_LIBCD_CD_getsector2) continue;
        const uint32_t frame = frame_of(im, pv2_call_pc(&layout->calls[i]), &start);
        if (frame >= SECTOR && frame < STACK && frame > best) best = frame;
        if (frame && frame < SMALL && n < PASSING) passing[n++] = start;
    }
    for (uint32_t i = 0; n && (i = next_word((const uint8_t *)w, i, words, 0xfc000000u, 0x0c000000u)) < words; ++i) {
        const uint32_t pc = image_pc(im, 4u * i), to = jump_target(pc, w[i]);
        for (uint32_t k = 0; k < n; ++k) {
            if (passing[k] - to >= 32u) continue;                    /* it may do something before it makes its frame */
            const uint32_t frame = frame_of(im, pc, &start);
            if (frame >= SECTOR && frame < STACK && frame > best) best = frame;
            break;
        }
    }
    return (best + 7u) & ~7u;
}
/* A call of CdRead whose mode, a constant or something with one added by "or", has CdlModeSize0 or CdlModeSize1. */
static uint32_t whole_reads(const pv2_image *im, const struct pv2_layout_result *layout) {
    for (uint32_t i = 0; i < layout->call_count; ++i) {
        if (layout->calls[i].name != PV2_LIBCD_CdRead) continue;
        const uint32_t call = pv2_call_pc(&layout->calls[i]);
        for (uint32_t k = 0, pc = call + 4u; k < 14u && pc - im->base < im->size; ++k, pc = call - 4u * k) {   /* its delay slot first */
            const uint32_t w = word_at(im, pc);
            if ((w >> 16 & 0xfbffu) == 0x2006u || (w >> 16 & 0xfc1fu) == 0x3406u) {   /* addi, addiu a2,zero; ori a2 */
                if (w & 0x30u) return 1;
                break;
            }
            if ((w >> 26 && w >> 26 < 40u && w >> 26 > 7u && (w >> 16 & 31u) == 6u) || (!(w >> 26) && w && (w >> 11 & 31u) == 6u)) break;
        }
    }
    return 0;
}
/* CdRead of the libraries up to about 1996 sets the mode it is asked for; later ones add CdlModeSize1, and it stays
 * so. A program may read on with it (Off-World Interceptor Extreme). CdRead has the words of a sector in its three
 * sizes, 0x200, 0x246, 0x249, and the "or" a little behind them. */
static uint32_t plain_read_mode(const uint32_t *w, uint32_t words) {
    enum { NEAR = 20u, FAR = 60u };
    uint32_t found = 0;
    for (uint32_t i = 0; (i = next_word((const uint8_t *)w, i, words, 0xefe0ffffu, 0x24000249u)) < words; ++i) {   /* li, addiu or ori */
        uint32_t other = 0, adds = 0;
        for (uint32_t k = i > FAR ? i - FAR : 0; k < i + FAR && k < words; ++k) {
            const uint32_t x = w[k];
            if (k + NEAR >= i && k <= i + NEAR && (x & 0xefe0ffffu) == 0x24000246u) other = 1;
            if ((x & 0xfc00ffffu) == 0x34000020u && (x >> 21 & 31u) == (x >> 16 & 31u)) adds = 1;
        }
        if (other && adds) return 0;
        found |= other;
    }
    return found;
}
/* A caller may not count on $t3-$t9 after a call, and compiled code does not. But the compiler of Sony's libraries
 * did not use them in libcd, so programs in assembler that keep something there over every call ran with it (Mortal
 * Kombat Trilogy). Compiled programs have none of these calls, or a few in assembler parts. */
static uint32_t kept_temps(const pv2_image *im, const uint32_t *w, uint32_t words) {
    enum { TEMPS = 0x0300f800u, BEHIND = 12u };
    static const uint32_t plain[2] = {0x0005ff00u, 0x04044f7fu}, special[2] = {0x0f0f00ddu, 0x00000cffu};   /* instructions, no jumps */
    uint32_t count = 0;
    for (uint32_t i = 0; (i = next_word((const uint8_t *)w, i, words, 0xfc000000u, 0x0c000000u)) + 2u + BEHIND < words; ++i) {
        uint32_t set = 0;
        if (jump_target(image_pc(im, 4u * i), w[i]) - im->base >= im->size) continue;   /* data */
        for (const uint32_t *at = w + i + 2u, *const end = at + BEHIND; at < end; ++at) {
            const uint32_t x = *at, op = x >> 26, fn = op ? op : x & 63u, rs = 1u << (x >> 21 & 31u), rt = 1u << (x >> 16 & 31u);
            uint32_t reads = rs, writes = rt;
            if (!((op ? plain : special)[fn >> 5] >> (fn & 31u) & 1u)) break;
            if (!op) { reads |= rt; writes = 1u << (x >> 11 & 31u); }
            else if (op == 16u || op == 18u) reads = 0;              /* coprocessors */
            else if (op >= 40u) { writes = 0; if (op < 48u) reads |= rt; }
            if (reads & ~set & TEMPS) { ++count; break; }
            set |= writes;
        }
    }
    return count;
}
static void no_room_from(uint32_t start, struct pv2_layout_result *layout) {
    for (uint32_t i = 0; i < layout->range_count; ++i) {
        if (layout->ranges[i].end > start) layout->ranges[i].end = start;
        if (layout->ranges[i].start > start) layout->ranges[i].start = start;
    }
}
/* A program that goes back to its own start may put its data in place again first: Koudelka reads the second half of its file,
 * copies it to 0x8009d000 and calls its start, in that order. The call in front of that one says where the copy goes. */
static void leave_renewed_part(const pv2_image *im, const uint32_t *w, uint32_t words, uint32_t entry, struct pv2_layout_result *layout) {
    const uint32_t start = next_call(w, 0, words, entry);
    if (start >= words) return;
    for (uint32_t k = start; k && start - k < 4u;)
        if (w[--k] >> 26 == 3u) {
            uint32_t reg = 4, at;
            const uint32_t to = argument(w, words, k, &reg, &at);
            if (!reg && to - im->base < im->size) no_room_from(to, layout);
            return;
        }
}
/* A program may go on in its file behind the end that its start code knows, where the heap begins: the first of several parts that
 * are loaded there in turn (Darkstalkers 3). Dead code in it is no place for ours. If the library's driver lies there too, it stays. */
static void leave_exchanged_part(const pv2_image *im, uint32_t entry, uint32_t driver, struct pv2_layout_result *layout) {
    struct pv2_crt0 c;
    if (pv2_crt0_analyse(im, entry, &c)) return;
    const uint32_t heap = pv2_kuseg_fold(c.heap_base);
    if (heap > entry && heap > driver && driver) no_room_from(heap, layout);
}
/* This takes seconds on the console, whose screen may want to show that it goes on. */
#ifdef PV2_FACTS_STEP
void PV2_FACTS_STEP(void);
#else
#define PV2_FACTS_STEP() ((void)0)
#endif
void pv2_image_facts(const struct pv2_program *p, const uint8_t hooked[PV2_LIBCD_NAMES],
                     struct pv2_libcd_workspace *detect_ws, struct pv2_layout_workspace *layout_ws,
                     struct pv2_image_facts *f) {
    const pv2_image text = image_of(p);
    const uint32_t *w = (const uint32_t *)(const void *)p->data, words = image_stored(&text) / 4u;
    __builtin_memset(f, 0, sizeof *f);
    pv2_libcd_detect(&text, detect_ws, &f->detected);
    if (f->detected.status != PV2_LIBCD_OK) { f->status = PV2_FACTS_WORKSPACE; return; }
    PV2_FACTS_STEP();
    pv2_libcd_layout_kuseg(p->kuseg);
    pv2_libcd_layout(&text, detect_ws, &f->detected, hooked, layout_ws, &f->layout);
    f->status = f->layout.status != PV2_LAYOUT_OK ? PV2_FACTS_LAYOUT : f->layout.call_count ? PV2_FACTS_OK : PV2_FACTS_NO_CALLS;
    if (f->status && f->status != PV2_FACTS_NO_CALLS) return;
    leave_exchanged_part(&text, p->entry, f->detected.address[PV2_LIBCD_CD_cw], &f->layout);
    leave_renewed_part(&text, w, words, p->entry, &f->layout);
    PV2_FACTS_STEP();
    for (uint32_t i = 0; i < f->layout.hooked_count; ++i)
        if (f->layout.hooked[i].name == PV2_LIBCD_CD_cw && !(f->callback_slots = callback_slots(&text, pv2_call_pc(&f->layout.hooked[i])))) {
            f->status = PV2_FACTS_LAYOUT; f->layout.status = PV2_LAYOUT_LIVE_UNSUPPORTED; f->layout.detail_name = PV2_LIBCD_CD_cw;
            return;
        }
    for (uint32_t i = 0; i < f->detected.accepted_count && !f->reset_callback; ++i)
        if (detect_ws->accepted[i].name == PV2_LIBCD_CdInit || detect_ws->accepted[i].name == PV2_LIBCD_CD_init)
            f->reset_callback = reset_callback(&text, detect_ws->accepted[i].address, 2);
    /* Only now: the layout goes by what the tables know. */
    if (!f->detected.count[PV2_LIBCD_data_ready_callback] && (f->detected.address[PV2_LIBCD_data_ready_callback] = data_ready(&text, &f->detected)) != 0)
        f->detected.count[PV2_LIBCD_data_ready_callback] = 1;
    struct stub stubs[STUBS];
    uint32_t stub_count = words > 2u ? find_stubs(w, words, stubs) : 0;
    if (stub_count > STUBS) { kernel_cut(f, 0x80000000u, 0x80010000u, 0); stub_count = STUBS; }   /* one may be missing */
    kernel_use(&text, w, words, stubs, stub_count, f);
    /* Demo discs pass values from one program to the next at 0x8000df00 (up to 0x8000df80). The address is in a variable of theirs. */
    if (next_word(p->data, 0, words, 0xdfffff83u, 0x8000df00u) < words) kernel_cut(f, 0x8000df00u, 0x8000df80u, 1);
    f->thread_table = thread_table(w, words);
    f->leaves_at = own_return(&text, w, words);
    if (f->callback_slots) { f->own_callbacks = 1; f->ds_reading = ds_reading(w, words); f->ready_slot = f->callback_slots + 4u; }
    else {
        /* Sony's check of the disc's subchannel (LibCrypt), Resident Evil, MediEvil, Ridge Racer: they set them without a call.
         * An overlay may do it too (Men in Black: Crashdown), with a library that has them side by side. */
        const uint32_t sync = kept_in(&text, &f->detected, PV2_LIBCD_CdSyncCallback), ready = kept_in(&text, &f->detected, PV2_LIBCD_CdReadyCallback);
        if (sync && ready) f->own_callbacks = named(&text, w, words, &f->layout, sync) || named(&text, w, words, &f->layout, ready);
        if (f->own_callbacks || (sync && ready == sync + 4u)) { f->callback_slots = pv2_kuseg_fold(sync); f->ready_slot = pv2_kuseg_fold(ready); }
    }
    for (uint32_t i = 0; i < f->layout.range_count; ++i) {   /* the resident writes them: no room for it there */
        const uint32_t start = f->layout.ranges[i].start, size = f->layout.ranges[i].end - start;
        if (f->callback_slots - start < size || f->ready_slot - start < size) f->layout.ranges[i].end = start;
    }
    PV2_FACTS_STEP();
    f->window_status = pv2_stack_window(&text, p->entry, p->module, &f->window);
    f->idle_found = pv2_find_vsync_idle(&text, &f->idle);
    if (p->module) f->writes_from = writes_from(p, &text, w, words);
    exec_sites(&text, w, words, stubs, stub_count, f);
    PV2_FACTS_STEP();
    f->sector_frame = sector_frame(&text, w, words, &f->layout);
    f->whole_reads = whole_reads(&text, &f->layout);
    f->plain_read_mode = plain_read_mode(w, words);
    f->decodes = next_word((const uint8_t *)w, 0, words, 0x5fffffffu, 0x1f801080u) < words;
    f->kept_temps = kept_temps(&text, w, words);
}
