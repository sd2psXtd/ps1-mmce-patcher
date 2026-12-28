/* SPDX-License-Identifier: MIT */
#include "crt0.h"
#include "load_word.h"

#define MAX_STEPS 96u

static uint32_t word_at(const pv2_image *im, uint32_t a, int *ok) {
    if (a < im->base || a - im->base > im->size - 4u || (a & 3u)) { *ok = 0; return 0; }
    return load(image_at(im, a));
}

int pv2_crt0_analyse(const pv2_image *im, uint32_t entry, struct pv2_crt0 *out) {
    uint32_t v[32] = {0}, known = 1u; /* bit r: v[r] is a known constant; $zero always */
    int jal_seen = 0;
    if (im->size < 4u) return -1;
    for (uint32_t step = 0, pc = entry; step < MAX_STEPS; ++step, pc += 4u) {
        int ok = 1;
        uint32_t w = word_at(im, pc, &ok);
        if (!ok) return -1;
        uint32_t op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u, rd = (w >> 11) & 31u;
        uint32_t imm = w & 0xffffu, simm = (uint32_t)(int32_t)(int16_t)imm;
        int ks = (known >> rs) & 1u, kt = (known >> rt) & 1u;
        uint32_t dst = 32u, value = 0;
        int value_known = 0;
        if (op == 0) {
            uint32_t fn = w & 63u, sh = (w >> 6) & 31u;
            if (fn == 8u || fn == 9u) return -1;            /* jr / jalr before InitHeap */
            if (fn == 0x0c || fn == 0x0d) return -1;        /* syscall / break */
            dst = rd;
            switch (fn) {
            case 0x00: value = v[rt] << sh; value_known = kt; break;            /* sll */
            case 0x02: value = v[rt] >> sh; value_known = kt; break;            /* srl */
            case 0x21: case 0x20: value = v[rs] + v[rt]; value_known = ks && kt; break; /* addu/add */
            case 0x23: case 0x22: value = v[rs] - v[rt]; value_known = ks && kt; break; /* subu/sub */
            case 0x25: value = v[rs] | v[rt]; value_known = ks && kt; break;    /* or */
            case 0x24: value = v[rs] & v[rt]; value_known = ks && kt; break;    /* and */
            case 0x2b: value = v[rs] < v[rt]; value_known = ks && kt; break;    /* sltu */
            default: value_known = 0; break;
            }
        } else if (op == 2u) {
            return -1;                                      /* j: not straight-line */
        } else if (op == 3u) {
            jal_seen = 1;                                   /* run the delay slot, then stop */
        } else if (op >= 4u && op <= 7u) {
            /* branches fall through (BSS clear loop); no register effect */
        } else if (op == 1u) {
            if (rt == 0x10 || rt == 0x11) return -1;        /* bltzal/bgezal */
        } else if (op == 0x0f) { dst = rt; value = imm << 16; value_known = 1; }                 /* lui */
        else if (op == 0x09 || op == 0x08) { dst = rt; value = v[rs] + simm; value_known = ks; } /* addiu */
        else if (op == 0x0d) { dst = rt; value = v[rs] | imm; value_known = ks; }                /* ori */
        else if (op == 0x0c) { dst = rt; value = v[rs] & imm; value_known = ks; }                /* andi */
        else if (op == 0x0b) { dst = rt; value = v[rs] < simm; value_known = ks; }               /* sltiu */
        else if (op == 0x0a) { dst = rt; value = (int32_t)v[rs] < (int32_t)simm; value_known = ks; } /* slti */
        else if (op == 0x23) {                                                                   /* lw */
            dst = rt;
            if (ks) { int in = 1; value = word_at(im, v[rs] + simm, &in); value_known = in; }
        } else if (op >= 0x20 && op <= 0x26) { dst = rt; value_known = 0; }                      /* other loads */
        else if (op >= 0x28 && op <= 0x2e) { /* stores: memory not tracked (BSS is cleared) */ }
        else if (op == 0x10 || op == 0x12) { dst = rt; value_known = 0; }                        /* cop moves */
        else return -1;
        if (dst && dst < 32u) {
            v[dst] = value;
            if (value_known) known |= 1u << dst; else known &= ~(1u << dst);
        }
        if (jal_seen && op != 3u) {
            /* delay slot executed: $a0 = heap base, $a1 = heap size */
            if (!((known >> 4) & 1u) || !((known >> 5) & 1u) || !((known >> 29) & 1u)) return -1;
            uint32_t heap = v[4], len = v[5], sp = v[29];
            if ((heap >> 29) != 4u || (sp >> 29) != 4u) return -1;                  /* KSEG0 */
            if (heap > sp || len > sp - heap || sp > 0x80800000u || sp < 0x80010000u) return -1;
            uint32_t reserve = sp - (heap + len);
            /* A _ramsize of 8 MiB (dev-kit link) puts $sp in a mirror of the
             * 2 MiB RAM, and the heap the game hands to InitHeap runs linearly
             * past the end of physical RAM: as it fills, it overwrites the
             * top of RAM (MediEvil: InitHeap(0x801d4fdc, 0x623020); Breath of
             * Fire III). Nothing above the heap is reserved: no window. */
            if (sp > 0x80200000u) return -1;
            if (reserve > sp - 0x80010000u || sp - reserve <= heap) return -1;
            out->heap_base = heap; out->heap_end = sp - reserve; out->sp = sp;
            return 0;
        }
    }
    return -1;
}

