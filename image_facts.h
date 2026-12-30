/* SPDX-License-Identifier: MIT
 *
 * What the patcher knows about one program (the boot EXE or a module) from its bytes and header alone: no console, no
 * other program, no placement. Same program, same facts: so they can be kept in the disc image and tested on a PC.
 * launcher/patch.c decides from them whatever depends on the console or on the other programs of the disc. */
#ifndef PV2_IMAGE_FACTS_H
#define PV2_IMAGE_FACTS_H
#include "libcd_layout.h"
#include "crt0.h"
#include "idle_detect.h"

struct pv2_program {
    const uint8_t *data;    /* its text */
    uint32_t base, size;    /* load address (KSEG0 alias for a KUSEG-linked program), text bytes */
    uint32_t entry;
    int module, kuseg;
    uint32_t hole_at, hole; /* zeros that are not in memory (image.h) */
};

enum pv2_facts_status {
    PV2_FACTS_OK,
    PV2_FACTS_WORKSPACE,    /* libcd detection workspace exhausted */
    PV2_FACTS_LAYOUT,       /* unsupported libcd use: layout.status, layout.detail_name */
    PV2_FACTS_NO_CALLS      /* passes the layout check, calls no libcd function */
};
enum { PV2_FACTS_KERNEL_CUTS = 16, PV2_FACTS_EXEC_SITES = 16 };

/* Everything after `layout` is only set with PV2_FACTS_OK. */
struct pv2_image_facts {
    uint32_t status;
    struct pv2_libcd_result detected;
    struct pv2_layout_result layout;
    uint32_t reset_callback;            /* libetc ResetCallback, called by libcd's CdInit (0: not found) */
    uint32_t callback_slots;            /* CD_cbsync (0: not found) */
    uint32_t ready_slot;                /* CD_cbready then */
    uint32_t own_callbacks;             /* somebody else than libcd's callback functions sets one of them: the library above a hooked
                                         * driver (CD_cw ...), or the program */
    uint32_t ds_reading;                /* with a hooked driver: libds's word that is 1 while a DsRead runs (0: not found) */
    /* Kernel RAM (0x80000000-0x8000ffff). */
    uint32_t removes_cd_driver;         /* calls _96_remove */
    struct pv2_kernel_cut {
        uint32_t start, end;
        uint32_t exact;                 /* 0: a free range touching it is not free at all */
    } kernel_cut[PV2_FACTS_KERNEL_CUTS];/* in order; one over everything if there are more */
    uint32_t kernel_cuts;
    uint32_t thread_table;              /* sets up the kernel's threads itself (kernel_ram.c) */
    struct pv2_stack_window window;     /* the stack reserve */
    uint32_t window_status;             /* enum pv2_stack_window_status */
    struct pv2_idle_site idle;
    int32_t idle_found;                 /* pv2_find_vsync_idle */
    uint32_t writes_from;               /* module: lowest RAM address it may write */
    uint32_t exec_site[PV2_FACTS_EXEC_SITES];   /* calls of BIOS LoadExec and Load outside dead libcd code; LoadTest's stub */
    uint8_t exec_function[PV2_FACTS_EXEC_SITES];/* 0x51, 0x42, 0x41; 0x43: Load, and Exec next to it */
    uint32_t exec_sites;
    uint32_t cd_init[2];                /* stubs of BIOS _96_init with such a call (0: none) */
    uint32_t starts_programs;           /* calls BIOS Exec: a program may return to it */
    uint32_t exec_stub;                 /* its stub of Exec, if it has the usual form; 0: none */
    uint32_t leaves_at;                 /* goes back to the caller of Exec by itself, with what Exec kept: here (li $v0,1; lw $ra,52($a0) ...); 0: does not */
    uint32_t heap_at;                   /* the instruction with the place where it sets the kernel's tables up again; 0: none known */
    uint32_t copied_loader;             /* has the code that calls LoadExec run at another address */
    uint32_t sector_frame;              /* stack of a function that takes a whole sector onto it (0: none) */
    uint32_t whole_reads;               /* CdRead is asked for whole sectors somewhere */
    uint32_t plain_read_mode;           /* CdRead sets the mode it is given, without CdlModeSize1 */
    uint32_t decodes;                   /* drives the MDEC (Sony's library has the address of its first DMA register) */
    uint32_t kept_temps;                /* calls after which a temporary register is read that nobody has set since */
};

/* Where a program may begin: usually 0x80010000. A few lie in the free end of the kernel's 64 KB, behind its
 * tables (NFL Quarterback Club 97, the programs of The Lost World in Europe). */
#define PV2_PROGRAM_LOW 0x8000e800u
/* KUSEG RAM address (0x0000e800-0x001fffff) to its KSEG0 alias (same RAM). */
static inline uint32_t pv2_kuseg_fold(uint32_t a) {
    return a >= (PV2_PROGRAM_LOW & 0x1fffffffu) && a < 0x00200000u ? a | 0x80000000u : a;
}
/* FNV-1a step of a file name hash: "DIR\\NAME.EXT", upper case, no ";1". */
#define PV2_NAME_HASH_START 2166136261u
static inline uint32_t pv2_name_hash(uint32_t h, uint8_t c) {
    if (c == '/') c = '\\';
    if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32);
    return (h ^ c) * 16777619u;
}
/* "lui gp; addiu gp; j main; nop" at the entry: a module without start-up code
 * that runs as a subroutine of the program that loaded it. */
int pv2_overlay_entry(const struct pv2_program *p);

/* hooked: libcd names the payload serves. The workspaces are only used here. */
void pv2_image_facts(const struct pv2_program *p, const uint8_t hooked[PV2_LIBCD_NAMES],
                     struct pv2_libcd_workspace *detect_ws, struct pv2_layout_workspace *layout_ws,
                     struct pv2_image_facts *out);
#endif
