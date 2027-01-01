/* Shared by the launcher's own files:
 *   main.c        start, disc mount, boot EXE load, hand-off
 *   log.c         messages, warnings, stop
 *   card.c        MMCE files and image blobs, PV2PAYLD.BIN
 *   kernel_ram.c  SYSTEM.CNF kernel setup, free kernel RAM
 *   patch.c       one program image: facts -> plan -> installed resident
 *   share.c       modules that use the boot EXE's resident
 *   pack.c        the disc's modules: search, patch, pack, index
 */
#ifndef PV2_LAUNCHER_H
#define PV2_LAUNCHER_H
#include <stddef.h>
#include "core.h"
#include "screen.h"
#include "mmce/mmce.h"
#include "mmce/mmce_fs.h"
#include "mmce/mmce_disc.h"
#include "sio/transport.h"
#include "image_facts.h"
#include "payload_reloc.h"
#include "plan.h"
#include "resident_place.h"
#include "payload/burst_rate.h"

/* ---- log.c ---- */
_Noreturn void die(const char *s);
/* What the player should know before the game runs: only these hold the start.
 * Those of the module pack are kept in its index, a later start repeats them. */
enum { WARN_REFUSED, WARN_SKIPPED, WARN_LIMIT, WARN_SUBQ_MODULE, WARN_MODULE_ROOM, WARN_NO_CHANGE, WARN_PACK_END,
       WARN_SUBQ_BOOT = WARN_PACK_END, WARN_SUBQ_FIRMWARE, WARN_GAME_ID, WARN_DISCS, WARN_COUNT };
#define WARN_PACK_BITS ((1u << WARN_PACK_END) - 1u)
extern uint32_t warnings;
extern const char *const warning_text[WARN_COUNT];
extern uint32_t known_warnings;               /* came with the cached pack: an earlier start has shown them (pack.c) */
void warn(unsigned which);
#ifdef PV2_TEST_SERIAL
/* PV2_TEST_SERIAL (a small image only, it needs 0.5 KiB): every launcher message also goes to the sd2psx USB serial
 * (MMCE command 0x26 of the patched firmware), once the SIO is set up. */
extern int serial_ready;
void logged_message(const char *s);
void logged_stage(const char *s);
void logged_hex_message(const char *s, unsigned v);
void placement_hex(const char *s, unsigned v);   /* serial only */
#ifndef PV2_LOG_C
#define message logged_message
#define stage logged_stage
#define hex_message logged_hex_message
#endif
#endif

/* ---- the running session (main.c) ---- */
struct file { const sio_bus_t *bus; unsigned slot; uint8_t fd; };
struct session {
    unsigned slot; uint8_t fd; uint32_t baud, pack_fd;
    /* The data track's own file (0xff: none). With a module pack the residents read the game's data
     * through it, so they need only the file read path, which the pack needs anyway. */
    uint8_t data_fd; uint32_t data_stride, data_offset;
    const sio_bus_t *bus;
    uint32_t burst;   /* pv2_session.burst, 0: no disc bursts (probe_burst) */
    uint16_t burst_ladder[BURST_LADDER];   /* pv2_session.ladder */
    /* The device puts the patched sectors of the modules into the disc itself
     * (SET_DISC_OVERLAY, ps1-mmce-disc.md): residents have no redirect step. */
    int overlay;
    int sound_map;   /* the drive's controller plays sound from the CPU (find_sound_map): only the real console */
    int music;       /* and the MMCE makes such sound of audio tracks (burst_sound) */
    uint32_t sector_lines;   /* cd_stream_config.sector_lines (main.c) */
    int copied_loader;       /* the boot EXE copies the code that starts programs somewhere, where all of them use it (image_facts.h) */
};
extern struct session g;
enum { LINES_60 = 13427, LINES_60_PAL = 13303, LINES_50 = 13334, LINES_50_NTSC = 13453, LINES_USUAL = LINES_50 << 16 | LINES_60 };
enum { LADDER_WORDS = BURST_LADDER / 2 };
static inline uint32_t ladder_word(uint32_t i) { return g.burst_ladder[2u * i] | (uint32_t)g.burst_ladder[2u * i + 1u] << 16; }
extern struct iso disc;
/* Between the layout workspace and the detection workspace. The boot EXE's resident may lie there: no reads of parts of a
 * sector once it is installed. */
