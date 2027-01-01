/* One program, from its facts (image_facts.c) to the installed resident:
 *
 *   plan_resident   what the resident must contain and where it goes
 *   plan_patches    the call sites and libcd entries that lead to it
 *   install         payload chunks, their configuration, the patches
 *
 * The plan depends on the other programs of the disc and on the console (free kernel RAM). Nothing is written to the
 * program before it stands. */
#include "launcher.h"
#include "console_check.h"
#include "mmce_disc.h"
#include "pv2_request.h"
#include "payload_blob.h"

const uint32_t payload_sum[2] = PV2_PAYLOAD_FILE_SUM;
const uint32_t payload_size = PV2_PAYLOAD_FILE_SIZE;
const uint32_t payload_part[] = PV2_PAYLOAD_PARTS, payload_part_sum[][2] = PV2_PAYLOAD_PART_SUMS;
const struct pv2_payload *const pv2_variants = pv2_payloads;
const uint32_t pv2_variant_count = PV2_PAYLOAD_VARIANTS;
const char NO_LIBCD_CALLS[] = "NO LIBCD CALLS";
const char REPACK[] = "KERNEL RAM NOT FREE FOR BOOT EXE";
static const char NO_ROOM[] = "NO ROOM FOR RESIDENT";
static const char HOOKS_BAD[] = "HOOK TABLE INCONSISTENT";

/* The detection workspace (21.5 KiB) lies between the fallback window and the launcher stack (top 0x801ff000). Only
 * the analysis uses it, with 4 KiB of stack; what comes later needs 7.7 KiB and may write over it. The layout
 * workspace (21 KiB) lies in the high window, which the resident may use afterwards. Programs end below 0x801c0000,
 * and nothing runs here until the game starts. */
#define DETECT_WS_ADDR 0x801f8000u
#define detect_ws ((struct pv2_libcd_workspace *)(uintptr_t)DETECT_WS_ADDR)
#define layout_ws ((struct pv2_layout_workspace *)(uintptr_t)PV2_LAUNCHER_LIMIT)
_Static_assert(sizeof(struct pv2_libcd_workspace) <= 0x801fd600u - DETECT_WS_ADDR, "detect workspace window");
_Static_assert(sizeof(struct pv2_layout_workspace) <= DISC_SECTOR - PV2_LAUNCHER_LIMIT, "layout workspace window");

/* Not in the detection workspace: without kernel RAM the boot resident goes into the high window, which overlaps it,
 * and installing it wrote over the plan before the guarded commit (PLAN_REJECTED). */
PLANNED patch_plan plan;
/* The facts of the image being patched. Those of the boot EXE are kept in the
 * disc image (blob PV2F), so only its first start with a build analyses it. */
struct facts_cache {
    struct facts_key { uint32_t magic, build, base, size, entry, kuseg, text[2], sum; } key;
    struct pv2_image_facts facts;
};
/* The disc record borrows the facts and placement workspace after patching. */
PLANNED static union { struct { struct facts_cache cache; struct placement place; } plan; struct pv2_disc_record disc[2]; } work;
#define cache work.plan.cache
#define place work.plan.place
#define facts cache.facts
struct pv2_disc_record *disc_records(void) { return work.disc; }

uint8_t *at_target(void *ctx, uint32_t a) {
    struct pv2_target *t = ctx;
    if (t->module && a == K_LOAD_EXEC) return (uint8_t *)&t->table_word;
    if (t->hi_data && a >= K_STAGE_LO && a < 0x80010000u && a < t->base) return t->hi_data + (a - K_STAGE_LO);
    if (t->hi_data && a >= t->win.start && a < t->win.end) return t->hi_data + K_STAGE + (a - t->win.start);
    /* boot EXE: only its text may be staged elsewhere (pv2_boot_header_parse) */
    if (!t->module && (a < t->base || a - t->base >= t->size)) return (uint8_t *)(uintptr_t)a;
    uint32_t off = a - t->base;
    if (t->hole && off >= t->hole_at) {
        if (off - t->hole_at < t->hole) die("PATCH IN UNLOADED ZEROS");
        off -= t->hole;
    }
    return t->data + off;
}
void tput32(struct pv2_target *t, uint32_t a, uint32_t v) { *(volatile uint32_t *)(uintptr_t)at_target(t, a) = v; }
static void tput_call(struct pv2_target *t, uint32_t a, uint32_t to) { tput32(t, a, 0x0c000000u | (to >> 2 & 0x03ffffffu)); }
static uint32_t tget32(struct pv2_target *t, uint32_t a) { return *(const uint32_t *)(uintptr_t)at_target(t, a); }
uint32_t module_file_off(const struct pv2_target *t, uint32_t a) {
    if (!a) return 0;
    uint32_t off = IN_RECORD | (uint32_t)sizeof(struct pv2_module_record);
    if (t->inside) {   /* the text comes first */
        if (a - t->base < t->size) return off + (a - t->base);
        off += t->size;
    }
    for (uint32_t k = 0; k < t->seg_count; ++k) {
        if (a >= t->seg[k].start && a < t->seg[k].end) return off + (a - t->seg[k].start);
        off += t->seg[k].end - t->seg[k].start;
    }
    return 2048u + (a - t->base);
}
int read_mode(int redirecting) {
    return redirecting && g.data_fd != 0xff ? 0 : PV2_NEED_DISC;
}
static int overlaps(struct pv2_range a, struct pv2_range b) { return a.start < b.end && b.start < a.end; }

/* Piece i of a placed resident: its chunks, then the extra block (sector
 * buffer and VBlank stack), then the boot's trampolines. Empty: not placed. */
static uint32_t piece_count(const struct placement *p) { return p->payload->chunk_count + 2u; }
static struct pv2_range piece(const struct placement *p, uint32_t i) {
    const uint32_t n = p->payload->chunk_count;
    uint32_t at = i < n ? p->addr[i] : i == n ? p->scratch : p->tramp;
    uint32_t size = i < n ? (p->needed[i] & 1u ? p->payload->chunks[i].size : 0u) : i == n ? p->scratch_bytes : p->tramp_bytes;
    return size ? (struct pv2_range){at, at + size} : (struct pv2_range){0, 0};
}

/* ---- what a placement must keep clear of ---- */
/* What the boot EXE's resident keeps clear of (mark_readable): keep_texts: outside the boot EXE, the texts of the
 * modules whose entry leads to the starter, which are read while it runs. keep_home: for modules that return also
 * inside. */
static int keep_texts, keep_home, sharing;
static uint32_t boot_reserve(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    const struct pv2_target *t = ctx;
    if (sharing) n = share_reserve(ctx, r, n, cap);
    for (uint32_t i = 0; keep_texts && i < redirect.count; ++i) {
        const struct pv2_range text = module_text[entry_module[i]];
        if (!(redirect.e[i].flags & MODULE_ENTRY)) continue;
        if (keep_home && (redirect.e[i].flags & MODULE_BACK)) { n = range_cut(r, n, cap, text.start, text.end); continue; }
        if (text.start < t->base) n = range_cut(r, n, cap, text.start, text.end < t->base ? text.end : t->base);
        if (text.end > t->base + t->size) n = range_cut(r, n, cap, text.start > t->base + t->size ? text.start : t->base + t->size, text.end);
    }
    return n;
}
/* A module: the halt loop. */
static uint32_t module_reserve(void *ctx, struct pv2_range *r, uint32_t n, uint32_t cap) {
    const struct pv2_target *t = ctx;
    if (t->halt_at) n = range_cut(r, n, cap, t->halt_at, t->halt_at + HALT_BYTES);
    return t->first ? boot_reserve(ctx, r, n, cap) : n;
}
static void resident_notices(const struct pv2_target *t, unsigned lost) {
    static const char *const text[PV2_RESIDENT_NOTICES] = {
        [PV2_RESIDENT_DROP_BASE] = "NO ROOM FOR READS WITHOUT BURSTS",
        [PV2_RESIDENT_DROP_SCAN] = "NO ROOM FOR THE OVERLAY CHECK",
        [PV2_RESIDENT_DROP_UNCALLED] = "NO ROOM FOR UNCALLED LIBCD HOOKS",
        [PV2_RESIDENT_DROP_IDLE] = "NO ROOM FOR VSYNC IDLE POLL",
        [PV2_RESIDENT_TRY_WINDOW] = "RESIDENT NEEDS THE STACK WINDOW",
        [PV2_RESIDENT_DROP_LOAD_EXEC] = "LOADEXEC NOT HOOKED: NO ROOM",
        [PV2_RESIDENT_DROP_AUDIO] = "NO ROOM FOR THE TIME OF CD AUDIO",
        [PV2_RESIDENT_DROP_SOUND] = "NO ROOM FOR THE SOUND OF THE DISC",
        [PV2_RESIDENT_DROP_MDEC] = "NO ROOM TO WAIT FOR THE MDEC",
        [PV2_RESIDENT_DROP_SKIP] = "NO ROOM TO LEAVE OUT LATE FRAMES",
        [PV2_RESIDENT_DROP_THREADS] = "NO ROOM FOR THREADS OF CALLBACKS"};
    for (uint32_t i = 0; i < PV2_RESIDENT_NOTICES; ++i)
        if (lost >> i & 1u) message(i == PV2_RESIDENT_TRY_WINDOW && t->module ? "MODULE RESIDENT NEEDS THE STACK WINDOW" : text[i]);
}

static int outside_text(const struct pv2_target *t, const struct placement *p) {
    for (uint32_t i = 0; i < piece_count(p); ++i) {
        struct pv2_range a = piece(p, i);
        if (a.end && (a.start < t->base || a.end > t->base + t->size)) return 1;
    }
    return 0;
}

/* pv2_resident_place, with bursts (PV2_NEED_BURST in request->mode on return) if they cost neither the LoadExec hook
 * nor a module's place inside its text. They may cost the idle poll and take the stack window: a sector takes about
 * 60 lines in bursts and 230 without. Bursts alone are smaller than the path under them (PV2_NEED_BASE). */
