/* The boot EXE's resident serving modules.
 * A module whose resident does not fit its own dead libcd code needs kernel
 * RAM or the high window, which only the module starter brings, and it must
 * not return. Such a module instead calls the boot EXE's resident, placed in
 * reclaimed kernel RAM that no module addresses and in the boot's dead libcd
 * code outside every module's memory (module_forbid): each libcd call goes
 * through a trampoline in the module's own
 * dead libcd code, which stores the module's libetc ResetCallback (the
 * resident's only per-image value; its CdInit clears the callbacks) and jumps
 * to the boot hook. The trampolines depend on the boot placement, so they are
 * written into the pack after it, on every launch where they differ. A boot
 * placement that cannot hold the shared resident repacks without sharing. */
#include "launcher.h"
struct shared_module shared[SHARED_MODULES], share_tmp;
uint32_t shared_count;
struct pv2_range share_kfree[KERNEL_RANGES], share_window;
uint32_t share_kfree_count, share_kfree_known;
#ifdef PV2_NO_SHARE   /* A/B test builds: never share the boot resident */
int share_off = 1;
#else
int share_off;
#endif
int boot_again;
const char SHARE_FAILED[] = "SHARED RESIDENT DOES NOT FIT";

/* ---- shared boot resident: module side ----
 * Trampoline k (7 words) for name names[k], then the idle trampoline (2 words):
 *   lui t0,hi(cb); addiu t0,t0,lo(cb); lui t1,hi(&reset_callback); sw t0,lo(..)(t1)
 *   lui t1,hi(&mmce_game_gp); j hook; sw gp,lo(..)(t1)
 *   j idle_thunk; nop     (no thunk: jr ra; lw v0,16(sp), the replaced pair itself)
 * The caller's image thus sets the resident's per-image values on every call:
 * its libetc ResetCallback (CdInit) and its gp (the stream variant calls game
 * callbacks from the VBlank worker with it). The boot EXE gets the same
 * trampolines (in the resident's extra block), so a module that returns to it
 * (Exec overlay: Bushido Blade 2's movie player) does not leave its values.
 * Written as placeholders here (jr ra; move v0,zero / the replaced pair) and
 * filled in after the boot placement (share_fixup). t0/t1 are caller-saved at
 * every call site and libcd entry; the idle trampoline keeps every register
 * and ra (the thunk reads the caller's code at ra).
 *
 * An image that sets its callback variables itself (own_callbacks: libds; Star Wars Episode I, the boot EXE and its film player)
 * has the resident use them: it reads them where pv2_sdk and cd_stream_config say. Trampoline k is
 *   lui at,hi(hook); j common; ori at,at,lo(hook)
 * then, and `common`, behind them all, a guard (patch.c, plan_guard) that sets these addresses too before the call. */
