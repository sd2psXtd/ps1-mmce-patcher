/* SPDX-License-Identifier: MIT
 * Module starter (starter.c): layout shared by the launcher (writes the pack
 * and the starter's parameters) and the payload (LoadExec replacement, return). */
#ifndef PV2_STARTER_H
#define PV2_STARTER_H
#define PV2_STARTER_MAX 3168       /* the blob's room, in a module's text and on a stack */
#define PV2_STARTER_BY_NAME 8      /* second entry, from the LoadExec replacement; t8: the record, a0: file
                                    * offset of what is left of the text, a1: stack pointer (0: the header's),
                                    * a2: where the rest goes, a3: its bytes */
#define PV2_STARTER_RETURN 16      /* third entry, from v2_back.S; a0: struct pv2_starter_notes */
#define PV2_STARTER_PARAMS 24      /* struct pv2_starter_params */
#define PV2_STARTER_NOTHING (PV2_STARTER_MAX - 8)   /* jr ra; nop: the entry of a record that only brings its segments */
#ifndef __ASSEMBLER__
#include <stdint.h>
#define PV2_MODULES 64u            /* modules of a disc (Rayman 2 has 59) */
#define PV2_REDIRECTS 16u          /* the same without a disc overlay: they are in a table of the resident */
#define PV2_SEGMENTS 8u            /* pieces of a module's resident outside its text */
struct pv2_starter_params {
    uint32_t select, baud;         /* JOY_CTRL that selects the card (its slot); SIO reload */
    uint32_t fd[2], gap[2];        /* [0]: the pack; [1]: the file the texts are in, bytes between its sectors' data */
    uint32_t vector[4];            /* exception vector (0x80000080) the launcher found */
    uint32_t record;               /* first entry: the module's record in the pack */
};
/* A module's record in the pack, followed by the bytes of its segments. */
struct pv2_module_record {
    uint32_t text, to, bytes;      /* the text: offset in the file fd[1]; guest address; size */
    uint32_t count;
    struct { uint32_t to, bytes; } seg[PV2_SEGMENTS];
    uint32_t bss, bss_end, gp, sp; /* PS-X EXE header, for a start by name; sp 0: the caller's */
    uint32_t entry, word[2];       /* pc0; what a jump to the starter replaced there */
    uint32_t patched;              /* 0: the entry is as it was */
    uint32_t halt;                 /* a halt loop in the module, for its return address; 0: none */
    uint32_t back, notes;          /* pv2_back, pv2_notes of its resident: it can return; 0: not */
};
/* What a start leaves for the return, in the module's resident: the caller, pc0, the words
 * there that lead to the starter, the caller's exception vector, the residents to bring again (bits), the module's record. */
struct pv2_starter_notes { uint32_t ra, entry, jump[2], vector[4], images, record; };
/* In the pack, for each program that a module may return to: what its resident has outside
 * its text. Nothing of it changes while the game runs. */
struct pv2_resident_image {
    uint32_t at;                   /* its bytes in the pack */
    uint32_t sum;                  /* pv2_image_sum over them, from the first word of `config` on; PV2_NO_IMAGE: no
                                    * module may return to it; that word itself: they may have changed */
    uint32_t config;               /* the resident's mmce_config, starts with PV2_CONFIG_MAGIC */
    struct { uint32_t to, bytes; } seg[PV2_SEGMENTS];
};
#define PV2_CONFIG_MAGIC 0x45434d4du
#define PV2_NO_IMAGE 0xffffffffu        /* what is at 0 (config) never adds up to it */
#define PV2_IMAGES 31u                  /* the first modules', then that of the boot EXE that the launcher loaded: bits of a positive number */
static inline uint32_t pv2_image_sum(uint32_t sum, const volatile uint32_t *w, uint32_t bytes) {
    for (; bytes; bytes -= 4u) sum = ((sum << 5) | (sum >> 27)) + *w++;
    return sum;
}
/* What the residents need of a record to start its module by name. */
struct pv2_module_start { uint32_t text, to, bytes, bss; union { struct { uint32_t bss_end, gp, sp, entry; }; uint32_t changed[4]; }; };
/* A program for the BIOS's Exec: bss is where the module starter goes, changed[] are records (0: no more) with nothing but the
 * sectors that patching changed. */
#define PV2_CHANGED (4u * PV2_SEGMENTS)
/* The modules by name (hash; record 0: refused). */
struct pv2_module_names { uint32_t name[PV2_MODULES], record[PV2_MODULES]; };
/* A disc of a playlist: how the resident comes to the next one, and what cd_disc_config tells of this one
 * (mmce_pipe.c change_disc). */
struct pv2_disc_record {
    uint32_t disc, next;           /* handle of the mounted disc; number of the disc after this one (CHANGE_DISC) */
    uint32_t bytes;                /* how much of disc_config the residents have */
    uint32_t disc_config[6 + 99];  /* struct cd_disc_config from `count` on */
    struct pv2_disc_seal { uint32_t boot[2], places, guard; } seal;   /* the launcher's own: for which boot EXE this disc is ready */
};
/* The head of the pack: the overlay's table of runs (ps1-mmce-disc.md), the launcher's own values, the images of the
 * residents, and what the residents read: the disc, names, starts, a starter. Those are in the sectors from PV2_PACK_WINDOW on, which
 * a card that serves patched sectors has as the first sectors of the disc (launcher/pack.c write_head). */
#define PV2_PACK_HEAD 8192u        /* all but the starter, which ends where the first module's sectors begin */
#define PV2_PACK_MODULES 12288u
#define PV2_PACK_WINDOW 4096u
#define PV2_PACK_STARTER (PV2_PACK_MODULES - PV2_STARTER_MAX)
#define PV2_PACK_STARTS (PV2_PACK_HEAD - PV2_MODULES * (uint32_t)sizeof(struct pv2_module_start))   /* of each module */
#define PV2_PACK_NAMES (PV2_PACK_STARTS - (uint32_t)sizeof(struct pv2_module_names))
#define PV2_PACK_DISC (PV2_PACK_NAMES - (uint32_t)sizeof(struct pv2_disc_record))
#define PV2_PACK_IMAGES (PV2_PACK_DISC - PV2_IMAGES * (uint32_t)sizeof(struct pv2_resident_image))
#define PV2_PACK_BOOT (PV2_PACK_IMAGES + (PV2_IMAGES - 1u) * (uint32_t)sizeof(struct pv2_resident_image))
#endif
#endif