static int place_resident(struct pv2_resident_request *request, struct placement *p, struct pv2_resident_result *result) {
    const struct pv2_target *t = request->context;
    const int bursts = g.burst && request->payload->burst_step.chunk < request->payload->chunk_count;
    int placed = -1, load_exec = 0, outside = 0;
    if (bursts) {
        request->mode |= PV2_NEED_BURST | PV2_NEED_BASE;
        placed = pv2_resident_place(request, p->needed, p->addr, result);
        p->scratch = result->scratch;
        load_exec = result->load_exec; outside = t->module && outside_text(t, p);
        if (!placed && load_exec == request->load_exec && !outside) return 0;
    }
    request->mode &= ~(PV2_NEED_BURST | PV2_NEED_BASE);
    const int plain = pv2_resident_place(request, p->needed, p->addr, result);
    p->scratch = result->scratch;
    if (placed || (!plain && ((result->load_exec & ~load_exec) || (outside && !outside_text(t, p))))) placed = plain;
    else {
        request->mode |= PV2_NEED_BURST | PV2_NEED_BASE;
        placed = pv2_resident_place(request, p->needed, p->addr, result);
        p->scratch = result->scratch;
    }
    return placed;
}

/* The extra block larger by so many bytes, if there is room: not at the price of bursts, the LoadExec hook or a place
 * inside the module's text, for the least important (2) not at any; for what must be (0) at every price. */
static int more_room(struct pv2_resident_request *request, struct placement *p, uint32_t bytes, int spare) {
    struct pv2_resident_result small, large;
    const struct pv2_target *t = request->context;
    const int mode = request->mode;
    if (place_resident(request, p, &small)) return 0;
    const int small_mode = request->mode, outside = !t->module || outside_text(t, p);
    request->mode = mode; request->scratch_bytes += bytes;
    const int failed = place_resident(request, p, &large), lost = small_mode & ~request->mode;
    const unsigned less = large.lost & ~small.lost;
    request->mode = mode;
    if (!failed && (!spare || (!lost && large.load_exec == small.load_exec && (outside || !outside_text(t, p)) && (spare < 2 || !less)))) {
        if (less) hex_message("  LOST ", less);
        return 1;
    }
    request->scratch_bytes -= bytes;
    return 0;
}
/* The VBlank stack, larger by a sector if one of the program's callbacks may put it there. */
static void sector_stack(struct pv2_resident_request *request, struct placement *p) {
    if (!p->stream) {   /* no buffer yet: CdSearchFile takes the caller's stack without one, and a task's may be small */
        if (more_room(request, p, 2048u, 2)) p->scratch_bytes = 2048u;
        return;
    }
    if (!p->sector_frame) return;
    if (more_room(request, p, p->sector_frame, 1)) p->scratch_bytes += p->sector_frame;
    else message("NO ROOM FOR A SECTOR ON THE STACK");
}

#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PLACEMENT)
static void log_placement_inputs(const struct pv2_resident_request *r) {
    placement_hex("PV2 VARIANT ", (uint32_t)(r->payload - pv2_payloads));
    placement_hex("PV2 MODULES ", module_count);
    placement_hex("PV2 EVENT ", cnf_event);
    placement_hex("PV2 TCB ", cnf_tcb);
    placement_hex("PV2 STACK ", cnf_stack);
    placement_hex("PV2 WINDOW START ", r->window.start);
    placement_hex("PV2 WINDOW END ", r->window.end);
    placement_hex("PV2 MODE ", r->mode);
    placement_hex("PV2 FLAGS ", (r->use_idle != 0) | ((r->load_exec != 0) << 1) | ((r->allow_window != 0) << 2));
    placement_hex("PV2 SCRATCH BYTES ", r->scratch_bytes);
    uint32_t kernel_count = 0;
    for (uint32_t i = 0; i < r->kernel_count; ++i) {
        if (r->kernel[i].start >= r->kernel[i].end) continue;
        placement_hex("PV2 KERNEL START ", r->kernel[i].start);
        placement_hex("PV2 KERNEL END ", r->kernel[i].end);
        ++kernel_count;
    }
    placement_hex("PV2 KERNEL COUNT ", kernel_count);
    placement_hex("PV2 INPUT END ", 0);
}
static void log_placement_result(const struct placement *p, const struct pv2_resident_result *r, int rc) {
    placement_hex("PV2 PLACE RESULT ", (uint32_t)rc);
    placement_hex("PV2 PLACE FLAGS ", (r->in_libcd != 0) | ((r->use_idle != 0) << 1) | ((r->load_exec != 0) << 2));
    placement_hex("PV2 NEEDED BYTES ", r->need_bytes);
    placement_hex("PV2 SCRATCH AT ", r->scratch);
    if (!rc) for (uint32_t i = 0; i < p->payload->chunk_count; ++i) {
        if (!p->needed[i]) continue;
        placement_hex("PV2 CHUNK ", i);
        placement_hex("PV2 CHUNK AT ", p->addr[i]);
    }
    placement_hex("PV2 PLACE END ", 0);
}
#endif

/* ---- plan ---- */
static void stack_window(struct pv2_target *t) {
    const struct pv2_stack_window *w = &facts.window;
    t->win = (struct pv2_range){w->start, w->end};
    if (!t->module && w->end && t->win.start < PV2_LAUNCHER_LIMIT)
        t->win.start = w->end < PV2_LAUNCHER_LIMIT ? w->end : PV2_LAUNCHER_LIMIT;
    if (t->hi_data && w->end - w->start > t->hi_bytes) t->win.end = w->start + t->hi_bytes;
    if (t->bss_end > w->start && w->end) { message("NO STACK WINDOW: BSS REACHES IT"); t->win = (struct pv2_range){0, 0}; }
    if (facts.window_status == PV2_STACK_WINDOW_GAME_REFERENCE) hex_message("HIGH WINDOW USED BY THE GAME ", w->reference);
    else if (t->module) return;
    else if (facts.window_status == PV2_STACK_WINDOW_UNKNOWN_CRT0) message("NO STACK WINDOW: UNKNOWN CRT0");
    else if (facts.window_status == PV2_STACK_WINDOW_NO_RESERVE) { hex_message("NO STACK WINDOW: HEAP END ", w->heap_end); hex_message("  SP ", w->sp); }
}
/* Loaded by the boot EXE beside itself, without a libcd start of its own (a menu with a film player: FIFA, Euro 2000), or a piece
 * of a file whose entry nobody knows (ps1-mmce tools/psx_raw.py part; the film player of Star Wars Episode I). */
int part_of_boot(const struct pv2_target *t, const struct pv2_image_facts *f) {
    return t->module && !t->boot && (!t->entry || (!f->removes_cd_driver && !f->reset_callback && !f->detected.count[PV2_LIBCD_CdInit]));
}
/* What this module demands of every resident that runs beside it. */
static void module_demands(const struct pv2_target *t) {
    /* (A part of the boot program also writes that one's variables: only its own place is out of bounds.) */
    module_forbid[t->index] = part_of_boot(t, &facts) ? (struct pv2_range){t->base, t->base + t->size} : (struct pv2_range){facts.writes_from, 0x80200000u};
    if (!share_kfree_known) {
        for (uint32_t i = 0; i < kernel_free_count; ++i) share_kfree[i] = kernel_free[i];
        share_kfree_count = kernel_free_count; share_kfree_known = 1;
    } else share_kfree_count = range_and(share_kfree, share_kfree_count, kernel_free, kernel_free_count, KERNEL_RANGES);
}
/* A module resident in kernel RAM: the boot EXE must leave it free too (BIOS
 * CD driver removed, no own accesses). */
static void save_boot_kernel(void) {
    for (uint32_t i = 0; i < kernel_free_count; ++i) boot_kfree[i] = kernel_free[i];
    boot_kfree_count = kernel_free_count; boot_kfree_known = 1;
}
static int module_ram_taken(int persistent_only) {
    for (uint32_t m = 0; m < module_count; ++m)
        for (uint32_t k = 0; k < PV2_SEGMENTS; ++k) {
            struct pv2_range a = seg_range(module_seg[m][k]);
            if (persistent_only) {
                if (a.end > a.start && overlaps(a, kernel_moved)) return 1;
                continue;
            }
            uint32_t ok = a.start >= a.end || a.start >= 0x80010000u;
            for (uint32_t i = 0; i < kernel_free_count; ++i)
                if (a.start >= kernel_free[i].start && a.end <= kernel_free[i].end) ok = 1;
            if (ok) continue;
            hex_message("MODULE KERNEL PIECE ", a.start); hex_message("  END ", a.end);
            save_boot_kernel();
            return 1;
        }
    return 0;
}
/* The libcd names this program calls or has: a trampoline for each. */
static int own_names(struct placement *p, int guard) {
    for (uint32_t i = 0; i < facts.layout.call_count + p->hooks.entry_count; ++i) {
        uint16_t name = i < facts.layout.call_count ? (uint16_t)facts.layout.calls[i].name : p->hooks.entry_names[i - facts.layout.call_count];
        if (share_slot(&p->own, name) != NO_SLOT || (guard && name == PV2_LIBCD_dma_execute)) continue;
        if (p->own.count >= SHARE_NAMES || name >= 256u) return -1;
        p->own.names[p->own.count++] = (uint8_t)name;
    }
    return 0;
}
/* A program that keeps something in temporary registers over calls (image_facts.h, kept_temps): its calls of libcd go
 * through a guard, which saves them. Trampoline k: lui at,hi(hook); j guard; ori at,at,lo(hook). The guard, in front
 * of them:
 *
 *   addiu sp,sp,-64; sw ra,16(sp); sw t0..t9,20..56(sp); jalr at; nop; lw ra,16(sp); lw t0..t9; jr ra; addiu sp,sp,64
 *
 * dma_execute has none: it takes seven parameters, and only the movie library calls it, from the interrupt. */
