#ifndef MMCE_GAME_PATCHER_LIBCD_LAYOUT_H
#define MMCE_GAME_PATCHER_LIBCD_LAYOUT_H
/* What may be replaced in a program whose libcd functions are known.
 *
 * From the function bodies and the names the resident implements ("hooked") this decides which libcd code the game
 * still reaches, which callers are led to the resident, and which libcd bytes are dead and may hold it. Not sure:
 * refused, with a reason.
 *
 * References are found by a scan of the image: J/JAL, conditional branches, aligned words that are KSEG0/KSEG1
 * addresses, and addresses built with LUI and another instruction shortly after. Computed ones, and those from
 * outside the image, are not seen. */
#include "libcd_detect.h"

enum { PV2_LAYOUT_MAX_FUNCS = 192, PV2_LAYOUT_MAX_REFS = 1536, PV2_LAYOUT_MAX_CALLS = 352,
       PV2_LAYOUT_MAX_RANGES = 32, PV2_LAYOUT_MAX_HOOKED = 96 };

enum pv2_ref_kind { PV2_REF_J = 2, PV2_REF_JAL = 3, PV2_REF_BRANCH = 4,
                    PV2_REF_LITERAL = 5, PV2_REF_ADDR = 6,
                    PV2_REF_KUSEG_LITERAL = 7 /* KUSEG image: word 0x00010000-0x001fffff */ };

struct pv2_layout_func {
    uint32_t start, end;   /* [start, end) */
    uint16_t name;
    uint8_t hooked, live;  /* hooked: implemented by the adapter; DRIVER: only if live code calls it */
    uint8_t keep, taken;   /* keep: stream library kept in place; taken: the game uses its place (see .c) */
};
/* The function indices are -1 or below PV2_LAYOUT_MAX_FUNCS. Keep references compact so the
 * layout workspace and the checked patch plan both fit in high RAM. */
struct pv2_layout_ref { uint32_t pc, to; int32_t src : 9, dst : 9; uint32_t kind : 3, deferred : 2; };
_Static_assert(PV2_LAYOUT_MAX_FUNCS <= 256 && sizeof(struct pv2_layout_ref) == 12, "layout reference");
/* A J/JAL to a hooked function: word index in the 2 MB of KSEG0, name. */
/* data: perhaps no call (words around it that are no instruction): a number that looks like one. */
struct pv2_layout_call { uint32_t word : 19, data : 1, name : 12; };
static inline uint32_t pv2_call_pc(const struct pv2_layout_call *c) { return 0x80000000u + 4u * c->word; }

struct pv2_layout_workspace {
    struct pv2_layout_func funcs[PV2_LAYOUT_MAX_FUNCS];
    struct pv2_layout_ref refs[PV2_LAYOUT_MAX_REFS];
};

enum pv2_layout_status {
    PV2_LAYOUT_OK = 0,
    PV2_LAYOUT_BAD_ARGUMENT,
    PV2_LAYOUT_DETECT_FAILED,
    PV2_LAYOUT_OVERFLOW,            /* bounded tables exhausted */
    PV2_LAYOUT_OVERLAP,             /* detected bodies overlap */
    PV2_LAYOUT_LIVE_UNSUPPORTED,    /* detail_name is reachable, not hooked */
    PV2_LAYOUT_HOOKED_REFERENCE,    /* non-call/interior reference to a hooked function */
    PV2_LAYOUT_AMBIGUOUS_HOOK,      /* a hooked name is referenced but not unique */
    PV2_LAYOUT_CUSTOM_CD            /* code outside libcd builds a CD controller / CD DMA address */
};

struct pv2_layout_result {
    enum pv2_layout_status status;
    uint32_t detail_name, detail_pc;
    uint32_t func_count, ref_count, call_count, live_count;
    uint32_t dead_start, dead_end;      /* largest contiguous dead libcd range */
    uint32_t dead_total, dead_ranges;   /* all dead libcd bytes / contiguous ranges */
    uint32_t check_pc;                  /* Sony's check for modified consoles: first instruction (0: none) */
    uint32_t range_count;               /* kept ranges (the largest if more exist) */
    struct { uint32_t start, end; } ranges[PV2_LAYOUT_MAX_RANGES];
    uint32_t ignored_tables;            /* libcd-private pointer tables proven dead */
    struct pv2_layout_call calls[PV2_LAYOUT_MAX_CALLS];
    uint32_t hooked_count;              /* functions replaced: every copy of a hooked name */
    struct pv2_layout_call hooked[PV2_LAYOUT_MAX_HOOKED];
    uint32_t sure_hooked;               /* hooked[] from here on: dead here, but another program file may call it */
};

/* Keep libcd's streaming library (CdRead2, St*, ...) in place when present
 * (default on): code loaded later (video players in overlays) calls it by
 * absolute address. Off: it is reusable dead space like any unused code. */
void pv2_libcd_layout_keep_stream(int on);
/* The image is KUSEG-linked (analysed at its KSEG0 alias): its literal words
 * and lui-built addresses 0x00010000-0x001fffff are references too (default
 * off: in a KSEG0 image such values are mostly plain numbers). */
void pv2_libcd_layout_kuseg(int on);
/* hooked_names[i] != 0 marks name i as implemented by the adapter. The names of
 * libcd's driver (CD_cw, CD_sync ...) are hooked only where code outside libcd
 * calls them: libds and other libraries built on it. */
void pv2_libcd_layout(const pv2_image *image, const struct pv2_libcd_workspace *dws,
                      const struct pv2_libcd_result *detected,
                      const uint8_t hooked_names[PV2_LIBCD_NAMES],
                      struct pv2_layout_workspace *ws, struct pv2_layout_result *out);

#endif