uint32_t share_slot(const struct shared_module *s, uint16_t name) {
    for (uint32_t k = 0; k < s->count; ++k) if (s->names[k] == name) return k;
    return NO_SLOT;
}
const char *share_module(struct pv2_target *t, const struct pv2_image_facts *f, const struct placement *p) {
    const struct pv2_layout_result *layout = &f->layout;
    const struct pv2_resident_hooks *hooks = &p->hooks;
    const struct pv2_idle_site *idle = p->use_idle ? &f->idle : 0;
    struct shared_module *s = &share_tmp;
    const uint32_t n = hooks->sure_count;
    if (f->own_callbacks && f->ready_slot != f->callback_slots + 4u) return "SHARED: OWN DRIVER CALLBACKS";
    if (n > SHARE_NAMES) return "SHARED: TOO MANY LIBCD NAMES";
    for (uint32_t k = 0; k < n; ++k) {
        if (hooks->names[k] >= 256u) return "SHARED: LIBCD NAME OUT OF RANGE";
        s->names[k] = (uint8_t)hooks->names[k];
    }
    s->count = (uint8_t)n; s->idle = idle != 0; s->reset_cb = f->reset_callback; s->file_off = 0;
    s->sector_frame = (uint16_t)f->sector_frame; s->whole = f->whole_reads != 0;
    s->slots = f->own_callbacks ? f->callback_slots : 0; s->ds_reading = f->ds_reading;
    const uint32_t code = SHARE_SLOT * n + (idle ? 8u : 0u) + (s->slots ? SHARE_COMMON : 0u), bytes = code + 4u;   /* and the word for movie_library */
    /* Room: dead libcd code inside the text, minus the libcd entry veneers. */
    enum { CAP = PV2_LAYOUT_MAX_RANGES + PV2_RESIDENT_ENTRY_MAX };
    struct pv2_range r[CAP];
    uint32_t rn = 0, block = 0;
    for (uint32_t i = 0; i < layout->range_count; ++i) {
        uint32_t lo = (layout->ranges[i].start + 3u) & ~3u, hi = layout->ranges[i].end & ~3u;
        if (lo < t->base) lo = t->base;
        if (hi > t->base + t->size) hi = t->base + t->size;
        if (hi > lo) { r[rn].start = lo; r[rn].end = hi; ++rn; }
    }
    for (uint32_t e = 0; e < hooks->entry_count; ++e)
        rn = range_cut(r, rn, CAP, hooks->entries[e], hooks->entries[e] + 8u);
    for (uint32_t i = 0; i < rn && !block; ++i)
        if (r[i].end - r[i].start >= bytes) block = r[i].start;
    if (!block) return "SHARED: NO ROOM FOR TRAMPOLINES";
    s->block = block;
    patch_image words = {t->base, t->size / 4u, (const uint32_t *)(uintptr_t)t->data, 1, t->hole_at / 4u, t->hole / 4u};
    plan.count = 0;
    plan.required_dependencies = plan.resolved_dependencies = 1;
    plan.jump_base = block; plan.jump_words = code / 4u;
    for (uint32_t i = 0; i < layout->call_count; ++i) {
        uint32_t k = share_slot(s, layout->calls[i].name);
        if (k == 0xffffffffu || plan.count >= PATCH_PLAN_MAX_ENTRIES) return "SHARED: HOOK TABLE INCONSISTENT";
        if (pv2_leave_word(hooks, &layout->calls[i], *(const uint32_t *)(uintptr_t)at_target(t, pv2_call_pc(&layout->calls[i])))) continue;
        patch_entry *e = &plan.entries[plan.count++];
        e->address = pv2_call_pc(&layout->calls[i]); e->expected = *(const uint32_t *)(uintptr_t)at_target(t, e->address);
        e->replacement = block + SHARE_SLOT * k; e->origin = 0; e->dependencies = 1;
        e->kind = PATCH_RETARGET;
    }
    if (idle) {
        if (plan.count >= PATCH_PLAN_MAX_ENTRIES) return "SHARED: HOOK TABLE INCONSISTENT";
        patch_entry *e = &plan.entries[plan.count++];
        e->address = idle->hook; e->expected = *(const uint32_t *)(uintptr_t)at_target(t, idle->hook);
        e->replacement = block + SHARE_SLOT * n; e->origin = 0; e->dependencies = 1; e->kind = PATCH_JAL;
    }
    patch_result pr = patch_plan_validate(&words, &plan, 0);
    if (pr != PATCH_OK) { hex_message("SHARED PLAN REJECTED ", pr); return "SHARED: PLAN VALIDATION FAILED"; }
    for (uint32_t i = 0; i < plan.count; ++i)
        if (plan.entries[i].address + 8u > block && plan.entries[i].address < block + bytes)
            return "SHARED: CALL SITE INSIDE TRAMPOLINES";
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t a = block + SHARE_SLOT * k;
        tput32(t, a, 0x03e00008u); tput32(t, a + 4u, 0x00001021u);   /* jr ra; move v0,zero */
        for (uint32_t b = 8u; b < SHARE_SLOT; b += 4u) tput32(t, a + b, 0);
    }
    if (idle) { tput32(t, block + SHARE_SLOT * n, 0x03e00008u); tput32(t, block + SHARE_SLOT * n + 4u, 0x8fa20010u); }
    for (uint32_t i = 0; i < plan.count; ++i) tput32(t, plan.entries[i].address, patch_plan_word(&plan.entries[i]));
    /* original libcd entries (indirect callers, overlays): to the trampolines; what nobody
     * here calls has none and does nothing */
    for (uint32_t e = 0; e < hooks->entry_count; ++e) {
        uint32_t k = share_slot(s, hooks->entry_names[e]), a = hooks->entries[e];
        tput32(t, a, k == NO_SLOT ? 0x03e00008u : 0x08000000u | (((block + SHARE_SLOT * k) >> 2) & 0x03ffffffu));
        tput32(t, a + 4u, k == NO_SLOT ? 0x00001021u : 0);
    }
    movie_library(t, block + code, 0);   /* the buffer has no place yet */
    t->shared = 1;
    hex_message("MODULE USES THE BOOT RESIDENT, CALLS ", layout->call_count);
    return 0;
}