enum { GUARD_BYTES = 27u * 4u, GUARD_SLOT = 12u, GUARD_FEW = 3u, GUARD_MANY = 512u };
static void plan_guard(struct pv2_resident_request *request, struct placement *p) {
    if (facts.kept_temps < GUARD_FEW || (p->tramp_bytes && p->own.slots)) return;
    hex_message("REGISTERS KEPT OVER CALLS ", facts.kept_temps);
    if (!p->tramp_bytes && !own_names(p, 1)) {
        const uint32_t bytes = GUARD_BYTES + GUARD_SLOT * p->own.count;
        p->guard = more_room(request, p, bytes, facts.kept_temps < GUARD_MANY ? 2 : 0);
        if (p->guard) { p->tramp_bytes = bytes; return; }
    }
    message("NO ROOM TO SAVE THEM");
}
void guard_part(uint32_t *to, int tail) {
    if (tail) { *to++ = 0x0020f809u; *to++ = 0; } else *to++ = 0x27bdffc0u;
    const uint32_t op = tail ? 0x8fa00000u : 0xafa00000u;
    *to++ = op | 0x001f0010u;
    for (uint32_t k = 0; k < 10u; ++k) *to++ = op | (k < 8u ? k + 8u : k + 16u) << 16 | (20u + 4u * k);
    if (tail) { *to++ = 0x03e00008u; *to = 0x27bd0040u; }
}
static void install_guard(struct pv2_target *t, const struct placement *p) {
    uint32_t at = p->tramp, words[GUARD_HEAD + GUARD_TAIL];
#define PUT(word) (tput32(t, at, (word)), at += 4u)
    guard_part(words, 0); guard_part(words + GUARD_HEAD, 1);
    for (uint32_t k = 0; k < GUARD_HEAD + GUARD_TAIL; ++k) PUT(words[k]);
    for (uint32_t k = 0; k < p->own.count; ++k) {
        const uint32_t hook = placed_hook(p, p->own.names[k]);
        PUT(0x3c010000u | hook >> 16); PUT(0x08000000u | ((p->tramp >> 2) & 0x03ffffffu)); PUT(0x34210000u | (hook & 0xffffu));
    }
#undef PUT
}
/* Sharing: the boot EXE's own calls go through trampolines too, which lead the extra block. Only if it can run again
 * after a module, that is if some module leaves its text alone (Bushido Blade 2's film player). Else the room is
 * better used, for the idle poll. */
static int plan_own_trampolines(const struct pv2_target *t, struct placement *p) {
    int returns = 0;
    for (uint32_t m = 0; m < module_count; ++m)
        if (module_forbid[m].end && (module_text[m].end <= t->base || module_text[m].start >= t->base + t->size)) returns = 1;
    if (!returns) return 0;
    p->own.reset_cb = facts.reset_callback;
    if (own_names(p, 0)) return -1;
    p->own.slots = facts.own_callbacks ? facts.callback_slots : 0; p->own.ds_reading = facts.ds_reading;
    p->tramp_bytes = SHARE_SLOT * p->own.count + (p->own.slots ? SHARE_COMMON : 0u);
    return 0;
}
/* `bytes` of dead libcd code in the text, 0: no room. p: clear of the entry
 * jumps and the halt loop in it. */
static uint32_t text_room(const struct pv2_target *t, const struct placement *p, uint32_t bytes) {
    const struct pv2_layout_result *layout = &facts.layout;
    const uint32_t veneers = p ? p->hooks.entry_count : 0;
    for (uint32_t i = 0; i < layout->range_count; ++i) {
        uint32_t end = layout->ranges[i].end & ~3u;
        if (end > t->base + t->size) end = t->base + t->size;
        while (end >= layout->ranges[i].start + bytes && end - bytes >= t->base) {
            const uint32_t was = end;
            for (uint32_t e = 0; e < veneers + 2u; ++e) {
                const uint32_t at = e < veneers ? p->hooks.entries[e] : e == veneers ? t->entry : p ? t->halt_at : 0;
                if (at && overlaps((struct pv2_range){end - bytes, end}, (struct pv2_range){at, at + 8u})) end = at & ~3u;
            }
            if (end == was) return end - bytes;
        }
    }
    return 0;
}
_Static_assert(HALT_BYTES == 8u, "text_room");
static int entry_patchable(const struct pv2_target *t) {
    return t->entry >= t->base && t->entry + 8u <= t->base + t->size && !(t->entry & 3u);
}
/* Should a module call the boot EXE's resident instead of having its own? Only if its own needs room outside its text
 * or finds none, and only while the shared one can still fit:
 *
 *   - every analysed module must leave RAM below its text alone, as a stream resident never fits in kernel RAM alone,
 *   - no earlier module has segments of its own, which take kernel RAM (NHL 98),
 *   - without room in the boot EXE's libcd the common kernel RAM holds at least this module's resident (Namco Museum 3). */
static int want_sharing(const struct pv2_target *t, const struct placement *p, int placed, uint32_t need, int part) {
    uint32_t low = 0x80200000u, room = 0;
    for (uint32_t m = 0; m < module_count; ++m)
        if (module_forbid[m].end && module_forbid[m].start < low) low = module_forbid[m].start;
    for (uint32_t i = 0; i < share_kfree_count; ++i) room += share_kfree[i].end - share_kfree[i].start;
    if (share_off || HANDED(modules[t->index].lba) || (boot_again && !part) || t->by_table || t->summed || redirect.count > SHARED_MODULES || (low == 0x80010000u && (p->stream || room < need))) return 0;
    for (uint32_t i = 0; i + 1u < redirect.count; ++i) if (redirect.e[i].flags & MODULE_SEGMENTS) return 0;
    return !placed || outside_text(t, p);
}
/* The free range outside the text that holds a piece; end 0: none. */
static struct pv2_range free_range(const struct pv2_target *t, struct pv2_range a) {
    for (uint32_t i = 0; i < kernel_free_count; ++i)
        if (a.start >= kernel_free[i].start && a.end <= kernel_free[i].end) return kernel_free[i];
    return a.start >= t->win.start && a.end <= t->win.end ? t->win : (struct pv2_range){0, 0};
}
/* The resident's pieces outside a module's text, one segment per free range. */
static const char *plan_segments(struct pv2_target *t, const struct placement *p) {
    struct pv2_range from[PV2_SEGMENTS];
    t->seg_count = 0;
    for (uint32_t c = 0; t->module && c < piece_count(p); ++c) {
        struct pv2_range a = piece(p, c);
        if (!a.end || (a.start >= t->base && a.end <= t->base + t->size)) continue;
        const struct pv2_range r = free_range(t, a);
        if (!r.end) return "RESIDENT PIECE MISPLACED";
        uint32_t k;
        for (k = 0; k < t->seg_count && from[k].start != r.start; ++k) { }
        if (k == t->seg_count) {
            if (k + 1u == PV2_SEGMENTS) return "TOO MANY RESIDENT SEGMENTS";   /* the last one: starter_at */
            from[k] = r; t->seg[k] = (struct pv2_range){a.start, 0}; ++t->seg_count;
        }
        if (a.start < t->seg[k].start) t->seg[k].start = a.start;
        /* Whole words, as note_image counts them: what is behind an odd end would stay from an earlier program. */
        if (a.end > t->seg[k].end) t->seg[k].end = (a.end + 3u) & ~3u;
    }
    if (t->module && t->by_table && (p->load_exec & PV2_NEED_LOAD_EXEC)) {
        if (t->seg_count + 1u == PV2_SEGMENTS) return "TOO MANY RESIDENT SEGMENTS";
        t->seg[t->seg_count++] = (struct pv2_range){K_LOAD_EXEC, K_LOAD_EXEC + 4u};
    }
    if (t->module && t->starter_at) t->seg[t->seg_count++] = (struct pv2_range){t->starter_at, t->starter_at + PV2_STARTER_MAX};
    uint32_t bytes = sizeof(struct pv2_module_record);
    for (uint32_t k = 0; k < t->seg_count; ++k) bytes += t->seg[k].end - t->seg[k].start;
    return bytes > t->record_room && t->module ? "NO ROOM FOR THE MODULE'S RECORD" : 0;
}
/* The boot EXE's resident again, placed so that modules can be read and may return, as far as that does not cost
 * LoadExec:
 *
 *   TEXTS    clear of the texts of the modules whose entry leads to the starter. Bursts and idle poll may go for it:
 *            a program that cannot be loaded is worse.
 *   HOME     its data inside the boot EXE: the module starter can bring the rest again when a module returns
 *   ALL      the same for modules that lie inside the boot EXE (Breath of Fire III)
 *
 * A loader (facts: no calls of libcd) needs none of its data again: it comes back as it was at the start (King's
 * Field). */
static int loader(void) { return facts.status == PV2_FACTS_NO_CALLS; }
static void place_for_modules(struct pv2_target *t, struct placement *p, struct pv2_resident_request *request, struct pv2_resident_result *result) {
    enum { TEXTS = 1, HOME = 2, ALL = 4 };
    static const uint8_t order[] = {TEXTS | HOME | ALL, TEXTS | HOME, TEXTS, 0};
    const int load_exec = result->load_exec;
    int want = 0;
    for (uint32_t i = 0; i < redirect.count; ++i) {
        if (redirect.e[i].flags & MODULE_ENTRY) want |= TEXTS;
        if (redirect.e[i].flags & MODULE_BACK) want |= HOME | ALL;
    }
    if (want & HOME && loader()) { t->home = HOME_AGAIN; want = TEXTS; }
    if (!want) return;
    int plain = 0;   /* bursts, idle poll with the texts alone */
    if (want & HOME) {
        keep_texts = 1;
        if (!place_resident(request, p, result) && result->load_exec == load_exec) plain = (request->mode & PV2_NEED_BURST) | (result->use_idle != 0);
    }
    for (uint32_t k = 0;; ++k) {
        const int now = order[k] & want;
        keep_texts = now != 0; keep_home = (now & ALL) != 0;
        request->home = now & HOME ? (struct pv2_range){t->base, t->base + t->size} : (struct pv2_range){0, 0};
        if (now && (place_resident(request, p, result) || result->load_exec != load_exec)) continue;
        if ((now & HOME) && (plain & ~((request->mode & PV2_NEED_BURST) | (result->use_idle != 0)))) continue;
        place_resident(request, p, result);
        if (now & HOME) t->home = 1;
        if (want & ~now & HOME) message("NO ROOM FOR MODULE RETURN");
        return;
    }
}
/* A module that starts programs, its resident placed: once more with its data inside its text, if
 * that costs nothing else, so that they may return (payload/starter.c). */
static void place_at_home(struct pv2_target *t, struct placement *p, struct pv2_resident_request *request, struct pv2_resident_result *result) {
    const struct pv2_resident_result was = *result;
    const int mode = request->mode;
    if (loader()) { t->home = HOME_AGAIN; return; }
    request->home = (struct pv2_range){t->base, t->base + t->size};
    t->home = !place_resident(request, p, result) && request->mode == mode && result->use_idle == was.use_idle && result->load_exec == was.load_exec;
    if (!t->home) {
        message("NO ROOM FOR MODULE RETURN");
        request->home = (struct pv2_range){0, 0};
        request->mode = mode; place_resident(request, p, result);
    }
}
/* Which modules with segments can be read into RAM (module_readable)? Their entry leads to the starter, and no piece
 * of the boot EXE's resident outside it lies where the text goes: that resident runs until the game jumps into the
 * module. A module that lies over the boot EXE's own libcd code is loaded by another module, not by the boot EXE. One
 * that can be started neither this way nor by name (LoadExec) is reported. */