#define DISC_SECTOR 0x801f7800u
extern uint8_t disc_handle;
extern uint32_t selected_ack;
/* What the launcher and the residents know of the mounted disc (read_about). The first part is that of the residents'
 * struct cd_disc_config from `count` on (patch.c install_disc checks it), and of struct pv2_disc_record. */
struct disc_about {
    uint32_t tracks, leadout, data_sectors, region, subq_first, subq_last, track_lba[99];
    uint8_t track_type[99];                   /* 0: audio */
    uint16_t subq;                            /* subchannel Q overrides on the device (0: none) */
};
#include "console_facts.h"
uint32_t boot_region(const char *boot);        /* patch.c */
/* A playlist: the resident changes the disc when the lid was opened and closed (payload/mmce_pipe.c). Every disc
 * has its own modules and pack. The program that runs may be of any of them, so the resident of the boot EXE must lie at the
 * same places on all of them. */
#define DISCS 16u
struct disc_set {
    uint32_t usable;                          /* bit n: disc n (from 1) */
    uint32_t tracks;                          /* the most that one of them has */
    int subq;                                 /* one of them has overrides */
};
extern struct disc_set discs;
extern uint32_t disc_number;
static inline int several_discs(void) { return (discs.usable & (discs.usable - 1u)) != 0; }
extern int launched_by_suite;
extern int preparing;                         /* only fill the pack (PV2_REQUEST_PREPARE) */
_Noreturn void back_to_host(const char *why);
/* Boot re-read buffer; also the shared trampoline words, each at its own time. */
/* 4 KB in the detection workspace: a program ends below it, and it is only used while none is analysed. */
#define reread (*(uint8_t (*)[4096])(uintptr_t)0x801f8000u)
extern void bios_flush_cache(void);

/* ---- card.c ---- */
extern const char payload_name[];
extern const uint32_t payload_sum[2];         /* sum_words of the PV2PAYLD.BIN of this build (patch.c) */
extern const uint32_t payload_size;
extern const uint32_t payload_part[], payload_part_sum[][2];   /* where its parts begin, and the end; their sums */
extern int no_blob_views;                     /* the device has no OPEN_DISC_BLOB */
int read_file(void *file, uint32_t at, void *dst, uint32_t length);
int file_size(struct file *f, uint32_t *size);
int close_file(struct file *f);
int open_blob(const char tag[4], uint8_t access, uint8_t *fd);   /* 0, 1: no_blob_views, -1: error */
int write_all(uint8_t fd, const uint8_t *data, uint32_t bytes);
extern uint32_t write_fail;                   /* error << 16 | result << 8 | written & 0xff of the last failed write */
void check_payload_file(const sio_bus_t *bus, unsigned slot);
int open_payload(struct file *f, unsigned part);   /* part: number of the variant, pv2_variant_count: the module starter */
int read_payload(void *file, uint32_t at, uint8_t *to, uint32_t n);
int payload_ahead(struct file *f, uint32_t at, uint8_t *room, uint32_t n);
int close_payload(struct file *f);
/* These bytes are about to be written: the payload may not be taken from RAM any more. */
void take_payload_room(struct pv2_range r);
#define PACK_BUFFERS 0x801bb000u              /* pack.c has its buffers from there up to the launcher */
#define PACK_OPEN MMCE_FS_BLOB_READ

void read_starter(uint8_t *to);               /* the module starter (payload/starter.c), PV2_STARTER_SIZE bytes; patch.c */

/* ---- one program image ---- */
#include "payload/starter.h"
#include "payload/shared_config.h"
/* A function that nothing needs any more when the first program is looked at: its code is overwritten then (patch.c, plan; loader.ld). */
#define EARLY __attribute__((noinline, section(".early")))
extern uint8_t __early_start[], __plan_end[];
#define ONCE(s) ({ static const char t_[] __attribute__((section(".early_text"))) = s; t_; })   /* a text of theirs, gone with them */
#define PLANNED __attribute__((section(".bss.plan")))   /* data in its place; zero when the first program is looked at */
/* module_file_off: offset in the module's record (struct pv2_module_record, then its
 * resident outside its own text, one segment per used free range), else in the file. */