/* ---- shared boot resident: boot side ---- */
/* Placement callback: kernel RAM, plus the boot's dead libcd code outside
 * every module's memory; never the stack window. */
uint32_t share_reserve(void *context, struct pv2_range *r, uint32_t n, uint32_t cap) {
    (void)context;
    for (uint32_t i = 0; i < n; ++i)
        if (r[i].start < 0x80010000u) { if (r[i].end > 0x80010000u) r[i].end = 0x80010000u; }
        else if (r[i].start == share_window.start && r[i].end == share_window.end) r[i].start = r[i].end;
    for (uint32_t m = 0; m < module_count; ++m)   /* module memory starts above kernel RAM */
        if (module_forbid[m].end) n = range_cut(r, n, cap, module_forbid[m].start, module_forbid[m].end);
    return n;
}
static int add_name(uint16_t *names, uint32_t *n, uint16_t name) {
    for (uint32_t j = 0; j < *n; ++j) if (names[j] == name) return 1;
    if (*n == PV2_RESIDENT_NAME_MAX) return 0;
    names[(*n)++] = name;
    return 1;
}
/* The boot placement carries the hooks of every shared module too: the variant
 * that serves them all, their names joined to the called ones (never dropped
 * as uncalled), and only kernel RAM that is free for the boot EXE and every
 * module, clear of the kernel pieces of LoadExec-only modules. *idle: one of
 * them needs the idle thunk. */