static void mark_readable(const struct pv2_target *t, const struct placement *p) {
    int by_name = p->load_exec & PV2_NEED_LOAD_EXEC;
    for (uint32_t i = 0; i < redirect.count; ++i) by_name |= redirect.e[i].flags & MODULE_LOADS;
    for (uint32_t i = 0; i < redirect.count; ++i) {
        struct pv2_redirect_entry *e = &redirect.e[i];
        e->flags &= ~MODULE_READABLE;
        int clear = (e->flags & MODULE_ENTRY) != 0;
        for (uint32_t c = 0; c < piece_count(p); ++c) {
            const struct pv2_range a = piece(p, c);
            if ((a.start < t->base || a.end > t->base + t->size) && overlaps(a, module_text[entry_module[i]])) clear = 0;
        }
        if (clear) e->flags |= MODULE_READABLE;
        if ((e->flags & MODULE_REFUSED) || module_readable(i) || (loader() && modules[entry_module[i]].boot)) continue;
        hex_message(by_name ? "MODULE ONLY BY LOADEXEC, ENTRY " : "NO ROOM TO LOAD MODULE, ENTRY ", i);
        if (!by_name) warn(WARN_MODULE_ROOM);
    }
}
/* The stack of the VBlank tick, callbacks of the game included. The deepest use measured was 720 bytes (Need for
 * Speed III); a larger one cost other games their room. */
enum { STREAM_BUFFER = 2352u, IRQ_STACK = 1280u };

/* Does the start-up code end with "jr ra" after main? Then the program goes back to the one that started it with BIOS Exec.
 * Or it only jumps to main (WWF In Your House, its films), and that one has a "jr ra" of its own: before the next function begins. */
static int returns(const struct pv2_target *t) {
    uint32_t at = t->entry, jumped = 0, frames = 0, most = 400u;
    for (uint32_t n = 0; n < most && at >= t->base && at - t->base < t->size; ++n) {
        const uint32_t w = *(const uint32_t *)(const void *)(t->data + (at - t->base)), op = w >> 26, fn = op ? 64u : w & 63u;
        if (w == 0x03e00008u) return 1;
        if (jumped && w >> 16 == 0x27bdu && w & 0x8000u) { most = 4096u; if (++frames > 1u) return 0; }   /* addiu sp, sp, -n */
        if (frames) { at += 4u; continue; }
        if (fn == 8u || fn == 13u) return 0;          /* jr, break */
        jumped = op == 2u;
        if (jumped) at = 0x80000000u | (w & 0x3ffffffu) << 2;
        else at += op == 3u || fn == 9u ? 8u : w >> 16 == 0x1000u ? 4u + (uint32_t)(int16_t)w * 4u : 4u;
    }
    return 0;
}
/* Where the resident is, and what it has. */
uint32_t boot_places;
static uint32_t places_of(const struct placement *p) {
    uint32_t h = (uint32_t)(p->payload - pv2_payloads) ^ (uint32_t)p->mode << 4 ^ (uint32_t)p->load_exec << 5 ^ (p->thunk ? 4u : 0u) ^ (p->use_idle ? 8u : 0u);
    for (uint32_t c = 0; c < piece_count(p); ++c) h = (h ^ piece(p, c).start) * 16777619u;
    return h;
}
/* Does the program itself let the drive play or read on (Play, ReadN, ReadS: CdControl)? Only the payload with the worker does. */
static int plays(const struct pv2_target *t) {
    for (uint32_t i = 0; i < facts.layout.call_count; ++i) {
        const uint16_t name = facts.layout.calls[i].name;
        if (name != PV2_LIBCD_CdControl && name != PV2_LIBCD_CdControlF && name != PV2_LIBCD_CdControlB) continue;
        const uint32_t *const w = (const uint32_t *)(const void *)(t->data + (pv2_call_pc(&facts.layout.calls[i]) - t->base));
        for (int k = 1; k > -8; k = k > 0 ? -1 : k - 1) {   /* li $a0,command: in the delay slot or before the call */
            if ((w[k] | 0x10000000u) >> 16 != 0x3404u) continue;
            if ((w[k] & 0xffffu) < 32u && (1u << 3 | 1u << 6 | 1u << 0x1b) >> (w[k] & 31u) & 1u) return 1;
            break;
        }
    }
    return 0;
}
/* The payload variant for what the program calls. */
static const char *choose_payload(struct placement *p, int mode) {
    /* The disc is changed from the VBlank interrupt: only the largest variant has one. */
    const struct pv2_payload *const largest = pv2_payloads + PV2_PAYLOAD_VARIANTS - 1u;
    p->payload = pv2_resident_hooks(pv2_payloads, PV2_PAYLOAD_VARIANTS, &facts.layout, &p->hooks);
    if ((mode & (PV2_NEED_CHANGE | PV2_NEED_WORKER)) && p->payload != largest) {
        p->payload = pv2_resident_hooks(largest, 1, &facts.layout, &p->hooks);
        p->by_choice = !(mode & PV2_NEED_CHANGE);
    }
    if (!p->payload) return HOOKS_BAD;
    pv2_payload_tracks(p->payload, discs.tracks);
    p->stream = p->payload->stream_config.chunk != 0xffffu;
    return 0;
}
/* Which of the ways to start another program must be ours (PV2_NEED_LOAD_EXEC, PV2_NEED_LOAD, PV2_NEED_EXEC), 0: none. A module's LoadExec needs
 * an overlay: without one modules read the disc unpatched (pack_module). The only module has none to start but itself (Wizardry). */
static int starts_others(const struct pv2_target *t, int mode) {
    if (!module_count || !((mode & PV2_NEED_REDIRECT) || (g.overlay && redirect.count && (!t->module || t->boot || module_count > 1)))) return 0;
    int needs = t->by_table ? PV2_NEED_LOAD_EXEC : 0;
    for (uint32_t i = 0; i < facts.exec_sites; ++i) needs |= facts.exec_function[i] > 0x42u ? PV2_NEED_LOAD_EXEC : PV2_NEED_LOAD;
    for (uint32_t i = 0; facts.exec_stub && i < module_count; ++i) if (HANDED(modules[i].lba)) needs |= PV2_NEED_EXEC;
    return needs;
}
/* What the resident needs for the way the program reads. Stream variant (CdReady, CdGetSector, ready callbacks):
 * sectors come from the raw image, in disc mode from the data track's own file, so the modes with 2340 and 2328 bytes
 * have real headers. Its sector buffer is the extra block placed with the resident. */
