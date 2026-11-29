#include "idle_detect.h"

/* Structural match of the Psy-Q libetc VSync wait helper (v_wait), all SDK
 * variants seen in the corpus. The function is 0x48 bytes up to its wait
 * loop; the loop polls the VBlank counter, a forward CHECK block re-reads it
 * and branches back to the hook at +0x28, an EXIT epilogue follows CHECK.
 * The instruction words themselves are not stored: the fixed words (with the
 * address fields masked) and the two timeout-setup variants are compared by
 * FNV-1a hashes. The thunk relies on: a0 = target count during the loop, the
 * counter's lui/lw pair at +0x0c/+0x10 (ra-36/-32 at the hook), and the stack
 * slot load at the hook, which is replaced by "jal cd_idle_poll_thunk". */
static const uint8_t fixed_at[16] = {0x00, 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24,
                                     0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x44};
#define LOW16_MASKED(at) ((at) == 0x0c || (at) == 0x10 || (at) == 0x1c || (at) == 0x40)
enum {
    FIXED_HASH = 0xd5a1ec59u,       /* the 16 masked words */
    SETUP_HASH_A = 0x45918ce1u,     /* +0x04/+0x08, two SDK variants */
    SETUP_HASH_B = 0xf05f5f24u,
    TAIL_HASH = 0x050e9405u,        /* CHECK+0x0c, CHECK+0x10 (masked), EXIT */
};

static uint32_t get(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint32_t fnv(uint32_t h, uint32_t w) {
    for (unsigned k = 0; k < 4; ++k) { h ^= (w >> (8u * k)) & 0xffu; h *= 0x01000193u; }
    return h;
}
static uint32_t branch(uint32_t pc, uint32_t w) { return pc + 4u + (uint32_t)((int32_t)(int16_t)(w & 0xffffu) * 4); }

int pv2_find_vsync_idle(const uint8_t *text, uint32_t base, uint32_t size, struct pv2_idle_site *out) {
    int found = 0;
    if (size < 0x48u) return 0;
    for (uint32_t off = 0; off + 0x48u <= size; off += 4) {
        const uint8_t *f = text + off;
        uint32_t start = base + off, h = 0x811c9dc5u;
        if ((get(f) & 0xffff0000u) != 0x27bd0000u) continue;      /* addiu sp,sp,imm prologue */
        for (unsigned i = 0; i < sizeof fixed_at; ++i)
            h = fnv(h, get(f + fixed_at[i]) & (LOW16_MASKED(fixed_at[i]) ? 0xffff0000u : 0xffffffffu));
        if (h != FIXED_HASH) continue;
        h = fnv(fnv(0x811c9dc5u, get(f + 4)), get(f + 8));
        if (h != SETUP_HASH_A && h != SETUP_HASH_B) continue;
        uint32_t lui = get(f + 0x0c), lw = get(f + 0x10);
        uint32_t counter = (lui << 16) + (uint32_t)(int32_t)(int16_t)(lw & 0xffffu);
        /* KUSEG-linked games build KUSEG addresses (same RAM) */
        uint32_t ck = counter < 0x00200000u ? counter | 0x80000000u : counter;
        if (ck < 0x80000000u || ck >= 0x80200000u || (counter & 3u)) continue;
        /* CHECK block: forward of the loop, inside the text */
        uint32_t check = branch(start + 0x40u, get(f + 0x40)), exit = branch(start + 0x1cu, get(f + 0x1c));
        if (check <= start + 0x44u || check + 24u > base + size || check > start + 0x100u) continue;
        const uint8_t *c = text + (check - base);
        if (get(c) != lui || get(c + 4) != lw || get(c + 8) || branch(check + 16u, get(c + 16)) != start + 0x28u ||
            get(c + 20))
            continue;
        /* EXIT: the epilogue right after the CHECK block */
        if (exit != check + 24u || exit + 4u > base + size) continue;
        h = fnv(fnv(fnv(0x811c9dc5u, get(c + 12)), get(c + 16) & 0xffff0000u), get(text + (exit - base)));
        if (h != TAIL_HASH) continue;
        if (++found == 1) { out->hook = start + 0x28u; out->function = start; out->counter = ck; }
    }
    return found > 1 ? -1 : found;
}

int pv2_find_vblank_table(const uint8_t *text, uint32_t base, uint32_t size, uint32_t counter,
                          uint32_t *table, uint32_t *slots) {
    int found = 0;
    uint32_t lo = counter & 0xffffu;
    (void)base;
    for (uint32_t off = 0; off + 4u <= size; off += 4) {
        uint32_t w = get(text + off), rt = (w >> 16) & 31u, k, tab = 0, have = 0, lw = 0, jalr = 0, n = 0;
        if (w >> 26 != 0x2bu || (w & 0xffffu) != lo) continue;      /* sw rt,%lo(counter)(..) */
        for (k = 1; k <= 6 && 4u * k <= off; ++k)                   /* addiu rt,rt,1 before */
            if (get(text + off - 4u * k) == (0x24000001u | rt << 21 | rt << 16)) have = 1;
        if (!have) continue;
        for (k = 1; k <= 12 && 4u * k + 4u <= off; ++k) {           /* lui s0 / addiu s0,s0 */
            uint32_t a = get(text + off - 4u * k - 4u), b = get(text + off - 4u * k);
            if (a >> 16 == 0x3c10u && b >> 16 == 0x2610u) {
                tab = ((a & 0xffffu) << 16) + (uint32_t)(int32_t)(int16_t)(b & 0xffffu); break;
            }
        }
        if (!tab) continue;
        for (k = 1; k < 16 && off + 4u * k + 4u <= size; ++k) {      /* the call loop */
            uint32_t x = get(text + off + 4u * k);
            if (x == 0x8e020000u) lw = 1;
            if (x == 0x0040f809u) jalr = 1;
            if (x >> 16 == 0x2a22u && !n) n = x & 0xffffu;
        }
        if (!lw || !jalr || !n || n > 32u || (tab < 0x00200000u ? tab | 0x80000000u : tab) < 0x80000000u ||
            (tab < 0x00200000u ? tab | 0x80000000u : tab) >= 0x80200000u || (tab & 3u)) continue;
        if (++found == 1) { *table = tab < 0x00200000u ? tab | 0x80000000u : tab; *slots = n; }
    }
    return found > 1 ? -1 : found;
}