#define IN_RECORD 0x80000000u
enum { HOME_AGAIN = 2 };
struct pv2_target {
    uint32_t base, size;   /* guest load address and text bytes */
    uint32_t hole_at, hole;   /* zeros of the text that are not in memory (image.h), pack.c load_program */
    uint8_t *data;         /* current location of the text (boot EXE: base, or its stage) */
    int module;            /* retargets applied directly */
    int first;             /* module: the boot EXE, started from the pack (BOOT_PACKED) */
    int kuseg;             /* KUSEG-linked, analysed at its KSEG0 alias */
    uint32_t entry;        /* PS-X EXE pc0 (start-up code for the crt0 analysis) */
    int index;             /* module index, -1 for the boot EXE */
    uint32_t bss_end;      /* boot EXE: end of its BSS (header), 0: none */
    int boot;              /* module: the boot EXE's file, or a copy, for a program that starts it again */
    int inside;            /* module: what was inside a packed program (pack.c find_inside). The module starter brings all of it */
    uint8_t *hi_data;      /* module: staging copy of the kernel RAM (K_STAGE) and of the high window */
    uint32_t hi_bytes, record_room;   /* what there is for the window's, and for what the module starter brings */
    /* out */
    uint32_t config_at, session_at, exec_at; /* guest addresses */
    int by_name;                             /* its LoadExec calls are hooked */
    int by_table;          /* so is the BIOS's own table: a call of LoadExec from code outside the program */
    uint32_t table_word;   /* module: the staged word for it */
    int in_libcd;          /* resident placed in dead libcd code */
    int idle;              /* VSync wait idle-poll hook installed */
    int burst;             /* disc reads in bursts */
    int stream;            /* streaming resident */
    struct pv2_range win;  /* verified high window (Psy-Q stack reserve), or empty */
    struct pv2_range high; /* what the resident takes of it, end 0: nothing */
    struct pv2_range seg[PV2_SEGMENTS]; /* modules: resident outside the text */
    uint32_t seg_count;
    int shared;            /* modules: calls the boot resident through trampolines; boot: serves them */
    uint32_t halt_at;      /* modules: 8 bytes of dead libcd code for a halt loop, 0: none */
    uint32_t starter_at;   /* modules: where the module starter goes in its text, over whatever is there (the last segment), 0: nowhere */
    int summed;            /* module: a sum of its text is kept, nothing in it may change after it was packed */
    int apart;             /* module: its text does not replace some other program, it may return to it */
    int called;            /* module: a function of it is its entry, and the boot program goes on after that */
    uint32_t back, notes;  /* modules: pv2_back and pv2_notes, if it can return */
    int home;              /* 1: the resident's data is inside the text; HOME_AGAIN: it is brought back as it was at the start */
    struct pv2_resident_image *image;   /* where to note what a module that returns to this program must find again (0: no room); its
                            * `at`: 0: none may return, else pack.c puts in the place */
};
#define HALT_BYTES 8u
/* High window: the low part of the game's stack reserve, between the end of its heap and $sp less the stack margin.
 * None if the start-up code is not recognised. Modules stage their copy of it in up to HI_STAGE bytes. For the boot
 * EXE it also stays between the launcher image and the launcher stack. */
#define HI_STAGE PV2_STACK_WINDOW_STAGE
/* Modules stage reclaimed kernel RAM (0x80008000..0x80010000) before the
 * window copy. */
#define K_LOAD_EXEC (0x80000200u + 4u * 0x51u)   /* in the BIOS's table of its A0h functions */
#define K_STAGE_LO 0x80008000u
#define K_STAGE 0x8000u

/* patch.c: analyse, place, install and configure one image. For the boot EXE
 * the edits to original words are left in `plan` for the guarded commit; for modules
 * they are applied to the scratch copy. Returns NULL or a refusal reason. */
const char *patch_target(struct pv2_target *t, int mode);
void learn_boot_kernel(const struct pv2_target *t);
/* A program that calls no libcd function: refused as a boot EXE. A module that uses the boot EXE's code (a stage of
 * Jumping Flash!) needs no patch and is served unchanged: its calls land on the entry jumps of the replaced
 * functions. One that drives the CD hardware itself fails the layout check. */
extern const char NO_LIBCD_CALLS[];
extern const char REPACK[];        /* a module's kernel RAM is not free for the boot EXE */
extern const char SHARE_FAILED[];
extern patch_plan plan;
struct pv2_disc_record *disc_records(void);       /* two, after patching */
uint8_t *at_target(void *target, uint32_t a);     /* where a guest address of the image is now */
void tput32(struct pv2_target *t, uint32_t a, uint32_t v);
/* A field of a structure of the resident (payload/shared_config.h) that is at `at` in the image. */
#define SET(t, at, type, field, value) do { \
        _Static_assert(sizeof ((struct type *)0)->field == 4u, #field ": not a word"); \
        tput32(t, (at) + (uint32_t)offsetof(struct type, field), value); \
    } while (0)