static int read_needs(struct placement *p, int mode) {
    if (p->stream) {
        if (g.data_fd != 0xff) mode &= ~PV2_NEED_DISC;
        else message("STREAM: 2048-BYTE SECTORS ONLY");
        mode |= PV2_NEED_STREAM | PV2_NEED_SCAN | PV2_NEED_MDEC;
        if (!facts.detected.count[PV2_LIBCD_StCdInterrupt]) mode |= PV2_NEED_PACE;
        if (g.sound_map) mode |= PV2_NEED_SOUND | PV2_NEED_SKIP;
        if (g.music) mode |= PV2_NEED_MUSIC;
        if (p->whole) mode |= PV2_NEED_WHOLE;
        p->scratch_bytes = STREAM_BUFFER + IRQ_STACK;
    }
    if ((mode & PV2_NEED_SUBQ) && p->payload->subq_find.chunk >= p->payload->chunk_count) mode &= ~PV2_NEED_SUBQ;
    return mode;
}
/* A module that starts others: not at the price of a resident outside its text, which takes more than LoadExec. */
static int place_starting_module(struct pv2_target *t, struct placement *p, struct pv2_resident_request *request, struct pv2_resident_result *result) {
    const int wanted = request->load_exec, without = wanted & PV2_NEED_AUDIO;
    request->load_exec = without;
    const int inside = !place_resident(request, p, result) && !outside_text(t, p);
    request->load_exec = wanted;
    const int failed = place_resident(request, p, result);
    if (!inside || (!failed && !outside_text(t, p))) return failed;
    message("NO MODULE ROOM FOR LOADEXEC HOOK");
    request->load_exec = without;
    return place_resident(request, p, result);
}
static const char *no_room_for_shared(const struct placement *p, uint32_t need) {
    hex_message("SHARED RESIDENT BYTES NEEDED ", need + p->tramp_bytes);
    hex_message("  VARIANT ", (uint32_t)(p->payload - pv2_payloads));
    for (uint32_t i = 0; i < kernel_free_count; ++i)
        if (kernel_free[i].end > kernel_free[i].start) { hex_message("  KERNEL ", kernel_free[i].start); hex_message("    TO ", kernel_free[i].end); }
    return SHARE_FAILED;
}
static const char *no_room(const struct pv2_target *t, uint32_t need) {
    const struct pv2_layout_result *layout = &facts.layout;
    uint32_t lib = 0, ker = 0;
    for (uint32_t i = 0; i < layout->range_count; ++i) lib += layout->ranges[i].end - layout->ranges[i].start;
    for (uint32_t i = 0; i < kernel_free_count; ++i) ker += kernel_free[i].end - kernel_free[i].start;
    hex_message("RESIDENT BYTES NEEDED ", need);
    hex_message("  FREE IN DEAD LIBCD ", lib);
    hex_message("  FREE IN KERNEL RAM ", ker);
    hex_message("  STACK WINDOW ", t->win.end - t->win.start);
    return NO_ROOM;
}
/* The module starter: over any part of the text, which it brings back like the segments. */
static uint32_t starter_room(const struct pv2_target *t) {
    const uint32_t inside = text_room(t, 0, PV2_STARTER_MAX);
    if (inside || t->size < PV2_STARTER_MAX + 8u) return inside;
    const uint32_t last = t->base + t->size - PV2_STARTER_MAX;   /* not over the entry */
    return t->entry + 8u <= last ? last : t->entry < t->base + PV2_STARTER_MAX ? 0 : t->base;
}
/* The module may return if that costs nothing else. One made for it (a demo, a menu) must: before the idle poll and bursts. */
static const char *place_returning(struct pv2_target *t, struct placement *p, struct pv2_resident_request *request, struct pv2_resident_result *result) {
    const struct pv2_resident_result was = *result;
    const int mode = request->mode;
    request->mode |= PV2_NEED_BACK;
    if (!place_resident(request, p, result) && result->load_exec == was.load_exec &&
        (facts.leaves_at || returns(t) || (request->mode == (mode | PV2_NEED_BACK) && result->use_idle == was.use_idle))) return 0;
    message("NO ROOM FOR MODULE RETURN");
    request->mode &= ~PV2_NEED_BACK;
    return place_resident(request, p, result) ? NO_ROOM : 0;
}
/* Fail closed: no two placed pieces may overlap. */
static const char *check_overlap(const struct placement *p) {
    const uint32_t count = piece_count(p);
    for (uint32_t c = 0; c < count; ++c) {
        const struct pv2_range a = piece(p, c);
        for (uint32_t k = a.end ? c + 1u : count; k < count; ++k)
            if ((k >= p->payload->chunk_count || (p->needed[k] && p->addr[k] < a.end)) && overlaps(a, piece(p, k))) {
                hex_message("OVERLAP AT ", a.start);
                return "RESIDENT PLACEMENT OVERLAP";
            }
    }
    return 0;
}
/* From the first to the last piece in the stack window. */
static struct pv2_range high_pieces(const struct pv2_target *t, const struct placement *p) {
    struct pv2_range high = {0xffffffffu, 0};
    for (uint32_t c = 0; c < piece_count(p); ++c) {
        const struct pv2_range a = piece(p, c);
        if (!a.end || a.start < t->win.start || a.start >= t->win.end) continue;
        if (a.start < high.start) high.start = a.start;
        if (a.end > high.end) high.end = a.end;
    }
    return high;
}
/* What the resident must contain and where it goes: in p, and in t what the module starter must know. Returns why not, or 0. */
static const char *plan_resident(struct pv2_target *t, int mode, struct placement *p) {
    const char *why;
    __builtin_memset(p, 0, sizeof *p);
    if ((why = choose_payload(p, mode))) return why;
    mode &= ~PV2_NEED_WORKER;

    /* The room: libcd's dead code (facts), the stack window, kernel RAM. */
    stack_window(t);
    const struct pv2_range moved = kernel_moved;
    kernel_ranges(t, &facts);
    /* A module can discover persistent kernel tables that earlier modules used. Stop before
     * writing the rest of the pack twice. The retry keeps the newly discovered reservation. */
    if (t->module && (moved.start != kernel_moved.start || moved.end != kernel_moved.end) &&
        module_ram_taken(1)) return REPACK;
    if (!t->module) claim_kernel_ram();
    if (t->module && !t->boot) module_demands(t);
    const int part = part_of_boot(t, &facts);
    if (part) { message("MODULE INSIDE BOOT EXE"); kernel_free_count = 0; }   /* no RAM of its own, only the shared resident */
    if ((!t->module || t->first) && module_ram_taken(0)) return REPACK;
    int share_idle = 0;
    p->sector_frame = facts.sector_frame; p->whole = facts.whole_reads != 0;
    p->sharing = !t->module && shared_count;
    if (p->sharing && (why = share_hooks(&facts, p, &share_idle))) return why;

    /* What must be in it. */
    const int starts = starts_others(t, mode), by_name = starts | (p->stream && discs.tracks > 1 ? PV2_NEED_AUDIO : 0);
    mode = read_needs(p, mode);
    if (p->sharing && plan_own_trampolines(t, p)) return SHARE_FAILED;
    /* VSync wait idle pumping: optional, dropped first if it does not fit. */
    p->use_idle = facts.idle_found == 1;
#ifdef PV2_NO_IDLE
    p->use_idle = 0;
#endif
    if (facts.idle_found < 0) message("VSYNC WAIT AMBIGUOUS");
    if (t->module) { t->starter_at = t->back = t->notes = 0; t->halt_at = 0; t->halt_at = text_room(t, p, HALT_BYTES); }
    struct pv2_resident_request request = {
        .payload = p->payload, .layout = &facts.layout, .names = p->hooks.names,
        .name_count = p->hooks.name_count, .called_count = p->hooks.called_count, .sure_count = p->hooks.sure_count,
        .entries = p->hooks.entries, .entry_count = p->hooks.entry_count,
        .kernel = kernel_free, .kernel_count = kernel_free_count,
        .window = t->win, .mode = mode, .use_idle = p->use_idle || share_idle, .load_exec = by_name,
        /* Who has the player does not load another. Who drives the MDEC without it has one of its own (Metal Gear Solid). */
        .may_drop_scan = facts.detected.count[PV2_LIBCD_StCdInterrupt] ? 1 : facts.decodes ? 2 : 0,
        .allow_window = !t->module || t->hi_data, .scratch_bytes = p->scratch_bytes + p->tramp_bytes,
        .reserve_live = t->module ? module_reserve : boot_reserve, .context = t
    };
    share_window = t->win; sharing = p->sharing; keep_texts = keep_home = 0;
    sector_stack(&request, p);
    plan_guard(&request, p);

    /* Where it goes. */
#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PLACEMENT)
    if (!t->module) log_placement_inputs(&request);
#endif
    struct pv2_resident_result result;
    const int failed = t->module && !t->first && starts ? place_starting_module(t, p, &request, &result) : place_resident(&request, p, &result);
    t->home = 0;
    if ((!t->module || t->first) && !failed) place_for_modules(t, p, &request, &result);
#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PLACEMENT)
    if (!t->module) log_placement_result(p, &result, failed);
#endif
    if (failed == -1) return HOOKS_BAD;
    const uint32_t need = result.need_bytes + p->scratch_bytes;
    if (failed && p->sharing) return no_room_for_shared(p, need);
    p->scratch = result.scratch;
    if (t->module && !t->boot && want_sharing(t, p, !failed, need, part)) {
        if (!(why = share_module(t, &facts, p))) return 0;   /* t->shared */
        message(why);
    }
    if (failed) return no_room(t, need);
    if (t->module && !t->first && facts.starts_programs) place_at_home(t, p, &request, &result);
    if (t->module && !t->inside && entry_patchable(t) && (outside_text(t, p) || (t->apart && p->stream))) {
        t->starter_at = starter_room(t);   /* also to take the VBlank hook out when the module returns */
        if (t->starter_at && t->apart && (why = place_returning(t, p, &request, &result))) return why;
    }
    if (t->module && !t->inside && !t->starter_at && outside_text(t, p)) message("NO ROOM FOR THE MODULE STARTER");

    /* What it has got. */
    t->in_libcd = result.in_libcd;
    if (t->module && g.burst && !(request.mode & PV2_NEED_BURST)) message("NO ROOM FOR BURSTS: SLOW READS");
    resident_notices(t, result.lost);
    p->thunk = result.use_idle;
    p->use_idle = p->use_idle && result.use_idle;   /* the boot's own VSync wait (sharing may need the thunk only) */
    p->load_exec = result.load_exec;
    p->mode = (request.mode & ~PV2_OPTIONAL) | result.parts;
    p->worse = (g.burst && !(request.mode & PV2_NEED_BURST)) || (facts.idle_found == 1 && !p->use_idle && !plays(t)) || (by_name & ~result.load_exec);
    p->own.block = p->tramp = p->tramp_bytes ? result.scratch : 0;
    p->scratch = p->scratch_bytes ? result.scratch + p->tramp_bytes : 0;
    if (!t->module || t->first) { mark_readable(t, p); boot_places = places_of(p); }
    if (p->sharing && !facts.own_callbacks) facts.callback_slots = facts.ready_slot = 0;   /* other programs' memory */
    if ((why = check_overlap(p))) return why;
#if defined(PV2_TEST_CUE) && defined(PV2_TRACE_PIECES)   /* every placed piece (serial log), 0.8 s */
    for (uint32_t c = 0; c < piece_count(p); ++c) {
        struct pv2_range a = piece(p, c);
        if (a.end) { hex_message("PIECE AT ", a.start); hex_message("  BYTES ", a.end - a.start); }
    }
#endif
    t->high = high_pieces(t, p);
    return plan_segments(t, p);
}

/* Where calls and jumps to a libcd name go: its hook, or the boot's own
 * trampoline to it, or the guarded one. 0: not placed. */
static uint32_t name_target(const struct placement *p, uint16_t name) {
    const uint32_t target = placed_hook(p, name);
    const uint32_t k = share_slot(&p->own, name);
    if (!target || !p->tramp_bytes || k == NO_SLOT) return target;
    return p->tramp + (p->guard ? GUARD_BYTES + GUARD_SLOT * k : SHARE_SLOT * k);
}
static int add_patch(struct pv2_target *t, uint32_t at, uint32_t target, patch_kind kind) {
    const uint32_t off = at - t->base;
    if ((!target && kind != PATCH_WORD && kind != PATCH_BOUND_WORD) || (at & 3u) ||
        off >= t->size || off - t->hole_at < t->hole || plan.count >= PATCH_PLAN_MAX_ENTRIES) return -1;
    plan.entries[plan.count++] = (patch_entry){.address = at, .expected = tget32(t, at), .replacement = target,
                                               .dependencies = 1, .kind = (uint8_t)kind};
    return 0;
}
int bound_word(struct pv2_target *t, uint32_t at, uint32_t replacement) { return add_patch(t, at, replacement, PATCH_BOUND_WORD); }
int bound_pair(struct pv2_target *t, uint32_t at, uint32_t first, uint32_t second) {
    return bound_word(t, at, first) || bound_word(t, at + 4u, second);
}
/* The packer edits a staged entry after it has saved the patched instructions for the starter. */
void patch_staged_pair(uint32_t *words, uint32_t at, uint32_t first, uint32_t second) {
    const patch_image image = {at, 2, words, 1, 0, 0};
    plan.count = 2;
    plan.required_dependencies = plan.resolved_dependencies = 1;
    plan.entries[0] = (patch_entry){at, words[0], first, 0, 1, PATCH_BOUND_WORD};
    plan.entries[1] = (patch_entry){at + 4u, words[1], second, 0, 1, PATCH_BOUND_WORD};
    if (patch_plan_validate(&image, &plan, 0) != PATCH_OK) die("MODULE ENTRY PLAN FAILED");
    words[0] = first; words[1] = second;
}
/* `plan`: every call site of the image, checked against its instructions and
 * the placed resident. */