const char *share_hooks(const struct pv2_image_facts *f, struct placement *p, int *idle) {
    for (uint32_t i = 0; i < redirect.count && i < SHARED_MODULES; ++i)   /* all of a kind: who sets no addresses would leave another's */
        if (shared[i].count && !shared[i].slots != !f->own_callbacks) return SHARE_FAILED;
    struct pv2_resident_hooks *hooks = &p->hooks;
    const struct pv2_payload *const variants_end = pv2_variants + pv2_variant_count;
    for (const struct pv2_payload *v = p->payload;; ++v) {
        int all = 1;
        for (uint32_t i = 0; i < redirect.count && i < SHARED_MODULES && all; ++i)
            for (uint32_t k = 0; k < shared[i].count && all; ++k) {
                uint32_t h;
                for (h = 0; h < p->payload->hook_count && p->payload->hooks[h].name != shared[i].names[k]; ++h) { }
                if (h == p->payload->hook_count) all = 0;
            }
        if (all) break;
        if (v + 1 == variants_end) return SHARE_FAILED;
        p->payload = pv2_resident_hooks(v + 1, 1, &f->layout, hooks);
        if (!p->payload) return SHARE_FAILED;
    }
    uint16_t merged[PV2_RESIDENT_NAME_MAX];
    uint32_t m = 0;
    for (uint32_t k = 0; k < hooks->called_count; ++k) merged[m++] = hooks->names[k];
    for (uint32_t i = 0; i < redirect.count && i < SHARED_MODULES; ++i) {
        *idle |= shared[i].idle;
        if (shared[i].count) p->whole |= shared[i].whole;
        if (shared[i].count && shared[i].sector_frame > p->sector_frame) p->sector_frame = shared[i].sector_frame;
        for (uint32_t k = 0; k < shared[i].count; ++k) if (!add_name(merged, &m, shared[i].names[k])) return SHARE_FAILED;
    }
    const uint32_t called = m;
    uint32_t sure = m;
    for (uint32_t k = hooks->called_count; k < hooks->name_count; ++k) {
        if (!add_name(merged, &m, hooks->names[k])) return SHARE_FAILED;
        if (k < hooks->sure_count) sure = m;
    }
    for (uint32_t k = 0; k < m; ++k) hooks->names[k] = merged[k];
    hooks->name_count = m; hooks->called_count = called; hooks->sure_count = sure;
    kernel_free_count = share_kfree_known ? range_and(kernel_free, kernel_free_count, share_kfree, share_kfree_count, KERNEL_RANGES) : 0;
    for (uint32_t i = 0; i < module_count; ++i)
        for (uint32_t k = 0; k < PV2_SEGMENTS; ++k) {
            const struct pv2_range a = seg_range(module_seg[i][k]);
            if (a.end > a.start) kernel_free_count = range_cut(kernel_free, kernel_free_count, KERNEL_RANGES, a.start, a.end);
        }
    uint32_t room = 0;
    for (uint32_t i = 0; i < kernel_free_count; ++i) room += kernel_free[i].end - kernel_free[i].start;
    hex_message("SHARED RESIDENT: MODULES ", shared_count);
    hex_message("  KERNEL RAM FOR IT, BYTES ", room);
    for (uint32_t i = 0; i < module_count; ++i)
        if (module_forbid[i].end) hex_message("  MODULE MEMORY FROM ", module_forbid[i].start);
    return 0;
}

_Static_assert((SHARE_NAMES * (SHARE_SLOT / 4u) + 2u) * 4u + SHARE_COMMON <= 2048u, "share_words");
#define share_check ((uint32_t *)(uintptr_t)(reread + 2048u))   /* 64 words after share_words */
/* lui t0,hi(value); addiu t0,t0,lo(value); lui t1,hi(at); sw t0,lo(at)(t1); at 0: nothing */
static __attribute__((noinline)) uint32_t *put_store(uint32_t *w, uint32_t value, uint32_t at) {
    w[0] = at ? 0x3c080000u | ((value + 0x8000u) >> 16) : 0;
    w[1] = at ? 0x25080000u | (value & 0xffffu) : 0;
    w[2] = at ? 0x3c090000u | ((at + 0x8000u) >> 16) : 0;
    w[3] = at ? 0xad280000u | (at & 0xffffu) : 0;
    return w + 4;
}
/* Trampoline words of one image for this placement into share_words; the
 * word count, or 0 if a hook is not placed. */