int movie_library(struct pv2_target *t, uint32_t to, uint32_t buffer);
int bound_word(struct pv2_target *t, uint32_t at, uint32_t replacement);
int bound_pair(struct pv2_target *t, uint32_t at, uint32_t first, uint32_t second);
void patch_staged_pair(uint32_t *words, uint32_t at, uint32_t first, uint32_t second);
/* File offset of a guest address in a module, or IN_RECORD | its offset in the
 * module's record; 0: absent (the chunk is not part of this module's resident). */
uint32_t module_file_off(const struct pv2_target *t, uint32_t a);
int read_mode(int redirecting);
extern struct pv2_resident_image boot_image;   /* of the boot EXE that the launcher loaded */
extern uint32_t boot_places;       /* where the boot EXE's resident is and what it has, as one number */

/* The resident of one image, planned (patch.c). */
#define SHARE_NAMES 40u
struct shared_module { uint32_t block, file_off, reset_cb, slots, ds_reading;   /* slots: its own callback variables (own_callbacks), side by side */
    uint8_t idle, whole, count, names[SHARE_NAMES]; uint16_t sector_frame; };
struct placement {
    const struct pv2_payload *payload;
    struct pv2_resident_hooks hooks;
    uint8_t needed[PV2_MAX_CHUNKS];
    uint32_t addr[PV2_MAX_CHUNKS];
    int mode;                          /* PV2_NEED_*, for the read path */
    int stream, use_idle, load_exec;
    int thunk;                         /* the idle thunk is placed (a shared module may need it alone) */
    uint32_t scratch, scratch_bytes;   /* sector buffer + VBlank stack */
    uint32_t sector_frame;             /* more of that stack: image_facts.h, the largest of all it serves */
    int sharing;                       /* boot: serves modules */
    int whole;                         /* image_facts.h whole_reads, of all it serves */
    struct shared_module own;          /* boot, sharing: its own calls go through trampolines too; or guarded ones */
    uint32_t tramp, tramp_bytes;
    int guard;                         /* they keep the temporary registers (image_facts.h kept_temps) */
    int by_choice;                     /* a smaller payload would do; worse: with this one something is left out for it */
    int worse;
};
extern const struct pv2_payload *const pv2_variants;   /* smallest first */
extern const uint32_t pv2_variant_count;
static inline uint32_t placed_at(const struct placement *p, const struct pv2_symref *ref) {
    return pv2_payload_address(ref, p->needed, p->addr);
}
/* Where a libcd name of a program goes. CdRead: by way of the one that knows whole sectors, if that is there. */
static inline uint32_t placed_hook(const struct placement *p, uint16_t name) {
    if (name == PV2_LIBCD_CdRead && p->mode & PV2_NEED_WHOLE) return placed_at(p, &p->payload->whole);
    uint32_t at = 0;
    for (uint32_t k = 0; k < p->payload->hook_count && !at; ++k)
        if (p->payload->hooks[k].name == name) at = placed_at(p, &p->payload->hooks[k].ref);
    return at;
}

/* ---- ranges ---- */
/* r minus [lo, hi); a range is split while there is room for the second part. */
uint32_t range_cut(struct pv2_range *r, uint32_t n, uint32_t cap, uint32_t lo, uint32_t hi);
/* a := a intersected with b (at most cap pieces). */
uint32_t range_and(struct pv2_range *a, uint32_t an, const struct pv2_range *b, uint32_t bn, uint32_t cap);

/* ---- kernel_ram.c: reclaimed kernel RAM (BIOS CD driver removed) ---- */
#define KERNEL_RANGES 8u   /* a BIOS's surveyed ranges, the one above its tables, room for exact cuts */
extern struct pv2_range kernel_free[KERNEL_RANGES];   /* of the last kernel_ranges() image */
extern uint32_t kernel_free_count, kernel_bytes;
/* The boot EXE's free kernel RAM, once known. Modules are packed before the boot EXE is read, so one may take kernel
 * RAM that the boot EXE uses itself (Dead or Alive). Then its ranges are kept here, and the modules are packed again
 * inside them. */
