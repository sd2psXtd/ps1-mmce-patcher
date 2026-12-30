#include "launcher.h"
#include "util/time.h"
/* Kernel RAM that is free without the BIOS CD driver, and the kernel's configuration. The ranges were measured
 * (kernel_ranges.h); above the kernel's thread and event tables they depend on SYSTEM.CNF. Used only if the program
 * calls _96_remove, less anything it uses itself, and only where the RAM is still zero at the start. */
#include "kernel_ranges.h"
_Static_assert(KERNEL_RANGES == PV2_KERNEL_RANGES + 1 + 4, "kernel RAM ranges");
/* Each segment of 16 modules may cut a range in two; with more, range_cut may have to give up the part behind a cut. */
_Static_assert(PV2_RESIDENT_RANGE_CAP == PV2_LAYOUT_MAX_RANGES + PV2_KERNEL_RANGES +
               (1 + PV2_SEGMENTS) * 16u + 2 + PV2_RESIDENT_ENTRY_MAX, "resident placement range capacity");
struct pv2_range kernel_free[KERNEL_RANGES], boot_kfree[KERNEL_RANGES];
uint32_t kernel_free_count, boot_kfree_count, boot_kfree_known, kernel_bytes;
uint32_t cnf_tcb, cnf_event, cnf_stack;
struct pv2_range kernel_moved;

uint32_t range_cut(struct pv2_range *r, uint32_t n, uint32_t cap, uint32_t lo, uint32_t hi) {
    for (uint32_t i = 0, m = n; i < m; ++i) {
        if (hi <= r[i].start || lo >= r[i].end) continue;
        if (lo > r[i].start && hi < r[i].end && n < cap) { r[n].start = hi; r[n].end = r[i].end; ++n; r[i].end = lo; }
        else if (lo > r[i].start) r[i].end = lo;
        else r[i].start = hi < r[i].end ? hi : r[i].end;
    }
    return n;
}
uint32_t range_and(struct pv2_range *a, uint32_t an, const struct pv2_range *b, uint32_t bn, uint32_t cap) {
    struct pv2_range out[KERNEL_RANGES];
    uint32_t n = 0;
    if (cap > KERNEL_RANGES) cap = KERNEL_RANGES;
    for (uint32_t i = 0; i < an; ++i)
        for (uint32_t j = 0; j < bn && n < cap; ++j) {
            uint32_t lo = a[i].start > b[j].start ? a[i].start : b[j].start;
            uint32_t hi = a[i].end < b[j].end ? a[i].end : b[j].end;
            if (hi > lo) { out[n].start = lo; out[n].end = hi; ++n; }
        }
    for (uint32_t i = 0; i < n; ++i) a[i] = out[i];
    return n;
}

static uint32_t bios_a0(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    register uint32_t r4 __asm__("$4") = a0, r5 __asm__("$5") = a1, r6 __asm__("$6") = a2, r9 __asm__("$9") = fn;
    register uint32_t r2 __asm__("$2");
    __asm__ volatile("li $10,0xa0\n\tjalr $10\n\tnop" : "=r"(r2), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r9)
                     :: "$1", "$3", "$7", "$8", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "memory");
    return r2;
}
/* SYSTEM.CNF "KEY = hex" (BIOS semantics: hexadecimal, "0x" allowed); dflt when absent. */
EARLY static uint32_t cnf_value(const char *cnf_text, const char *key, uint32_t dflt) {
    for (const char *p = cnf_text; *p; ++p) {
        if (p != cnf_text && p[-1] != '\n' && p[-1] != '\r') continue;
        const char *q = p, *k = key;
        while (*q == ' ' || *q == '\t') ++q;
        while (*k && (*q | 32) == (*k | 32)) { ++q; ++k; }
        if (*k) continue;
        while (*q == ' ' || *q == '\t') ++q;
        if (*q++ != '=') continue;
        while (*q == ' ' || *q == '\t') ++q;
        uint32_t v = 0; unsigned digits = 0;
        for (;; ++q, ++digits) {
            char c = *q;
            if (c >= '0' && c <= '9') v = v * 16u + (uint32_t)(c - '0');
            else if ((c | 32) >= 'a' && (c | 32) <= 'f') v = v * 16u + (uint32_t)((c | 32) - 'a' + 10);
            else if ((c | 32) != 'x' || v) break;   /* 144 discs have STACK = 0x801fff00 */
        }
        return digits ? v : dflt;
    }
    return dflt;
}
/* Parsed once right after SYSTEM.CNF is read: the boot EXE load may
 * overwrite its text (main.c cnf_text). */