static const char *plan_patches(struct pv2_target *t, struct placement *p) {
    const struct pv2_layout_result *layout = &facts.layout;
    patch_image words = {t->base, t->size / 4u, (const uint32_t *)(uintptr_t)t->data, 1, t->hole_at / 4u, t->hole / 4u};
    struct pv2_range code = {0xffffffffu, 0};
    for (uint32_t c = 0; c < piece_count(p); ++c) {
        struct pv2_range a = piece(p, c);
        if (!a.end || c == p->payload->chunk_count) continue;
        if (a.start < code.start) code.start = a.start;
        if (a.end > code.end) code.end = a.end;
    }
    plan.count = 0;
    plan.required_dependencies = plan.resolved_dependencies = 1;
    plan.jump_base = code.start; plan.jump_words = (code.end - code.start + 3u) / 4u;
    if (layout->check_pc)
        plan.count = pv2_check_patch(plan.entries, layout->check_pc, tget32(t, layout->check_pc), european());
    for (uint32_t i = 0; i < layout->call_count; ++i)
        if (!pv2_leave_word(&p->hooks, &layout->calls[i], tget32(t, pv2_call_pc(&layout->calls[i]))) &&
            add_patch(t, pv2_call_pc(&layout->calls[i]), name_target(p, layout->calls[i].name), PATCH_RETARGET)) return HOOKS_BAD;
    if (p->load_exec & ~PV2_NEED_AUDIO) {
        uint32_t load_exec = placed_at(p, &p->payload->load_exec), load = placed_at(p, &p->payload->load);
        for (uint32_t i = 0; i < facts.exec_sites; ++i) {
            const uint32_t fn = facts.exec_function[i], both = fn == 0x43u;   /* li t2,0xa0 in front of it: move a1,zero */
            if (fn != 0x41u && add_patch(t, facts.exec_site[i] - 4u * both, both ? 0x00002821u : fn == 0x51u ? load_exec : load, both ? PATCH_WORD : PATCH_RETARGET)) return HOOKS_BAD;
        }
        hex_message("BIOS LOADEXEC/LOAD CALLS HOOKED ", facts.exec_sites);
    }
    if (p->use_idle) {
        if (add_patch(t, facts.idle.hook, placed_at(p, &p->payload->idle_thunk), PATCH_JAL)) return HOOKS_BAD;
        if (patch_plan_validate(&words, &plan, 0) != PATCH_OK) {
            --plan.count; p->use_idle = 0; message("VSYNC IDLE POLL: BAD PLAN");
        }
    }
    if (p->use_idle) hex_message("VSYNC IDLE POLL HOOKED AT ", facts.idle.hook);
    if (facts.heap_at && bound_word(t, facts.heap_at, 0x3484e000u)) return HOOKS_BAD;   /* ori a0,a0 */
    if (t->halt_at && bound_pair(t, t->halt_at, 0x1000ffffu, 0)) return HOOKS_BAD;   /* b .; nop */
    for (uint32_t e = 0; e < p->hooks.entry_count; ++e) {
        const uint32_t at = p->hooks.entries[e], target = name_target(p, p->hooks.entry_names[e]);
        const int jump = target && ((at + 4u) & 0xf0000000u) == (target & 0xf0000000u);
        if (bound_pair(t, at, jump ? 0x08000000u | ((target >> 2) & 0x03ffffffu) : 0x03e00008u,
                       jump ? 0 : 0x00001021u)) return HOOKS_BAD;
    }
    for (uint32_t i = 0; i < 2u && facts.cd_init[i]; ++i) {
        if (bound_pair(t, facts.cd_init[i], 0x03e00008u, 0x24020001u)) return HOOKS_BAD;   /* jr ra; li v0,1 */
        hex_message("BIOS CD-INIT LEFT OUT AT ", facts.cd_init[i]);
    }
    for (uint32_t i = 0; p->load_exec & ~PV2_NEED_AUDIO && i < facts.exec_sites; ++i) {
        const uint32_t at = facts.exec_site[i], start = facts.exec_function[i] & 2u;
        if ((facts.exec_function[i] & ~2u) != 0x41u) continue;
        /* Copied Load and Exec, or LoadTest's stub and its argument in the delay slot. */
        const uint32_t to = placed_at(p, start ? &p->payload->load_exec : &p->payload->load);
        if (bound_word(t, at, (start ? 0x0c000000u : 0x08000000u) | (to >> 2 & 0x03ffffffu)) ||
            (!start && bound_word(t, at + 4u, 0x34a50001u))) return HOOKS_BAD;
    }
    if ((p->load_exec & PV2_NEED_EXEC) &&
        bound_pair(t, facts.exec_stub, 0x08000000u | (placed_at(p, &p->payload->exec_program) >> 2 & 0x03ffffffu), 0)) return HOOKS_BAD;
    if (t->module && (p->mode & PV2_NEED_BACK) && facts.leaves_at &&
        bound_pair(t, facts.leaves_at, 0x08000000u | (placed_at(p, &p->payload->back) >> 2 & 0x03ffffffu), 0x00808021u)) return HOOKS_BAD;
    if (p->stream && movie_library(t, placed_at(p, &p->payload->stream_config), p->scratch)) return HOOKS_BAD;
    patch_result pr = patch_plan_validate(&words, &plan, 0);
    if (pr != PATCH_OK) { hex_message("PLAN REJECTED ", pr); return "PLAN VALIDATION FAILED"; }
    for (uint32_t c = 0; c < piece_count(p); ++c) {
        const struct pv2_range a = piece(p, c);
        for (uint32_t i = 0; a.end && i < plan.count; ++i)
            if (overlaps(a, (struct pv2_range){plan.entries[i].address, plan.entries[i].address + 4u}))
                return "CALL SITE IN THE RESIDENT";
    }
    return 0;
}

/* ---- install ---- */
/* Sony's movie library, which stays, selects and requests each sector on the CD controller itself. That would stop
 * the sound of the film (payload/v2_stream.c), so its pointers to the four registers, words side by side, get another
 * place: four bytes nobody needs. All other code that uses them is replaced, or only clears (libcd_layout.c). */