extern struct pv2_range boot_kfree[KERNEL_RANGES];
extern uint32_t boot_kfree_count, boot_kfree_known;
void parse_game_conf(const char *cnf_text);
extern uint32_t cnf_tcb, cnf_event, cnf_stack;
extern struct pv2_range kernel_moved;          /* where modules put the kernel's tables */
void apply_game_conf(void);
uint32_t kernel_key(void), card_state(void), *counter_flag(void);
void kernel_ranges(const struct pv2_target *t, const struct pv2_image_facts *f);
void claim_kernel_ram(void);
void clear_kernel_ram(void);
void remove_cd_driver(void);                  /* the BIOS's, before a resident lands in its RAM */

/* ---- pack.c ---- */
/* pack_offset: the text's sectors (without an overlay: all of them), record: struct pv2_module_record. */
struct pv2_redirect_entry { uint32_t lba, count, pack_offset, flags, name_hash, record; };
struct pv2_redirect { uint32_t count; struct pv2_redirect_entry e[PV2_MODULES]; };
#define MODULE_REFUSED 1u
#define MODULE_SEGMENTS 2u           /* only the module starter can bring all of it */
#define MODULE_ENTRY 4u              /* its entry leads to the starter in its text, whoever loaded it */
#define MODULE_LOADS 8u              /* its LoadExec calls are hooked */
#define MODULE_BACK 32u              /* may return to the boot EXE, if its resident allows it (struct pv2_resident_image) */
#define MODULE_READABLE 16u          /* MODULE_ENTRY, and this start's boot resident is not in its way */
#define MODULE_GROUP(flags) ((flags) >> 24)   /* that its sectors belong to (ps1-mmce-disc.md: guarded groups) */
extern struct pv2_redirect redirect;
extern uint8_t entry_module[PV2_MODULES];   /* redirect entry -> module index */
/* boot: the boot EXE or a copy of it (a program may start it again). BOOT_PACKED: it has no room beside the launcher,
 * or lies where the launcher is, and is started from the pack like any other program of the disc (load_packed). */
enum { BOOT_AGAIN = 1, BOOT_PACKED };
struct module { uint32_t lba, size, hash, boot; };
extern struct module modules[PV2_MODULES];
/* From this "sector" on: programs that are on no sector as they are. The boot program unpacks them and hands them to the BIOS's Exec
 * (blob EEXE, ps1-mmce-image.md); hash is their key (payload/mmce_pipe.c pv2_exec_program). */