EARLY void parse_game_conf(const char *text) {
    cnf_event = cnf_value(text, ONCE("EVENT"), 0x10); cnf_tcb = cnf_value(text, ONCE("TCB"), 4);
    cnf_stack = cnf_value(text, ONCE("STACK"), 0x801fff00u);
}
/* Apply the game's SYSTEM.CNF kernel configuration like the BIOS boot does
 * (A0h:9Ch SetConf), unless it already matches (A0h:9Dh GetConf). */
void apply_game_conf(void) {
    uint32_t ev = 0, tcb = 0, stack = 0;
#ifdef PV2_NO_SETCONF
    return;
#endif
    uint32_t want_stack = cnf_stack;
    bios_a0(0x9d, (uint32_t)(uintptr_t)&ev, (uint32_t)(uintptr_t)&tcb, (uint32_t)(uintptr_t)&stack);
    if (ev != cnf_event || tcb != cnf_tcb) {
        bios_a0(0x9c, cnf_event, cnf_tcb, want_stack);
        /* SetConf sets the kernel up again, root counters included. Timer 2 is the MMCE library's clock (util_time:
         * CPU/8): without this the next card reads failed. Interrupts are masked as at the start. */
        util_time_init();
        *(volatile uint16_t *)0xbf801074 = 0; *(volatile uint32_t *)0xbf801070 = 0;
        hex_message("KERNEL CONF SET, EVENT ", cnf_event);
    }
}
#define PV2_KERNEL_PATCH_LO 0x8000df80u
/* Is this one of the kernels surveyed (memoised)? Retail consoles have only two, whatever the version of their BIOS, and
 * changes of a ROM for a fast boot or the region (MiSTer) are not in them. */
static uint32_t kernel_known(void) {
    static uint32_t known;   /* 2: no */
    uint32_t h = 2166136261u;
    if (known) return known == 1u;
    for (uint32_t a = 0xbfc10000u; a < 0xbfc18000u; ++a) h = (h ^ *(volatile const uint8_t *)(uintptr_t)a) * 16777619u;
    known = h == pv2_kernels[0] || h == pv2_kernels[1] ? 1u : 2u;
    if (known != 1u) hex_message("KERNEL RAM: UNKNOWN BIOS ", h);
    return known == 1u;
}
_Static_assert(sizeof pv2_kernels == 8, "two kernels");
/* The BIOS has a state for each memory card, two bytes at one of two places: its _card_status(card) tells (lui, addu, lbu, jr).
 * The instruction that reads them for the resident (payload/v2_idle.S): lhu $a0; of a BIOS that has none move $a0,$zero. */
uint32_t card_state(void) {
    const uint32_t *w = (const uint32_t *)(uintptr_t)0x80005f00u;
    for (; w < (const uint32_t *)(uintptr_t)0x80006100u; ++w)
        if (w[0] == 0x3c020000u && w[2] >> 16 == 0x9042u && w[3] == 0x03e00008u) return w[2] ^ (0x9042u ^ 0x9404u) << 16;
    return 0x00002021u;
}
/* Where the kernel notes if it acknowledges root counter 0's interrupt itself (payload/v2_irq.S): its ChangeClearRCnt, C(0Ah), starts
 * with lui $t7,1; addiu $t7. Else a word that nobody uses. */
uint32_t *counter_flag(void) {
    const uint32_t *w = *(const uint32_t *const *)(uintptr_t)(0x80000674u + 4u * 0x0au);
    return (uint32_t *)(uintptr_t)(((uint32_t)(uintptr_t)w & 0x1fff0003u) || w[0] != 0x3c0f0001u ? 0x80000008u : 0x80010000u + (uint32_t)(int16_t)w[1]);
}
/* Part of the index's key: the kernel ranges this BIOS gives, not the hash of its ROM, so a pack stays valid under
 * another BIOS with the same ranges (a MiSTer patches its ROM in place). 0: unknown BIOS, no kernel RAM. */
