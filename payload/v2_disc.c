/* SPDX-License-Identifier: MIT
 *
 * CdSearchFile wrapper (disc variant): the PoC search reads ISO directory
 * sectors into cd_disc_config.scratch. That buffer only lives for one call:
 * the sector buffer of the stream, or a block that the launcher reserves next
 * to the resident if it costs nothing else. */
#include "pv2_stub.h"
#include <stdint.h>
#include "disc_services.h"
#include "hooks.h"
#include "mmce_transport.h"
#ifdef MMCE_STREAM
#include "sdk_stream.h"

#endif

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdSearchFile, cd_search_file)
PV2_STUB(CdReadFile, pv2_cd_read_file)
PV2_STUB(CdReadExec, pv2_cd_read_exec)
#ifndef MMCE_STREAM
PV2_STUB(CdReadBreak, pv2_cd_read_break)   /* else v2_stream.c */
#endif
PV2_STUB(CdReadMode, pv2_cd_read_mode)

struct cd_file *poc_cd_search_file(struct cd_file *, const char *);

/* diagnostics, builds with PV2_STATS (magic 'PV2D' so probes can find it):
 * calls, failures and the CdRead state seen at the last failed call */
#ifdef PV2_STATS
volatile struct { uint32_t magic, calls, fails, remaining, pumping; } pv2_search_dbg = {0x44325650u, 0, 0, 0, 0};
#define PV2_STAT(...) __VA_ARGS__
#else
#define PV2_STAT(...)
#endif
int pv2_cd_mode(void);
int pv2_read_mode(unsigned mode);   /* v2_sdk.c */
#ifndef MMCE_STREAM
/* The launcher found no room for a buffer in this variant: the caller's stack. The tasks of RayStorm have 1760 bytes. */
static __attribute__((noinline)) struct cd_file *search_on_stack(struct cd_file *out, const char *path) {
    uint32_t sector[512];
    /* the 2 MiB alias: games whose crt0 uses an 8 MiB _ramsize run their
     * stack in a mirror (Test Drive 4: sp 0x807fffxx), which the PoC's
     * buffer check (0x80000000..0x80200000) refuses */
    cd_disc_config.scratch = ((uint32_t)(uintptr_t)sector & 0x001fffffu) | 0x80000000u;
    cd_disc_config.scratch_capacity = sizeof sector;
    return poc_cd_search_file(out, path);
}
#endif
struct cd_file *cd_search_file(struct cd_file *out, const char *path) {
    PV2_STAT(++pv2_search_dbg.calls;)
    uint32_t saved = cd_disc_config.scratch, capacity = cd_disc_config.scratch_capacity;
    /* The library copies the entry even to address 0, which is RAM, and returns its own one: The Hive finds it there. */
    if (!out) out = (struct cd_file *)(uintptr_t)0x80000000u;
#ifdef MMCE_STREAM
    /* The stream's sector buffer (the extra block placed with the resident):
     * idle during a search, which stops the stream first and holds
     * read_pumping so the VBlank worker leaves it alone; cd_stream_stop()
     * clears `available`, so nothing hands its contents out afterwards. A
     * 2 KiB buffer on the caller's stack overran My Disney Kitchen's thread
     * stack (sp 0x800f1fb8) into its thread data at 0x800f1870. */
    /* the launcher always fills it (2352 bytes) or refuses the game */
    if (!cd_stream_config.buffer) { PV2_STAT(++pv2_search_dbg.fails;) return 0; }
    cd_disc_config.scratch = (uint32_t)cd_stream_config.buffer;
    cd_disc_config.scratch_capacity = 2048u;
    struct cd_file *found = poc_cd_search_file(out, path);
#else
    struct cd_file *found = saved ? poc_cd_search_file(out, path) : search_on_stack(out, path);
#endif
    if (!pv2_cd_mode()) pv2_read_mode(0x80);   /* the first one reads the directories with CdRead; later ones may have them */
    cd_disc_config.scratch = saved;
    cd_disc_config.scratch_capacity = capacity;
    PV2_STAT(if (!found) { ++pv2_search_dbg.fails; pv2_search_dbg.remaining = read_remaining; pv2_search_dbg.pumping = (uint32_t)read_pumping; })
    return found;
}