int movie_library(struct pv2_target *t, uint32_t to, uint32_t buffer) {
    const uint32_t *const text = (const uint32_t *)(uintptr_t)t->data, *w = text, *const end = w + (t->size - t->hole) / 4u;
    for (int was = 0, is; w < end; ++w, was = is) {
        /* In the whole-sector mode it reads the sector's place from the data register, four bytes onto its stack, and
         * copies them with lwl, lwr, a pause, swl and swr into the frame's header in its ring (StHEADER.loc). Some
         * games end their films by it (Wipeout 3): here it comes from the sector buffer. */
        const uint32_t r = *w & 0x1f0000u;
        const uint32_t offset = (uint32_t)(w - text) * 4u, pc = t->base + offset + (offset >= t->hole_at ? t->hole : 0);
        if (offset == t->hole_at && t->hole) was = 0;
        const uint32_t next = offset < t->hole_at && t->hole ? t->hole_at - offset : (uint32_t)(end - w) * 4u;
        if (buffer && next >= 20u && *w - r == 0x8ba0002bu && (w[3] & 0xfc1fffffu) == (0xa800001fu | r)) {
            if (bound_pair(t, pc, 0x3c000000u | r | (buffer + 0x8000u) >> 16,
                          0x8c000000u | r << 5 | r | (buffer & 0xffffu)) ||
                bound_pair(t, pc + 12u, 0, (w[4] & 0x03ffffffu) | 0xac000000u)) return -1;
        }
        is = (*w & 0x5ffffffcu) == 0x1f801800u;
        if (is && (was || (next >= 8u && (w[1] & 0x5ffffffcu) == 0x1f801800u)) &&
            bound_word(t, pc, to + (*w & 3u))) return -1;
    }
    return 0;
}
#define STREAM(field, value) SET(t, sc, cd_stream_config, field, value)
static const char *install_stream(struct pv2_target *t, const struct placement *p) {
    const struct pv2_libcd_result *found = &facts.detected;
    uint32_t sc = placed_at(p, &p->payload->stream_config), irq = placed_at(p, &p->payload->vblank);
    if (!sc || !p->scratch || !irq) return "PAYLOAD STREAM CONFIG MISSING";
    STREAM(buffer, p->scratch); STREAM(capacity, STREAM_BUFFER);
    if (facts.plain_read_mode) STREAM(read_mode, 0);
    /* CdRead2_95 (1995-era CdRead2, replaced) installs the game's kept
     * stream library callbacks: refuse a game that calls it without them. */
    uint32_t ready = found->count[PV2_LIBCD_data_ready_callback] == 1 ? found->address[PV2_LIBCD_data_ready_callback] : 0;
    uint32_t interrupt = found->count[PV2_LIBCD_StCdInterrupt] == 1 ? found->address[PV2_LIBCD_StCdInterrupt] : 0;
    for (uint32_t k = 0; k < facts.layout.call_count; ++k)
        if (facts.layout.calls[k].name == PV2_LIBCD_CdRead2_95 && (!ready || !interrupt)) return "CDREAD2 WITHOUT STREAM LIBRARY";
    if (facts.ready_slot) STREAM(ready_slot, facts.ready_slot);
    STREAM(ds_reading, facts.ds_reading ? facts.ds_reading : sc);   /* sc: the magic number */
    STREAM(overlay_check, p->mode & PV2_NEED_SCAN ? placed_at(p, &p->payload->overlay_check) : 0);
    STREAM(audio, p->load_exec & PV2_NEED_AUDIO ? placed_at(p, &p->payload->audio) : 0);
    STREAM(mdec, p->mode & PV2_NEED_MDEC ? placed_at(p, &p->payload->mdec) : 0);
    const int music = PV2_HAS_MUSIC(p->mode | p->load_exec);
    STREAM(sound, p->mode & PV2_NEED_SOUND ? placed_at(p, music ? &p->payload->music : &p->payload->sound) : 0);
    STREAM(music, music ? 2 : 0);
    STREAM(skip, p->mode & PV2_NEED_SKIP ? placed_at(p, &p->payload->skip) : 0);
    STREAM(sector_lines, g.sector_lines);
    STREAM(pace, (p->mode & (PV2_NEED_MDEC | PV2_NEED_PACE)) == (PV2_NEED_MDEC | PV2_NEED_PACE) ? placed_at(p, &p->payload->pace) : 0);
    if (t->kuseg) ready &= 0x1fffffffu;   /* cd_stream_skip compares it with what the program passes */
    STREAM(st_data_ready, ready); STREAM(st_interrupt, interrupt);
#undef STREAM
    /* VBlank interrupt entry (payload v2_irq.S): its private stack is the
     * rest of the extra block. */
    SET(t, irq, pv2_irq, stack_top, (p->scratch + p->scratch_bytes - 8u) & ~7u);
    SET(t, irq, pv2_irq, acknowledge, (uint32_t)(uintptr_t)counter_flag());
    const uint32_t change = p->mode & PV2_NEED_CHANGE ? placed_at(p, &p->payload->change) : 0,   /* the lid is watched first */
                   threads = p->mode & PV2_NEED_THREADS ? placed_at(p, &p->payload->thread_tick) : 0,
                   tick = threads ? threads : change;
    if (tick) tput_call(t, placed_at(p, &p->payload->tick_call), tick);
    if (threads) {
        tput_call(t, placed_at(p, &p->payload->invoke_call), threads + PV2_THREAD_CALL);
        if (change) SET(t, placed_at(p, &p->payload->threads), pv2_threads, tick, change);
    }
    /* reclaimed kernel RAM: a VBlank there interrupted the resident, not the BIOS */
    for (uint32_t i = 0, k = 0; i < kernel_free_count && k < PV2_IRQ_OWN; ++i)
        if (kernel_free[i].end > kernel_free[i].start) {
            SET(t, irq, pv2_irq, own[k].start, kernel_free[i].start); SET(t, irq, pv2_irq, own[k].end, kernel_free[i].end); ++k;
        }
    return 0;
}
/* Licensing region from the boot file prefix (SxES/SxUS/SxPS/SxPM...). */
uint32_t boot_region(const char *boot) {
    const char *leaf = boot;
    for (const char *q = boot; *q; ++q) if (*q == '\\' || *q == '/' || *q == ':') leaf = q + 1;
    if ((leaf[0] | 32) != 's' || !leaf[1] || !leaf[2]) return 0;
    switch (leaf[2] | 32) {
    case 'e': return 0x45454353u;  /* "SCEE" */
    case 'u': return 0x41454353u;  /* "SCEA" */
    case 'p': return 0x49454353u;  /* "SCEI" */
    default: return 0;
    }
}
static void install_disc(struct pv2_target *t, const struct placement *p, uint32_t at) {
    const uint32_t find = (p->mode & PV2_NEED_SUBQ) ? placed_at(p, &p->payload->subq_find) : 0;
    SET(t, at, cd_disc_config, magic, CD_DISC_MAGIC);
    SET(t, at, cd_disc_config, scratch, p->scratch); SET(t, at, cd_disc_config, scratch_capacity, p->scratch_bytes);
    SET(t, at, cd_disc_config, subq_find, find);
    /* the rest in one piece */
#define SAME(ours, theirs) _Static_assert(PV2_DISC_ABOUT + offsetof(struct disc_about, ours) == offsetof(struct cd_disc_config, theirs), #ours)
    SAME(tracks, count); SAME(leadout, lead_out); SAME(data_sectors, data_sectors); SAME(region, region);
    SAME(subq_first, subq_first); SAME(subq_last, subq_last); SAME(track_lba, track_lba);
#undef SAME
    _Static_assert(PV2_DISC_TRACK_TABLE == offsetof(struct cd_disc_config, track_lba), "payload_reloc.h");
    for (uint32_t i = 0; i < (PV2_DISC_TRACK_TABLE - PV2_DISC_ABOUT) / 4u + discs.tracks; ++i)
        tput32(t, at + PV2_DISC_ABOUT + 4u * i, ((const uint32_t *)&about)[i]);
    if (find && about.subq && !t->module) hex_message("SUBCHANNEL Q OVERRIDES ", about.subq);
    for (uint32_t b = 0; b < p->scratch_bytes; b += 4) tput32(t, p->scratch + b, 0);
}
void read_starter(uint8_t *to) {
    struct file f;
    if (open_payload(&f, PV2_PAYLOAD_VARIANTS) || read_payload(&f, PV2_STARTER_FILE_OFFSET, to, PV2_STARTER_SIZE) || close_payload(&f)) die("MODULE STARTER READ FAILED");
}
/* What the LoadExec replacement needs; step: how this resident reads the disc. */
static void install_exec(struct pv2_target *t, const struct placement *p, uint32_t step) {
    const uint32_t at = t->exec_at;
    struct pv2_range own = {0xffffffffu, 0};   /* pieces in the way of some module's text */
    for (uint32_t c = 0; c < piece_count(p); ++c)
        for (uint32_t m = 0; m < module_count; ++m) {
            struct pv2_range a = piece(p, c);
            if (!overlaps(a, module_text[m])) continue;
            if (a.start < own.start) own.start = a.start;
            if (a.end > own.end) own.end = a.end;
        }
    if (!own.end) own.start = 0;
    SET(t, at, pv2_exec, step, g.overlay ? step : placed_at(p, &p->payload->file_step)); SET(t, at, pv2_exec, pack, !g.overlay);
    SET(t, at, pv2_exec, low, own.start); SET(t, at, pv2_exec, high, own.end);
}
/* What a module that returns must find again (payload/starter.h). */
struct pv2_resident_image boot_image;
static void note_image(struct pv2_target *t, const struct placement *p) {
    struct pv2_resident_image *b = t->module ? t->image : &boot_image;
    struct pv2_range last = {0, 0};
    uint32_t n = 0;
    if (!b) return;
    *b = (struct pv2_resident_image){.sum = PV2_NO_IMAGE};
    if (!t->home) return;
    b->sum = PV2_CONFIG_MAGIC;
    /* Ascending; pieces in one free range are joined over the gaps between
     * them, but not over the scratch block, which changes. */
    for (uint32_t at = 0;;) {
        struct pv2_range a = {0xffffffffu, 0};
        for (uint32_t i = 0; i < piece_count(p); ++i) {
            const struct pv2_range q = piece(p, i);
            if (q.end && q.start >= at && q.start < a.start && (q.start < t->base || q.end > t->base + t->size)) a = q;
        }
        if (!a.end) break;
        at = a.end;
        if (p->scratch_bytes && a.start == p->scratch) { last.end = 0; continue; }
        const uint32_t end = (a.end + 3u) & ~3u;
        const struct pv2_range r = free_range(t, a);
        if (last.end && r.start == last.start) b->seg[n - 1u].bytes = end - b->seg[n - 1u].to;
        else {
            if (n == PV2_SEGMENTS || !r.end) return;
            b->seg[n].to = a.start; b->seg[n++].bytes = end - a.start;
        }
        last = r;
    }
    for (uint32_t k = 0; k < n && t->home != HOME_AGAIN; ++k) b->sum = pv2_image_sum(b->sum, (const uint32_t *)(const void *)at_target(t, b->seg[k].to), b->seg[k].bytes);
    b->config = placed_at(p, &p->payload->config);
    b->at = 1;   /* the place in the pack comes later (pack.c) */
}

static const char *install(struct pv2_target *t, const struct placement *p) {
    const struct pv2_payload *payload = p->payload;
    const char *why;
    if (p->sharing) {
        why = share_fixup(p, p->thunk ? placed_at(p, &payload->idle_thunk) : 0);
        if (why) return why;
        if (p->tramp_bytes) {
            uint32_t n = share_build(p, &p->own, 0);
            if (!n || 4u * n != p->tramp_bytes) return SHARE_FAILED;
            for (uint32_t w = 0; w < n; ++w) tput32(t, p->tramp + 4u * w, share_words[w]);
        }
        t->shared = 1;
    }
    struct file f;
    if (!t->module) for (uint32_t i = 0; i < piece_count(p); ++i) take_payload_room(piece(p, i));
    if (open_payload(&f, (unsigned)(payload - pv2_payloads))) return "PV2PAYLD.BIN READ FAILED";
    /* A module's resident is staged, so the workspaces are free: all of it in one
     * read instead of one for each of its 200 chunks. */
    const uint32_t all = payload_part[payload - pv2_payloads + 1] - payload->file_offset;
    if (t->module && all <= 0x801fd000u - PV2_LAUNCHER_LIMIT &&
        payload_ahead(&f, payload->file_offset, (uint8_t *)(uintptr_t)PV2_LAUNCHER_LIMIT, all)) return "PV2PAYLD.BIN READ FAILED";
    int rel = pv2_payload_install(payload, p->needed, p->addr, at_target, t, read_payload, &f);
    if (close_payload(&f) && !rel) rel = -8;
    if (rel) { hex_message("RELOCATION ERROR ", (uint32_t)-rel); return "PAYLOAD RELOCATION FAILED"; }
    if (facts.callback_slots) tput32(t, placed_at(p, &payload->sdk), facts.callback_slots);
    if (p->guard) install_guard(t, p);
    if (p->stream && (why = install_stream(t, p)) != 0) return why;
    uint32_t reset_at = placed_at(p, &payload->reset_callback);
    if (reset_at) tput32(t, reset_at, facts.reset_callback);
    uint32_t state_at = placed_at(p, &payload->card_state), state = card_state();   /* and the driver's own word: lw $a1 */
    if (state_at) {                       /* a resident with LoadExec alone (a demo disc's menu) has no use for it */
        tput32(t, state_at, state);
        tput32(t, state_at + 4u, state >> 16 ? state - 0x94040000u + 0x8c050000u - 0xacu : 0x00002821u);
    }
    /* The read path: which file, how fast, and the chain of read steps. */
    const int sectors_path = (p->mode & PV2_NEED_DISC) != 0, data_file = !sectors_path;
    uint32_t config = placed_at(p, &payload->config), session = placed_at(p, &payload->session);
    uint32_t impl_at = placed_at(p, &payload->read_impl);
    uint32_t step = placed_at(p, PV2_BURSTS_ONLY(p->mode) ? &payload->burst_last : sectors_path ? &payload->sector_step : &payload->file_step);
    if (!config || !session || !impl_at || !step) return "PAYLOAD CONFIG MISSING";
    SET(t, config, mmce_config, magic, PV2_CONFIG_MAGIC); SET(t, config, mmce_config, slot, g.slot);
    SET(t, config, mmce_config, fd, data_file ? g.data_fd : g.fd);
    SET(t, config, mmce_config, stride, data_file ? g.data_stride : 2048u);
    SET(t, config, mmce_config, user_offset, data_file ? g.data_offset : 0);
    SET(t, session, pv2_session, baud, g.baud); SET(t, session, pv2_session, ack, selected_ack); SET(t, session, pv2_session, pack_fd, g.pack_fd);
    SET(t, session, pv2_session, burst, g.burst);   /* always: modules that burst copy the boot resident's session */
    for (uint32_t i = 0; i < LADDER_WORDS; ++i) tput32(t, session + (uint32_t)offsetof(struct pv2_session, ladder) + 4u * i, ladder_word(i));
    t->burst = (p->mode & PV2_NEED_BURST) != 0;
    if (t->burst) {   /* in front of the path chosen above, which stays the fallback */
        uint32_t burst = placed_at(p, &payload->burst_step), burst_base = placed_at(p, &payload->burst_base);
        if (!burst || !burst_base) return "PAYLOAD BURST MISSING";
        tput32(t, burst_base, step);
        step = burst;
    }
    t->config_at = config; t->session_at = session; t->exec_at = placed_at(p, &payload->exec);
    t->by_name = p->load_exec & PV2_NEED_LOAD_EXEC;
    if (t->by_name && t->by_table) tput32(t, K_LOAD_EXEC, placed_at(p, &payload->load_exec));
    if (t->exec_at) install_exec(t, p, step);
    if (p->mode & PV2_NEED_REDIRECT) {
        uint32_t rstep = placed_at(p, &payload->redirect_step), base_at = placed_at(p, &payload->base_impl);
        uint32_t table = placed_at(p, &payload->redirect);
        if (!rstep || !base_at || !table) return "PAYLOAD REDIRECT MISSING";
        tput32(t, base_at, step);
        step = rstep;
        SET(t, table, pv2_redirect_table, count, redirect.count);
        for (uint32_t i = 0; i < redirect.count; ++i) {
            const struct pv2_redirect_entry *e = &redirect.e[i];
            SET(t, table, pv2_redirect_table, e[i].lba, e->lba); SET(t, table, pv2_redirect_table, e[i].count, e->count);
            SET(t, table, pv2_redirect_table, e[i].pack_offset, module_readable(i) ? e->pack_offset : 0);
        }
    }
    tput32(t, impl_at, step);
    uint32_t disc_at = placed_at(p, &payload->disc_config);
    if (!disc_at) return "PAYLOAD DISC CONFIG MISSING";
    install_disc(t, p, disc_at);
    note_image(t, p);
    if (!t->module) return 0;
    if (p->mode & PV2_NEED_BACK) {
        t->back = placed_at(p, &payload->back); t->notes = placed_at(p, &payload->notes);
    }
    for (uint32_t i = 0; i < plan.count; ++i) tput32(t, plan.entries[i].address, patch_plan_word(&plan.entries[i]));
    return 0;
}