uint32_t kernel_key(void) {
    uint32_t h = 2166136261u ^ card_state() ^ (uint32_t)(uintptr_t)counter_flag();
    if (!kernel_known()) return 0;
    for (uint32_t i = 0; i < PV2_KERNEL_RANGES; ++i) {
        h = (h ^ pv2_kernel_ranges[i].start) * 16777619u;
        h = (h ^ pv2_kernel_ranges[i].end) * 16777619u;
    }
    return h | 1u;
}
void remove_cd_driver(void) {
    static int removed;
    if (!removed) bios_a0(0x72, 0, 0, 0);
    removed = 1;
}
void kernel_ranges(const struct pv2_target *t, const struct pv2_image_facts *f) {
    kernel_free_count = 0;
    if (!kernel_known()) return;
    if (!f->removes_cd_driver && !part_of_boot(t, f)) { message("KERNEL RAM: GAME KEEPS BIOS CD DRIVER"); return; }
    for (uint32_t i = 0; i < PV2_KERNEL_RANGES; ++i) {
        /* Psy-Q's libcard and libapi patch the kernel at 0x8000DF80 (9 words of card code), from the game's side, so
         * the survey of the BIOS does not have it (Spyro: Year of the Dragon). */
        struct pv2_range r = pv2_kernel_ranges[i];
        if (r.end > PV2_KERNEL_PATCH_LO && r.start < 0x8000e000u) r.end = PV2_KERNEL_PATCH_LO;
        if (r.end > r.start) kernel_free[kernel_free_count++] = r;
    }
    uint32_t tables_end = PV2_KERNEL_TABLES + cnf_tcb * 0xc0u + cnf_event * 0x1cu;
    uint32_t lo = ((tables_end + 63u) & ~63u) + (f->thread_table ? 0x100u : 0x80u);   /* one thread more */
    if (cnf_tcb < 0x100u && cnf_event < 0x400u && lo + 256u <= 0x80010000u) {
        kernel_free[kernel_free_count].start = lo; kernel_free[kernel_free_count++].end = 0x80010000u;
    }
#ifdef PV2_TEST_CUE
    for (uint32_t i = 0; i < kernel_free_count; ++i) { hex_message("KFREE ", kernel_free[i].start); hex_message("  TO ", kernel_free[i].end); }
#endif
    kernel_free_count = range_cut(kernel_free, kernel_free_count, KERNEL_RANGES, t->base, t->base + t->size);
    kernel_free_count = range_cut(kernel_free, kernel_free_count, KERNEL_RANGES, kernel_moved.start, kernel_moved.end);
    for (uint32_t c = 0; c < f->kernel_cuts; ++c) {   /* what the program uses itself */
        const struct pv2_kernel_cut *cut = &f->kernel_cut[c];
        /* A module that sets the kernel's tables up again does it for all that run after it (image_facts.h heap_at). Those that are
         * patched later do without that RAM, the boot EXE too; if an earlier one has used it, all are packed again (module_ram_taken). */
        if (t->module && cut->exact && cut->start - PV2_KERNEL_TABLES < 0x1ffcu) {
            if (!kernel_moved.end || cut->start < kernel_moved.start) kernel_moved.start = cut->start;
            if (cut->end > kernel_moved.end) kernel_moved.end = cut->end;
        }
        if (cut->exact) { kernel_free_count = range_cut(kernel_free, kernel_free_count, KERNEL_RANGES, cut->start, cut->end); continue; }
        for (uint32_t i = 0; i < kernel_free_count; ++i)
            if (cut->start < kernel_free[i].end && cut->end > kernel_free[i].start) kernel_free[i].start = kernel_free[i].end;
    }
    if (t->module && boot_kfree_known)
        kernel_free_count = range_and(kernel_free, kernel_free_count, boot_kfree, boot_kfree_count, KERNEL_RANGES);
    /* Still untouched? Whatever started the launcher may use some. After the MMCE Suite the kernel is fresh from ROM
     * and nothing stays there but leftovers of the BIOS CD driver's buffers, so nothing is checked. */
    uint32_t total = 0;
    for (uint32_t i = 0; i < kernel_free_count; ++i) {
        for (uint32_t a = kernel_free[i].start; a < kernel_free[i].end && !launched_by_suite; a += 4)
            if (*(volatile uint32_t *)(uintptr_t)a) {
#ifdef PV2_TEST_CUE
                hex_message("KERNEL RANGE IN USE AT ", a);
#endif
                kernel_free[i].start = kernel_free[i].end; break;
            }
        total += kernel_free[i].end - kernel_free[i].start;
    }
    /* The ranges are free only without the BIOS CD driver. The game removes it in libcd's CdInit, which is replaced:
     * so it is removed now, before any of the resident lands on its interrupt handler and buffers. */
    if (t->module) { hex_message("MODULE KERNEL RAM, BYTES ", total); return; }
    if (total) remove_cd_driver();
    hex_message("KERNEL RAM RECLAIMED, BYTES ", total);
    kernel_bytes = total;
}
/* As it was before the boot EXE was patched (a playlist: that happens once for every disc). */
void clear_kernel_ram(void) {
    for (uint32_t i = 0; i < kernel_free_count; ++i)
        for (uint32_t a = kernel_free[i].start; a < kernel_free[i].end; a += 4) *(volatile uint32_t *)(uintptr_t)a = 0;
}