static uint32_t high_ref_fold(uint32_t a) {
    a = 0x80000000u | (a & 0x1fffffffu);                                /* KUSEG/KSEG1 -> KSEG0 */
    if (a >= 0x80200000u && a < 0x80800000u) a = 0x80000000u | (a & 0x1fffffu);   /* mirrors */
    return a;
}

uint32_t pv2_high_refs(const uint8_t *text, uint32_t size, uint32_t lo, uint32_t hi_end) {
    uint32_t words = size / 4u, found = 0;
    for (uint32_t i = 0; (i = next_lui(text, i, words, lo, hi_end)) < words; ++i) {
        uint32_t w = load(text + 4u * i);
        uint32_t rt = (w >> 16) & 31u, hi = (w & 0xffffu) << 16;
        int combined = 0;
        for (uint32_t j = i + 1u; j < words && j <= i + 6u; ++j) {
            uint32_t x = load(text + 4u * j);
            uint32_t op = x >> 26, rs = (x >> 21) & 31u, xt = (x >> 16) & 31u, a = 0;
            int use = 0;
            if (rs == rt && (op == 0x09u || (op >= 0x20u && op <= 0x2eu))) {  /* addiu, load, store */
                a = hi + (uint32_t)(int32_t)(int16_t)(x & 0xffffu); use = 1;
            } else if (rs == rt && op == 0x0du) { a = hi | (x & 0xffffu); use = 1; } /* ori */
            if (use) {
                combined = 1; a = high_ref_fold(a);
                if (a >= lo && a < hi_end && (!found || a < found)) found = a;
            }
            /* the register is redefined (not by a store or branch): stop */
            if (op == 0u) { if (((x >> 11) & 31u) == rt && (x & 63u) != 8u && (x & 63u) != 9u) break; }
            else if (xt == rt && !(op >= 0x28u && op <= 0x2eu) && !(op >= 1u && op <= 7u)) break;
        }
        /* Never combined with an offset: the upper half itself is the address
         * (an argument such as InitHeap(0x801f0000, n), or an indexed base). */
        if (!combined && rt) {
            uint32_t a = high_ref_fold(hi);
            if (a >= lo && a < hi_end && (!found || a < found)) found = a;
        }
    }
    return found;
}

/* A buffer handed on as address and size, from below lo to above it: f(address, size) with the pair in neighbouring arguments
 * (Metal Gear Solid keeps speech at 0x801e7800, 0x18000 bytes, through its stack reserve). Follows up to 16 words from each lui that
 * may start such an address to the call; a branch that takes the lui along is followed both ways. Returns the address, 0 if none. */
