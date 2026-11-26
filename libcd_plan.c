#include "libcd_plan.h"

static uint32_t load(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t ram_physical(uint32_t address) {
    uint32_t segment = address & 0xe0000000u;
    if (segment != 0x80000000u && segment != 0xa0000000u)
        return 0xffffffffu;
    address &= 0x1fffffffu;
    return address < 0x00800000u ? (address & 0x001fffffu) : 0xffffffffu;
}

int pv2_screen_interior(const pv2_image *image, uint32_t start, uint32_t end) {
    size_t offset;
    uint32_t lo = ram_physical(start + 4u), hi = ram_physical(end - 1u);
    if (!image || !image->bytes || (image->size & 3u) || (start & 3u) || end <= start + 4u ||
        lo == 0xffffffffu || hi == 0xffffffffu || hi < lo)
        return 0;
    hi += 1u;
    for (offset = 0; offset + 4u <= image->size; offset += 4u) {
        uint32_t pc = image->base + (uint32_t)offset;
        uint32_t w = load(image->bytes + offset), op = w >> 26, target = 0xffffffffu;
        unsigned rt = (w >> 16) & 31u;
        uint32_t phys;
        /* Raw literals: exact KSEG0 only (KSEG1/mirror words collide with
         * sb/lb encodings). Code-built LUI addresses below fold aliases. */
        if (w >= 0x80000000u && w < 0x80200000u && (w & 0x1fffffu) >= lo && (w & 0x1fffffu) < hi)
            return 0;
        if (op == 15u && rt) {
            uint32_t k;
            for (k = offset + 4u; k + 4u <= image->size && k <= offset + 128u; k += 4u) {
                uint32_t v = load(image->bytes + k), vop = v >> 26;
                if (((v >> 21) & 31u) == rt &&
                    (vop == 8u || vop == 9u || vop == 13u || (vop >= 32u && vop <= 46u))) {
                    uint32_t a = vop == 13u ? (((w & 0xffffu) << 16) | (v & 0xffffu))
                                            : ((w & 0xffffu) << 16) +
                                              (uint32_t)(int32_t)(int16_t)(v & 0xffffu);
                    phys = ram_physical(a);
                    if (phys >= lo && phys < hi)
                        return 0;
                }
                if (((v >> 16) & 31u) == rt && vop != 0 && vop != 2u && vop != 3u &&
                    !(vop >= 40u && vop <= 46u) && !(vop >= 1u && vop <= 7u))
                    break;   /* I-type write of rt ends this LUI's scope */
                if (vop == 0 && ((v >> 11) & 31u) == rt &&
                    !(((v & 63u) == 32u || (v & 63u) == 33u || (v & 63u) == 37u) &&
                      (((v >> 21) & 31u) == rt || ((v >> 16) & 31u) == rt)))
                    break;   /* R-type overwrite (an index add keeps the base) */
            }
        }
        if (op == 2u || op == 3u)
            target = ((pc + 4u) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
        else if (op == 4u || op == 5u || ((op == 6u || op == 7u) && rt == 0) ||
                 (op == 1u && (rt == 0 || rt == 1 || rt == 16 || rt == 17)) ||
                 (op >= 16u && op <= 19u && ((w >> 21) & 31u) == 8u && rt <= 1u))
            target = pc + 4u + ((uint32_t)(int32_t)(int16_t)(w & 0xffffu) << 2);
        if (target != 0xffffffffu) {
            phys = ram_physical(target);
            if (phys >= lo && phys < hi)
                return 0;
        }
    }
    return 1;
}

enum pv2_libcd_plan_status pv2_libcd_make_plan(
    const pv2_image *image, const patch_image *words,
    const struct pv2_libcd_result *detected,
    const struct pv2_hook *hooks, uint32_t hook_count,
    uint32_t jump_base, uint32_t jump_words,
    patch_plan *out, uint32_t *detail) {
    uint32_t i, n = 0;
    patch_result validation;
    if (detail) *detail = 0;
    if (!image || !words || !detected || !hooks || !out || !detail ||
        words->base != image->base || (image->size & 3u) ||
        words->word_count != image->size / 4u)
        return PV2_PLAN_BAD_ARGUMENT;
    out->count = 0;
    if (detected->status != PV2_LIBCD_OK)
        return PV2_PLAN_DETECT_FAILED;
    if (hook_count * 2u > PATCH_PLAN_MAX_ENTRIES)
        return PV2_PLAN_TOO_LARGE;
    for (i = 0; i < hook_count; ++i) {
        uint16_t name = hooks[i].name;
        uint32_t entry, index;
        if (name >= PV2_LIBCD_NAMES) return PV2_PLAN_BAD_ARGUMENT;
        *detail = name;
        if (detected->count[name] != 1) return PV2_PLAN_UNRESOLVED;
        entry = detected->address[name];
        if (entry < image->base || entry - image->base > image->size - 8u)
            return PV2_PLAN_OUTSIDE_IMAGE;
        if (!pv2_screen_interior(image, entry, entry + 8u))
            return PV2_PLAN_INTERIOR_REFERENCE;
        index = (entry - image->base) / 4u;
        out->entries[n].address = entry;
        out->entries[n].expected = words->words[index];
        out->entries[n].replacement = hooks[i].target;
        out->entries[n].binding_origin = entry;
        out->entries[n].dependencies = 1;
        out->entries[n].kind = PATCH_ENTRY_J;
        ++n;
        out->entries[n].address = entry + 4u;
        out->entries[n].expected = words->words[index + 1u];
        out->entries[n].replacement = 0;
        out->entries[n].binding_origin = entry;
        out->entries[n].dependencies = 1;
        out->entries[n].kind = PATCH_WORD;
        ++n;
    }
    out->count = n;
    /* Dependency bit 1: "every requested hook resolved uniquely and screened".
     * The caller's hook list is the reviewed complete set for its adapter. */
    out->required_dependencies = 1;
    out->resolved_dependencies = 1;
    out->jump_base = jump_base;
    out->jump_words = jump_words;
    *detail = 0;
    validation = patch_plan_validate(words, out, 0);
    if (validation != PATCH_OK) {
        *detail = (uint32_t)validation;
        out->count = 0;
        return PV2_PLAN_REJECTED;
    }
    return PV2_PLAN_OK;
}
