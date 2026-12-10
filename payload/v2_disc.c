/* SPDX-License-Identifier: MIT
 *
 * CdSearchFile wrapper (disc variant): the PoC search reads ISO directory
 * sectors into cd_disc_config.scratch. That buffer only lives for one call,
 * so it is taken from the caller's stack here instead of a 2 KiB block the
 * launcher had to reserve next to the resident. */
#include "pv2_stub.h"
#include <stdint.h>
#include "disc_services.h"
#ifdef MMCE_STREAM
#include "sdk_stream.h"

#endif

/* Stubs served by this file (pv2_stub.h). */
PV2_STUB(CdSearchFile, cd_search_file)
PV2_STUB(CdReadFile, pv2_cd_read_file)
PV2_STUB(CdGetDiskType, pv2_cd_get_disk_type)

struct cd_file *poc_cd_search_file(struct cd_file *, const char *);

/* diagnostics (magic 'PV2D' so probes can find it): calls, failures and
 * the CdRead state seen at the last failed call */
extern volatile uint32_t read_remaining;
extern volatile int read_pumping;
volatile struct { uint32_t magic, calls, fails, remaining, pumping; } pv2_search_dbg = {0x44325650u, 0, 0, 0, 0};
struct cd_file *cd_search_file(struct cd_file *out, const char *path) {
    ++pv2_search_dbg.calls;
    uint32_t saved = cd_disc_config.scratch, capacity = cd_disc_config.scratch_capacity;
#ifdef MMCE_STREAM
    /* The stream's sector buffer (the extra block placed with the resident):
     * idle during a search, which stops the stream first and holds
     * read_pumping so the VBlank worker leaves it alone; cd_stream_stop()
     * clears `available`, so nothing hands its contents out afterwards. A
     * 2 KiB buffer on the caller's stack overran My Disney Kitchen's thread
     * stack (sp 0x800f1fb8) into its thread data at 0x800f1870. */
    /* the launcher always fills it (2352 bytes) or refuses the game */
    if (!cd_stream_config.buffer) { ++pv2_search_dbg.fails; return 0; }
    cd_disc_config.scratch = (uint32_t)cd_stream_config.buffer;
    cd_disc_config.scratch_capacity = 2048u;
#else
    /* No extra block in this variant: the caller's stack (a game searching
     * from a small thread stack would overrun it; see NEXT_SESSION item 64). */
    uint32_t sector[512];
    /* the 2 MiB alias: games whose crt0 uses an 8 MiB _ramsize run their
     * stack in a mirror (Test Drive 4: sp 0x807fffxx), which the PoC's
     * buffer check (0x80000000..0x80200000) refuses */
    cd_disc_config.scratch = ((uint32_t)(uintptr_t)sector & 0x001fffffu) | 0x80000000u;
    cd_disc_config.scratch_capacity = sizeof sector;
#endif
    struct cd_file *found = poc_cd_search_file(out, path);
    cd_disc_config.scratch = saved;
    cd_disc_config.scratch_capacity = capacity;
    if (!found) { ++pv2_search_dbg.fails; pv2_search_dbg.remaining = read_remaining; pv2_search_dbg.pumping = (uint32_t)read_pumping; }
    return found;
}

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

/* CdGetDiskType: libcd reads sector 16 and compares "CD001"; the mounted
 * image is a data disc, so CdlCdromFormat. */
int pv2_cd_get_disk_type(void) { return 2; }