#ifdef MMCE_STREAM
/* CdRead in a program that has it bring whole sectors somewhere (PV2_NEED_WHOLE; the launcher lets the program's calls end
 * here then): CdlModeSize1, 2340 bytes from the header on. Film players take the first sector of a film that way for
 * the size of its pictures (Sheep Raider, Danger Girl). They come at once; what is left is the data of the last one once
 * more, as the ordinary read of a sector with all that belongs to its end. */
int cd_read_whole(int count, uint8_t *to, int mode) {
    if (mode & 0x30 && !(read_remaining | (uint32_t)read_pumping)) {
        cd_stream_stop();
        read_pumping = 1;
        crash_mmce_cancel_read();
        uint32_t offset = (uint32_t)cd_state.current_lba * mmce_config.stride + mmce_config.user_offset - 12u;
        for (;; to += 2340, offset += mmce_config.stride, ++cd_state.current_lba) {
            int n;   /* a sector that cannot be read: the read below finds out */
            do n = crash_mmce_read_step(mmce_config.slot, (uint8_t)mmce_config.fd, offset, to, 2340, 1);
            while ((unsigned)n < 2340u || n == CRASH_MMCE_BUSY);
            if (--count <= 0) break;
        }
        read_pumping = 0;
        to += 12; count = 1;
    }
    return cd_read(count, to, mode & ~0x30);
}
#endif

/* CdReadFile (Psy-Q CDREAD.OBJ), same behaviour as the 4.x library: the name
 * is upper-cased and gets ";1" unless it has a version; NULL continues
 * where the last call stopped; nbyte 0 or beyond the file means the rest of
 * the file; the read is asynchronous (CdReadSync). Like libcd it subtracts
 * the sector count from the remaining size. */
int cd_control(uint8_t command, const uint8_t *parameter, uint8_t *result);
int cd_read(int sectors, void *destination, int mode);
uint8_t *cd_lba_to_pos(int lba, uint8_t *pos);
int cd_pos_to_lba(const uint8_t *pos);
static struct cd_file read_file;
int pv2_cd_read_file(const char *file, void *destination, int nbyte) {
    if (file) {
        char name[64];
        unsigned n = 0;
        while (file[n] && n < sizeof name - 3u) {
            char c = file[n];
            name[n++] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
        }
        if (n < 2u || name[n - 2u] != ';') { name[n++] = ';'; name[n++] = '1'; }
        name[n] = 0;
        if (!cd_search_file(&read_file, name)) return 0;
    }
    if (nbyte == 0 || read_file.size < (uint32_t)nbyte) nbyte = (int)read_file.size;
    if (!cd_control(2u, read_file.pos, 0)) return 0;          /* CdlSetloc */
    int sectors = (nbyte + 2047) / 2048;
    if (!cd_read(sectors, destination, 0x80)) return 0;       /* CdlModeSpeed */
    cd_lba_to_pos(cd_pos_to_lba(read_file.pos) + sectors, read_file.pos);
    read_file.size -= (uint32_t)sectors;
    return nbyte;
}

/* CdReadExec: the header sector goes to the caller's stack (as in libcd), then
 * the program to its load address, both through CdReadFile. Returns the EXEC
 * structure (header 0x10..0x4b, stack fields cleared for Exec()), 0 on failure.
 * A program the launcher packed arrives patched: the sector redirect lies
 * below CdRead. */
int cd_read_sync(int mode, uint8_t *result);
static uint32_t read_exec[15];
uint32_t *pv2_cd_read_exec(const char *file) {
    uint32_t header[512];
    if (!pv2_cd_read_file(file, header, sizeof header) || cd_read_sync(0, 0)) return 0;
    if (!pv2_cd_read_file(0, (void *)(uintptr_t)header[6], 0) || cd_read_sync(0, 0)) return 0;
    for (unsigned i = 0; i < 15u; ++i) read_exec[i] = i == 8u || i == 9u ? 0 : header[4u + i];
    return read_exec;
}

/* CdReadBreak: every library version ends in a CdlPause issued by CdControlF
 * or CdControl, which cancels the read here; no read callback follows. CdRead
 * keeps the game's callbacks in place, so there is nothing to restore. */
#ifndef MMCE_STREAM
int cd_control_f(uint8_t command, const uint8_t *parameter);
int pv2_cd_read_break(void) { return cd_control_f(9u, 0); }
#endif

/* CdReadMode: how CdRead moves a sector (bit 0: DMA with a data callback).
 * Kept only for its return value, the previous mode. */
int pv2_cd_read_mode(int mode) {
    static int read_mode;
    int old = read_mode;
    read_mode = mode;
    return old;
}
