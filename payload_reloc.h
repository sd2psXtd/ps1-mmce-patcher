#ifndef MMCE_GAME_PATCHER_PAYLOAD_RELOC_H
#define MMCE_GAME_PATCHER_PAYLOAD_RELOC_H
/* Scatterable resident payload: every input section of the payload is a
 * chunk that can be placed independently. Tables are generated and verified
 * by payload/build.py (per-chunk relocation reproduces a real scattered
 * link); this file installs only the chunks a game needs, at any addresses. */
#include <stdint.h>

/* Chunk indices are bytes in struct pv2_payload.needs (hard maximum 256). The launcher's arrays per chunk grow with
 * this limit (~12 bytes each). The stream payload has some 230 chunks, a dozen more with PV2_DEBUG. */
enum { PV2_MAX_CHUNKS = 256 };

/* A relocation: the word at `word` of its chunk refers to off in `chunk`. A LO16 must complement the new high half of
 * its HI16, which refers to hi_off in hi_chunk. They are in chunk order, those of a chunk start at its first_reloc.
 * The payload file has them, not the launcher, which has only the chunks that each chunk's relocations refer to, from
 * its first_need on. payload/build.py asserts that every value fits. */
enum { PV2_RELOC_32, PV2_RELOC_26, PV2_RELOC_HI16, PV2_RELOC_LO16 };
struct pv2_reloc { uint32_t word : 11, kind : 2, chunk : 9, hi_chunk : 9; int16_t off, hi_off; };
_Static_assert(sizeof(struct pv2_reloc) == 8, "the relocations are in a file");
_Static_assert(PV2_MAX_CHUNKS <= 256, "chunk indices are bytes");
struct pv2_chunk { uint32_t offset : 17, size : 15, first_reloc : 13, first_need : 12, align : 6, data : 1; };   /* data: written while the game runs */
_Static_assert(sizeof(struct pv2_chunk) == 8, "the chunk tables are resident");
struct pv2_symref { uint16_t chunk; uint32_t offset; };   /* chunk 0xffff: absent */
struct pv2_payload_hook { uint16_t name; struct pv2_symref ref; };
struct pv2_payload {
    const char *name; const uint8_t *bytes;   /* 0: bytes live in the payload file at file_offset */
    uint32_t file_offset;
    struct pv2_chunk *chunks; uint32_t chunk_count;
    const struct pv2_reloc *relocs;           /* 0: in the payload file at reloc_offset */
    uint32_t reloc_offset, reloc_count;
    const uint8_t *needs; uint32_t need_count;
    const struct pv2_payload_hook *hooks; uint32_t hook_count;
    struct pv2_symref config, session, disc_config, read_impl, base_impl, file_step, sector_step,
        redirect_step, redirect, load_exec, load, exec, idle_thunk, stream_config, vblank, reset_callback,
        game_gp,   /* stream: mmce_game_gp (gp for game callbacks from the VBlank worker) */
        subq_find, /* pv2_subq_find: GET_SUBQ_AT lookup (PV2_NEED_SUBQ) */
        burst_base, burst_step, /* READ_SECTORS_BURST path over the selected one (PV2_NEED_BURST) */
        burst_last, /* there instead of the selected one: with bursts and neither PV2_NEED_BASE nor PV2_NEED_REDIRECT */
        back, notes, /* return address of a module that may return, and what it needs (PV2_NEED_BACK) */
        overlay_check, /* stream: looks for a movie player in what the game loads itself (PV2_NEED_SCAN) */
        audio, /* stream: cd_stream_audio (PV2_NEED_AUDIO) */
        mdec, /* stream: cd_stream_mdec (PV2_NEED_MDEC) */
        pace, /* stream: cd_stream_pace (PV2_NEED_PACE, with PV2_NEED_MDEC) */
        sound, /* stream: cd_stream_sound (PV2_NEED_SOUND) */
        music, /* stream: cd_stream_music (PV2_NEED_MUSIC, with audio, sound and bursts) */
        skip, /* stream: cd_stream_skip (PV2_NEED_SKIP) */
        tick_call, change, /* stream: the call of pv2_irq_tick in v2_irq.S; pv2_change_tick, called there instead (PV2_NEED_CHANGE) */
        whole, /* stream: cd_read_whole (PV2_NEED_WHOLE) */
        sdk, /* struct pv2_sdk: where CdSyncCallback's variable is */
        thread_tick, invoke_call, threads, /* stream: pv2_thread_tick instead of the tick, what is PV2_THREAD_CALL behind it for the program's callbacks, pv2_threads (PV2_NEED_THREADS) */
        exec_program, /* pv2_exec_program (PV2_NEED_EXEC) */
        card_state; /* the instruction that reads the BIOS's card states (v2_idle.S) */
};
struct pv2_range { uint32_t start, end; };

/* cd_disc_config: what it tells of the disc starts at PV2_DISC_ABOUT. The table of tracks is its end and that of
 * its chunk: no room for tracks that the disc does not have. */