uint32_t share_build(const struct placement *p, const struct shared_module *s, uint32_t thunk) {
    const struct pv2_payload *payload = p->payload;
    uint32_t rc = placed_at(p, &payload->reset_callback);
    uint32_t gp = placed_at(p, &payload->game_gp), n = 0;
    const uint32_t sc = placed_at(p, &payload->stream_config), common = s->block + SHARE_SLOT * s->count + (s->idle ? 8u : 0u);
    if (s->slots && !sc) return 0;
    for (uint32_t k = 0; k < s->count; ++k) {
        const uint32_t hook = placed_hook(p, s->names[k]);
        if (!hook) return 0;
        put_store(share_words + n, s->reset_cb, s->slots ? 0 : rc);
        if (s->slots) {
            const int plain = s->names[k] == PV2_LIBCD_dma_execute;   /* as in own_names: seven parameters */
            share_words[n] = 0x3c010000u | hook >> 16;                                       /* lui at */
            share_words[n + 1u] = 0x08000000u | (((plain ? hook : common) >> 2) & 0x03ffffffu);   /* j common */
            share_words[n + 2u] = 0x34210000u | (hook & 0xffffu);                            /* ori at,at */
            share_words[n + 4u] = share_words[n + 5u] = share_words[n + 6u] = 0;
            n += SHARE_SLOT / 4u;
            continue;
        }
        n += 4u;
        share_words[n++] = gp ? 0x3c090000u | ((gp + 0x8000u) >> 16) : 0;   /* lui t1 */
        share_words[n++] = 0x08000000u | ((hook >> 2) & 0x03ffffffu);       /* j hook */
        share_words[n++] = gp ? 0xad3c0000u | (gp & 0xffffu) : 0;           /* sw gp,(t1) */
    }
    if (s->idle) {
        share_words[n++] = thunk ? 0x08000000u | ((thunk >> 2) & 0x03ffffffu) : 0x03e00008u;
        share_words[n++] = thunk ? 0 : 0x8fa20010u;
    }
    if (s->slots) {
        uint32_t *w = share_words + n;
        guard_part(w, 0); w += GUARD_HEAD;
        w = put_store(w, s->slots, placed_at(p, &payload->sdk));
        w = put_store(w, s->slots + 4u, sc + (uint32_t)offsetof(struct cd_stream_config, ready_slot));
        w = put_store(w, s->ds_reading ? s->ds_reading : sc, sc + (uint32_t)offsetof(struct cd_stream_config, ds_reading));   /* as in install_stream */
        w = put_store(w, s->reset_cb, rc);
        *w++ = gp ? 0x3c090000u | ((gp + 0x8000u) >> 16) : 0;
        *w++ = gp ? 0xad3c0000u | (gp & 0xffffu) : 0;
        guard_part(w, 1);
        n += SHARE_COMMON / 4u;
    }
    return n;
}
/* Fill every shared module's trampolines in the pack for this boot placement:
 * written only where they differ, then read back. */
const char *share_fixup(const struct placement *p, uint32_t thunk) {
    uint8_t wfd = 0xff, result = 0xff;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < redirect.count && i < SHARED_MODULES; ++i) {
            const struct shared_module *s = &shared[i];
            if (!s->count) continue;
            uint32_t n = share_build(p, s, thunk);
            if (!n) return "SHARED HOOK NOT PLACED";
            struct file pf = {g.bus, g.slot, pass == 0 && wfd != 0xff ? wfd : (uint8_t)g.pack_fd};
            uint32_t same = 1;
            for (uint32_t at = 0; at < n && same; at += 64u) {
                uint32_t part = n - at < 64u ? n - at : 64u;
                if (read_file(&pf, s->file_off + 4u * at, share_check, 4u * part)) return "PACK READ FAILED (SHARED)";
                for (uint32_t w = 0; w < part; ++w) if (share_check[w] != share_words[at + w]) same = 0;
            }
            if (same) continue;
            if (pass) return "PACK TRAMPOLINE WRITE NOT VERIFIED";
            if (wfd == 0xff) {
                if (close_file(&pf)) return "PACK CLOSE FAILED";
                g.pack_fd = 0xff;
                if (open_blob("PV2P", MMCE_FS_BLOB_UPDATE, &wfd))
                    return "PACK OPEN FOR WRITE FAILED";
            }
            pack_put(wfd, s->file_off, share_words, 4u * n);
        }
        if (wfd == 0xff) break;
        if (pass == 0) {
            uint8_t fd = 0;
            if (mmce_fs_close_file(g.bus, g.slot, wfd, &result) || result) return "PACK CLOSE FAILED";
            if (open_blob("PV2P", PACK_OPEN, &fd)) return "PACK OPEN FAILED";
            g.pack_fd = fd;
            message("SHARED TRAMPOLINES WRITTEN");
        }
    }
    return 0;
}

