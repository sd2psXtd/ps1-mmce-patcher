#ifndef PATCHER_V2_PAYLOAD_RELOC_H
#define PATCHER_V2_PAYLOAD_RELOC_H
/* Scatterable resident payload: every input section of the payload is a
 * chunk that can be placed independently. Tables are generated and verified
 * by payload/build.py (per-chunk relocation reproduces a real scattered
 * link); this file installs only the chunks a game needs, at any addresses. */
#include <stdint.h>

enum { PV2_MAX_CHUNKS = 250 };

/* kind: 1 = R_MIPS_32, 2 = R_MIPS_26, 3 = R_MIPS_HI16, 4 = R_MIPS_LO16.
 * The field at (chunk, offset) refers to target_chunk + target_off. A LO16's
 * pair is the HI16 entry whose new high half it must complement. */
/* Packed to 8 bytes; payload/build.py asserts every value fits. */
struct pv2_reloc { uint16_t offset; int16_t target_off; uint8_t chunk, target_chunk;
                   uint16_t kind_pair; /* kind << 13 | pair */ };
#define PV2_RELOC_KIND(r) ((unsigned)((r)->kind_pair >> 13))
#define PV2_RELOC_PAIR(r) ((unsigned)((r)->kind_pair & 0x1fffu))
struct pv2_chunk { uint32_t offset; uint16_t size; uint16_t align; };
struct pv2_symref { uint16_t chunk; uint32_t offset; };   /* chunk 0xffff: absent */
struct pv2_payload_hook { uint16_t name; struct pv2_symref ref; };
struct pv2_payload {
    const char *name; const uint8_t *bytes;   /* 0: bytes live in the payload file at file_offset */
    uint32_t file_offset;
    const struct pv2_chunk *chunks; uint32_t chunk_count;
    const struct pv2_reloc *relocs; uint32_t reloc_count;
    const struct pv2_payload_hook *hooks; uint32_t hook_count;
    struct pv2_symref config, session, disc_config, read_impl, base_impl, file_step, sector_step,
        redirect_step, redirect, load_exec, bios_cd_init, idle_thunk, stream_config, vblank, reset_callback,
        game_gp,   /* stream: mmce_game_gp (gp for game callbacks from the VBlank worker) */
        image_info,   /* pv2_image_info: image id, entry-install cell (mmce_pipe.c) */
        entry_install;   /* pv2_entry_install (v2_idle.S), root with PV2_NEED_ENTRY_INSTALL */
#ifdef PV2_TEST_RETURN_EXEC
    struct pv2_symref returning_exec, irq_entry, exec_manifest;
#endif
};
struct pv2_range { uint32_t start, end; };

/* Mark the chunks reachable from the hooks for the given names, from the
 * configuration objects and from the selected read path (sector path for a
 * mounted disc, else file path). Returns the byte total of needed chunks, or
 * 0 if a name is not implemented by this payload. */
#define PV2_NEED_DISC     1   /* sector read path (mounted disc), else file path */
#define PV2_NEED_REDIRECT 2   /* module pack redirect step + table */
#define PV2_NEED_LOAD_EXEC 4  /* BIOS LoadExec replacement (with REDIRECT) */
#define PV2_NEED_IDLE 8       /* VSync wait idle-poll thunk */
#define PV2_NEED_STREAM 16    /* stream variant: cd_stream_config (buffer set by the launcher) */
#define PV2_NEED_ENTRY_INSTALL 64   /* serves stub modules (payload PV2_REDIRECT_STUB) */
#ifdef PV2_TEST_RETURN_EXEC
#define PV2_NEED_RETURN_EXEC 32
#endif
uint32_t pv2_payload_needed(const struct pv2_payload *p, const uint16_t *names, uint32_t count,
                            int mode, uint8_t needed[PV2_MAX_CHUNKS]);

/* First-fit decreasing placement of the needed chunks plus one extra block
 * (extra_size bytes, 4-aligned; 0 = none) into the ranges, which are
 * consumed. Ties break on lower chunk index. Returns 0 if everything fits. */
int pv2_payload_place(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                      struct pv2_range *ranges, uint32_t range_count, uint32_t extra_size,
                      uint32_t addr[PV2_MAX_CHUNKS], uint32_t *extra_addr);

/* Copy and relocate the needed chunks. map(ctx, a) returns where guest
 * address a is writable (identity on the PS1). Without embedded bytes,
 * fetch(fctx, offset, to, n) reads n payload-file bytes at offset straight
 * into the chunk's place (0 = ok). Returns 0 or a negative code (then
 * nothing may execute the partial install). */
typedef int (*pv2_payload_fetch)(void *fctx, uint32_t offset, uint8_t *to, uint32_t n);
int pv2_payload_install(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                        const uint32_t addr[PV2_MAX_CHUNKS],
                        uint8_t *(*map)(void *ctx, uint32_t a), void *ctx,
                        pv2_payload_fetch fetch, void *fctx);

/* Guest address of a symbol after placement (0 if absent / not placed). */
uint32_t pv2_payload_address(const struct pv2_symref *ref, const uint8_t needed[PV2_MAX_CHUNKS],
                             const uint32_t addr[PV2_MAX_CHUNKS]);
#endif