#define FIRST_HANDED 0xf00000u
#define HANDED(lba) ((lba) >= FIRST_HANDED)
extern uint32_t module_count;
/* The pieces of the residents outside the programs: address / 4 below, words above (32 KiB at most). 0: none. */
extern uint32_t module_seg[PV2_MODULES][PV2_SEGMENTS];
static inline uint32_t seg_pack(struct pv2_range a) { return ((a.start & 0x1fffffu) >> 2) | ((a.end - a.start + 3u) >> 2) << 19; }
static inline struct pv2_range seg_range(uint32_t s) {
    const uint32_t start = 0x80000000u | (s << 13) >> 11;
    return (struct pv2_range){start, start + ((s >> 19) << 2)};
}
/* Above the launcher's stack, where the last step of the start goes (load_packed, start_boot): nobody needs them by then. */
#define VALUES (*(struct values *)(uintptr_t)0x801ff000u)
struct values {
    /* Pack offsets of each module's copies of mmce_config and pv2_session, of
     * the parameters of its module starter, and of the sum of its text (text_sum); 0: none. */
    uint32_t at[PV2_MODULES][4];
    /* Bytes of the text from there to its end, if the sum is a CRC (header_crc); else 0. */
    uint32_t behind[PV2_MODULES][3];
    /* RAM each analysed module may write besides kernel RAM, [start, end): from its text, or the lowest address below
     * it that its code builds or uses, to the top of RAM, where Psy-Q's start-up puts BSS, heap and stack. All of RAM
     * if that start-up is not recognised. The shared resident may use the boot EXE's dead libcd code outside all of
     * these (Granstream Saga). */
    struct pv2_range forbid[PV2_MODULES];
    struct pv2_range text[PV2_MODULES];   /* of every packed module */
};
/* Behind them, from the start on: the boot EXE's name and `about`. */
#define BEHIND_VALUES (*(struct behind_values *)(uintptr_t)(0x801ff000u + sizeof(struct values)))
struct behind_values { struct disc_about disc; char boot[NAME_CAP]; };
_Static_assert(sizeof(struct values) + sizeof(struct behind_values) <= 0xe00u, "the BIOS' stack is behind it");
#define about BEHIND_VALUES.disc
#define boot_name BEHIND_VALUES.boot
/* In their place until the first program is looked at: only the EARLY functions need these. */
#define EARLY_NAMES (*(struct early_names *)(uintptr_t)0x801ff000u)
struct early_names { char image[NAME_CAP], game[MMCE_GAME_ID_MAX + 1]; };
_Static_assert(sizeof(struct early_names) <= sizeof(struct values), "early names");
#define module_forbid VALUES.forbid
#define module_text VALUES.text
void build_pack(struct extent boot);
int read_program(void *extent, uint32_t at, void *dst, uint32_t bytes);   /* struct reader over a program of the disc; what is */
uint32_t program_size(struct extent e);                                   /* inside, if the image has it (blob UEXE) */
uint32_t packed_boot(void);                   /* the redirect entry of a BOOT_PACKED module, or redirect.count */
#define START_WORDS 23u
uint32_t load_packed(uint32_t i, uint32_t block[START_WORDS]);   /* where hi_copy goes, and its parameters */
int no_overlay(void);                         /* the disc as it is; -1: the device has no overlays */
void starter_params(struct pv2_starter_params *p, uint32_t record);   /* for this start */
int module_readable(uint32_t i);              /* a read of module i's sectors may bring it */
void start_pack(uint32_t guard);              /* the pack for this start's handles and speed; as overlay, some modules guarded */
uint32_t guarded_modules(void);
extern uint32_t boot_room;                    /* where the pack has room for what keep_boot_image writes; 0: no need */
void keep_boot_image(uint32_t at);
/* A playlist: the record of the mounted disc in its pack; next: the disc after it. */
void write_disc_record(unsigned next, const struct pv2_disc_seal *seal);
void read_disc_seal(struct pv2_disc_seal *seal);
void sum_words(const void *data, uint32_t bytes, uint32_t sum[2]);   /* patch.c */
#define SUM_START(bytes) {0x5056u, (bytes)}                          /* the same in pieces of whole words */
void sum_more(const void *data, uint32_t bytes, uint32_t sum[2]);
void pack_put(uint8_t fd, uint32_t at, const void *data, uint32_t bytes);   /* or die */
uint32_t launcher_build_id(void);             /* its code, constant tables and payload */

/* ---- share.c ---- */
#define SHARED_MODULES 16u                    /* of the first ones */
extern struct shared_module shared[SHARED_MODULES], share_tmp;   /* index: redirect entry */
extern uint32_t shared_count;
/* Kernel RAM free for every analysed module (intersection). */
extern struct pv2_range share_kfree[KERNEL_RANGES];
extern uint32_t share_kfree_count, share_kfree_known;
extern int boot_again;                        /* the boot EXE is the last module: 1 again, 2 it starts itself; only parts of it share */
int part_of_boot(const struct pv2_target *t, const struct pv2_image_facts *f);   /* a module without its own CdInit */
extern int share_off;                         /* set after a failed shared placement: repack without sharing */
extern struct pv2_range share_window;         /* the boot's stack window: never shared */
#define SHARE_SLOT 28u
#define SHARE_COMMON (45u * 4u)               /* behind them if the callbacks are the image's variables */
#define GUARD_HEAD 12u                        /* words of a guard before the call, and with it and behind it */
#define GUARD_TAIL 15u
void guard_part(uint32_t *to, int tail);      /* patch.c: plan_guard */
#define share_words ((uint32_t *)(uintptr_t)reread)   /* free once the boot EXE is verified */
#define NO_SLOT 0xffffffffu
uint32_t share_slot(const struct shared_module *s, uint16_t name);
const char *share_module(struct pv2_target *t, const struct pv2_image_facts *f, const struct placement *p);
const char *share_hooks(const struct pv2_image_facts *f, struct placement *p, int *idle);
uint32_t share_reserve(void *context, struct pv2_range *r, uint32_t n, uint32_t cap);
uint32_t share_build(const struct placement *p, const struct shared_module *s, uint32_t thunk);
const char *share_fixup(const struct placement *p, uint32_t thunk);
#endif