/* ---- facts ---- */
void sum_words(const void *data, uint32_t bytes, uint32_t sum[2]) {
    const uint32_t start[2] = SUM_START(bytes);
    sum[0] = start[0]; sum[1] = start[1];
    sum_more(data, bytes, sum);
}
void sum_more(const void *data, uint32_t bytes, uint32_t sum[2]) {
    uint32_t a = sum[0], b = sum[1];
    for (const uint32_t *w = data, *end = w + bytes / 4u; w < end; ++w) { a = ((a << 5) | (a >> 27)) + *w; b = ((b << 7) | (b >> 25)) ^ a; }
    sum[0] = a; sum[1] = b;
}
static void analyse(const struct pv2_target *t) {
    const struct pv2_program program = {t->data, t->base, t->size, t->entry, t->module, t->kuseg, t->hole_at, t->hole};
    const struct pv2_payload *full = &pv2_payloads[PV2_PAYLOAD_VARIANTS - 1];
    uint8_t hooked[PV2_LIBCD_NAMES] = {0};
    for (unsigned i = 0; i < full->hook_count; ++i) hooked[full->hooks[i].name] = 1;
    pv2_image_facts(&program, hooked, detect_ws, layout_ws, &facts);
}
static uint32_t facts_sum(void) {
    uint32_t sum[2];
    sum_words(&facts, sizeof facts, sum);
    return sum[0] ^ sum[1];
}
static void boot_facts(const struct pv2_target *t) {
    struct facts_key key = {0x46325650u, launcher_build_id(), t->base, t->size, t->entry, (uint32_t)t->kuseg | european() << 1, {0, 0}, 0};
    struct file f = {g.bus, g.slot, 0};
    sum_words(t->data, t->size, key.text);
    if (!no_blob_views && !open_blob("PV2F", MMCE_FS_BLOB_READ, &f.fd)) {
        int bad = read_file(&f, 0, &cache, sizeof cache) || close_file(&f);
        key.sum = facts_sum();
        for (unsigned i = 0; i < sizeof key / 4u; ++i) if (((uint32_t *)&key)[i] != ((uint32_t *)&cache.key)[i]) bad = 1;
        if (!bad) { message("BOOT EXE ANALYSIS CACHED"); return; }
    }
    analyse(t);
    if (no_blob_views || facts.status) return;
    cache.key = key; cache.key.sum = facts_sum();
    /* only a cache: a failed write costs the next start its time, nothing else */
    if (open_blob("PV2F", MMCE_FS_BLOB_REPLACE, &f.fd)) return;
    if (write_all(f.fd, (const uint8_t *)&cache, sizeof cache) | close_file(&f)) message("BOOT EXE ANALYSIS NOT KEPT");
}

void learn_boot_kernel(const struct pv2_target *t) {
    boot_facts(t);
    kernel_ranges(t, &facts);
    save_boot_kernel();
}

/* Does the program write the kernel's current thread? lw rt,0x108($zero), the process block, and sw rs,0(rt) at most three behind.
 * Or that thread's registers, its stack and where it goes on: sw rs,0x7c(rt) and sw rs,0x88(rt) (Who Wants to Be a Millionaire). */
static int sets_thread(const struct pv2_target *t) {
    enum { FAR = 40 };
    const uint32_t *w = (const uint32_t *)(const void *)t->data, *const end = w + (t->size - t->hole) / 4u;
    for (; w + FAR < end; ++w)
        if ((*w & 0xffe0ffffu) == 0x8c000108u) {
            uint32_t stack = 0, pc = 0;
            for (uint32_t i = 1; i < FAR; ++i) {
                const uint32_t x = w[i], base = 1u << (x >> 21 & 31u);
                if (i < 4u && !((x ^ 0xac000000u ^ (*w << 5 & 0x03e00000u)) & 0xffe0ffffu)) return 1;
                if ((x & 0xfc00ffffu) == 0xac00007cu) stack |= base;
                if ((x & 0xfc00ffffu) == 0xac000088u) pc |= base;
                if (stack & pc) return 1;
            }
        }
    return 0;
}
/* A jump to just below the program, where the boot EXE has left the code that starts the next one. */
static int jumps_below(const struct pv2_target *t) {
    const uint32_t *w = (const uint32_t *)(const void *)t->data, *const end = w + (t->size - t->hole) / 4u;
    for (; w < end; ++w) if (*w >> 26 == 2u && t->base - (0x80000000u | (*w & 0x03ffffffu) << 2) - 1u < 512u) return 1;
    return 0;
}
/* A part of a program without a header (ps1-mmce tools/psx_raw.py) that has only Sony's movie library: it uses the drive through
 * the program that loads it, whose resident finds that library then (cd_overlay_check). Bottom of the 9th. */
static int own_driver(void) {
    static const uint8_t names[] = {PV2_LIBCD_CD_cw, PV2_LIBCD_CD_init, PV2_LIBCD_CD_sync, PV2_LIBCD_CD_ready, PV2_LIBCD_CdInit, PV2_LIBCD_CdControl};
    uint32_t found = 0;
    for (uint32_t i = 0; i < sizeof names; ++i) found |= facts.detected.count[names[i]];
    return found != 0;
}
const char *patch_target(struct pv2_target *t, int mode) {
    if (t->module) analyse(t); else boot_facts(t);
    if (facts.status == PV2_FACTS_WORKSPACE) return "LIBCD WORKSPACE FULL";
    if (t->module && !t->entry && !own_driver()) return NO_LIBCD_CALLS;
    if (facts.status == PV2_FACTS_LAYOUT) {
        hex_message("LAYOUT REFUSAL ", facts.layout.status);
        if (facts.layout.detail_name < PV2_LIBCD_NAMES) message(pv2_libcd_name_text[facts.layout.detail_name]);
        return "UNSUPPORTED LIBCD USE";
    }
    if (!t->module || t->first) g.copied_loader = facts.copied_loader != 0;
    t->by_table = facts.copied_loader || (g.copied_loader && jumps_below(t));
    if (t->by_table) message("PROGRAMS START BY A COPIED LOADER");
    /* A loader: it shows a picture at most and starts the next program with the BIOS's LoadExec. */
    if (loader() && ((!facts.exec_sites && !t->by_table) || module_count <= (uint32_t)t->module)) return NO_LIBCD_CALLS;
    if (!facts.reset_callback) message("NO RESETCALLBACK FOR CDINIT");
    if (discs.subq) mode |= PV2_NEED_SUBQ;
    if (several_discs()) mode |= PV2_NEED_CHANGE;
    if (sets_thread(t)) mode |= PV2_NEED_THREADS;
    /* The payload with the VBlank worker for every program that it has room in. Without, a read only goes on in calls of
     * libcd and VSync: RayStorm asks once a frame and waits for a counter of its own, for 30 sectors a second. */
    const char *why = plan_resident(t, loader() ? mode : mode | PV2_NEED_WORKER, &place);
    if (why && loader() && t->module) return NO_LIBCD_CALLS;
    if (place.by_choice && !t->shared && (why == NO_ROOM || why == SHARE_FAILED || (!why && place.worse))) why = plan_resident(t, mode, &place);
    if (why == NO_ROOM && (mode & PV2_NEED_CHANGE)) {   /* it runs, and ends on the disc that it began with */
        warn(WARN_NO_CHANGE);
        mode &= ~PV2_NEED_CHANGE;
        why = plan_resident(t, mode, &place);
    }
    if (why == NO_ROOM && (mode & PV2_NEED_SUBQ) && place.payload->subq_find.chunk < place.payload->chunk_count) {
        /* the game runs as without an SBI file rather than not at all */
        warn(t->module ? WARN_SUBQ_MODULE : WARN_SUBQ_BOOT);
        why = plan_resident(t, mode & ~PV2_NEED_SUBQ, &place);
    }
    if (why) return why;
    if (t->module && t->shared) return 0;
    why = plan_patches(t, &place);
    if (why) return why;
    t->idle = place.use_idle; t->stream = place.stream;
    return install(t, &place);
}