#define PV2_DISC_ABOUT 16u
#define PV2_DISC_TRACK_TABLE 40u
void pv2_payload_tracks(const struct pv2_payload *p, uint32_t tracks);

/* Mark the chunks reachable from the hooks for the given names, from the
 * configuration objects and from the selected read path (sector path for a
 * mounted disc, else file path). Returns the byte total of needed chunks, or
 * 0 if a name is not implemented by this payload. */
#define PV2_NEED_DISC     1   /* sector read path (mounted disc), else file path */
#define PV2_NEED_REDIRECT 2   /* module pack redirect step + table */
#define PV2_NEED_LOAD_EXEC 4  /* BIOS LoadExec replacement */
#define PV2_NEED_IDLE 8       /* VSync wait idle-poll thunk */
#define PV2_NEED_STREAM 16    /* stream variant: cd_stream_config (buffer set by the launcher) */
#define PV2_NEED_SUBQ 64      /* subchannel Q overrides on the device (image Q table) */
#define PV2_NEED_BURST 128    /* disc reads in bursts, the path above as fallback (PV2_NEED_BASE) */
#define PV2_NEED_BACK 256     /* a module that may return to the boot EXE */
#define PV2_NEED_LOAD 512     /* BIOS Load replacement */
#define PV2_NEED_SCAN 1024    /* stream: the game may load libcd's movie player in an overlay */
#define PV2_NEED_AUDIO 2048   /* stream: the disc has audio tracks */
#define PV2_NEED_CHANGE 4096  /* stream: a disc of a playlist, the lid changes it */
#define PV2_NEED_MDEC 8192    /* stream: a movie's next frame waits for the MDEC (players with one buffer) */
#define PV2_NEED_SOUND 16384  /* stream: the drive's controller plays the disc's sound (XA) */
#define PV2_NEED_MUSIC 32768  /* stream: and its audio tracks, which the MMCE makes into such sound; only with the parts it is made of (PV2_HAS_MUSIC) */
#define PV2_NEED_SKIP 65536   /* stream: a film with sound that is late leaves out frames */
#define PV2_NEED_BASE 131072  /* with bursts: the path under them, every byte acknowledged */
#define PV2_NEED_WHOLE 262144 /* stream: the program has CdRead bring whole sectors */
#define PV2_NEED_WORKER 524288 /* stream variant although a smaller one has all that is called: reads go on from the VBlank interrupt */
#define PV2_NEED_THREADS 1048576 /* stream: the program writes the kernel's current thread, perhaps in a callback */
#define PV2_NEED_EXEC 4194304 /* BIOS Exec replacement: this disc's loader unpacks programs that are on no sector */
#define PV2_NEED_PACE 2097152 /* stream, only with PV2_NEED_MDEC: the program may have a movie player of its own, frames come as from a drive */
#define PV2_THREAD_CALL 104u
#define PV2_OPTIONAL (PV2_NEED_THREADS | PV2_NEED_WHOLE | PV2_NEED_BASE | PV2_NEED_SCAN | PV2_NEED_MDEC | PV2_NEED_SOUND | PV2_NEED_SKIP)   /* left out if there is no room */
#define PV2_BURSTS_ONLY(mode) (((mode) & (PV2_NEED_BURST | PV2_NEED_BASE | PV2_NEED_REDIRECT)) == PV2_NEED_BURST)
#define PV2_HAS_MUSIC(mode) (!(~(mode) & (PV2_NEED_MUSIC | PV2_NEED_SOUND | PV2_NEED_AUDIO | PV2_NEED_BURST)))
uint32_t pv2_payload_needed(const struct pv2_payload *p, const uint16_t *names, uint32_t count,
                            int mode, uint8_t needed[PV2_MAX_CHUNKS]);

/* Places the needed chunks, largest first, plus one extra block (extra_size bytes, 4-aligned; 0 = none) into the
 * ranges, which are consumed. Ties: the lower chunk index first. home (0: none): the data chunks go into ranges
 * inside it, before everything else. Returns 0 if everything fits. */
int pv2_payload_place(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                      struct pv2_range *ranges, uint32_t range_count, const struct pv2_range *home, uint32_t extra_size,
                      uint32_t addr[PV2_MAX_CHUNKS], uint32_t *extra_addr);
/* Same constraints, with a choice between filling the smallest or largest suitable range first. */
int pv2_payload_place_fit(const struct pv2_payload *p, const uint8_t needed[PV2_MAX_CHUNKS],
                          struct pv2_range *ranges, uint32_t range_count, const struct pv2_range *home, uint32_t extra_size,
                          uint32_t addr[PV2_MAX_CHUNKS], uint32_t *extra_addr, int spread);

/* In needed[]: the chunk is something of the program itself, at addr[]. */
#define PV2_CHUNK_NOT_OURS 2u

/* Copy and relocate the needed chunks. map(ctx, a) returns where guest
 * address a is writable (identity on the PS1). Without embedded bytes,
 * fetch(fctx, offset, to, n) reads n payload-file bytes at offset, those of a chunk straight
 * into its place (0 = ok). Returns 0 or a negative code (then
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