static uint32_t high_buffer(const uint8_t *text, uint32_t words, uint32_t from, uint32_t lo, uint32_t sp) {
    for (uint32_t i = 0; (i = next_lui(text, i, words, from, lo)) < words; ++i) {
        const uint32_t before = i ? load(text + 4u * i - 4u) : 0;
        const uint32_t far = before >> 26 == 1u || (before >> 26 >= 4u && before >> 26 <= 7u) ? i + (uint32_t)(int32_t)(int16_t)before : 0;
        for (int way = 0; way < (far && far < words ? 2 : 1); ++way) {
            uint32_t v[4] = {0}, known = 0, call = 0;
            for (uint32_t n = 0, j = i; n < 16u && j < words; ++n, j = n == 1u && way ? far : j + 1u) {
                const uint32_t w = load(text + 4u * j), op = w >> 26, rs = (w >> 21 & 31u) - 4u, rt = (w >> 16 & 31u) - 4u;
                const uint32_t rd = op ? rt : (w >> 11 & 31u) - 4u, imm = w & 0xffffu;
                if (op == 3u && !call) { call = 1; continue; }
                if (op >= 1u && op <= 7u) break;
                if (op < 0x28u && rd < 4u) {
                    const uint32_t base = rs == 0u - 4u ? 0 : rs < 4u ? v[rs] : 0;
                    const int is = rs == 0u - 4u || (rs < 4u && known >> rs & 1u);
                    known &= ~(1u << rd);
                    if (op == 15u) { v[rd] = imm << 16; known |= 1u << rd; }
                    else if (is && op == 9u) { v[rd] = base + (uint32_t)(int32_t)(int16_t)imm; known |= 1u << rd; }
                    else if (is && op == 13u) { v[rd] = base | imm; known |= 1u << rd; }
                }
                if (!call) continue;
                for (uint32_t k = 0; k < 3u; ++k)
                    if ((known >> k & 3u) == 3u && v[k] >= from && v[k] < lo && v[k + 1u] > lo - v[k] && v[k + 1u] <= sp - v[k]) return v[k];
                break;
            }
        }
    }
    return 0;
}

/* What a program's stack may take: its two largest frames (addiu sp,sp,-n, given back within 64 KiB) and 4 KiB, 8 KiB at least.
 * Six hundred boot programs of the corpus ask for more than that (Tekken 2 has two frames of 30 KiB). */
static uint32_t stack_margin(const pv2_image *im) {
    uint32_t words = image_stored(im) / 4u, first = 0, second = 0;
    for (uint32_t i = 0; i < words; ++i) {
        uint32_t n = 0x27be0000u - load(im->bytes + 4u * i), j = i;
        if (n > 0x8000u || n & 7u || n <= second) continue;
        while (++j < words && j < i + 0x4000u && load(im->bytes + 4u * j) != 0x27bd0000u + n) { }
        if (j == words || j == i + 0x4000u) continue;
        if (n > first) { second = first; first = n; } else second = n;
    }
    return first + second > 0x1000u ? first + second + 0x1000u : 0x2000u;
}

enum pv2_stack_window_status pv2_stack_window(const pv2_image *im,
                                               uint32_t entry, int module, struct pv2_stack_window *out) {
    const uint32_t launcher_stack_low = 0x801fd000u;
    struct pv2_crt0 c;
    *out = (struct pv2_stack_window){0};
    if (pv2_crt0_analyse(im, entry, &c)) return PV2_STACK_WINDOW_UNKNOWN_CRT0;
    out->heap_end = c.heap_end;
    out->sp = c.sp;
    uint32_t margin = stack_margin(im), lo = (c.heap_end + 15u) & ~15u, hi = c.sp - margin;
    if (c.sp < margin + lo || lo < im->base + im->size) return PV2_STACK_WINDOW_NO_RESERVE;
    if (!module) {
        if (lo < PV2_STACK_WINDOW_BASE) lo = PV2_STACK_WINDOW_BASE;
        if (hi > launcher_stack_low) hi = launcher_stack_low;
    }
    if (hi > lo + PV2_STACK_WINDOW_STAGE) hi = lo + PV2_STACK_WINDOW_STAGE;
    out->reference = pv2_high_refs(im->bytes, image_stored(im), lo, c.sp - 0x180u);
    if (!out->reference) out->reference = high_buffer(im->bytes, image_stored(im) / 4u, im->base + im->size, lo, c.sp);
    if (out->reference) return PV2_STACK_WINDOW_GAME_REFERENCE;
    if (hi <= lo + 64u) return PV2_STACK_WINDOW_TOO_SMALL;
    out->start = lo;
    out->end = hi;
    return PV2_STACK_WINDOW_OK;
}
