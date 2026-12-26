/* CdReadFile / CdReadExec / CdReadBreak / CdReadMode of payload/v2_disc.c on
 * the host: commands and reads recorded, no drive. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define MMCE_STREAM
#include "../payload/v2_disc.c"

volatile struct cd_disc_config cd_disc_config;
volatile struct cd_stream_config cd_stream_config = {.buffer = 0x80100000u};
volatile struct mmce_config mmce_config = {.stride = 2352, .user_offset = 24};
struct cd_state cd_state;
static int stopped, cancels, steps;
void cd_stream_stop(void) { ++stopped; }
void crash_mmce_cancel_read(void) { ++cancels; }
/* Sector n holds n in every byte. Not at once: nothing yet, busy, then a part, then all; sector 9 is bad. */
int crash_mmce_read_step(unsigned slot, uint8_t fd, uint32_t offset, void *to, uint32_t length, int blocking) {
    (void)slot; (void)fd;
    assert(blocking && length == 2340 && offset % 2352u == 12u && cd_state.pumping);
    if (offset / 2352u == 9) return -5;
    switch (steps++ % 4) { case 0: return 0; case 1: return CRASH_MMCE_BUSY; case 2: memset(to, 0xee, 520); return 520; default: break; }
    memset(to, (int)(offset / 2352u), length);
    return (int)length;
}

static uint8_t header[2048], last_command;
static int position, reads, sectors_read[4], read_at[4], sync_result, search_ok = 1;
static void *destination[4];
struct cd_file *poc_cd_search_file(struct cd_file *out, const char *path) {
    if (!search_ok) return 0;
    assert(!strcmp(path, "\\GAME\\MAIN.EXE;1"));
    cd_lba_to_pos(1000, out->pos); out->size = 2048 * 11;
    return out;
}
uint8_t *cd_lba_to_pos(int lba, uint8_t *p) { memcpy(p, &lba, 4); return p; }
int cd_pos_to_lba(const uint8_t *p) { int lba; memcpy(&lba, p, 4); return lba; }
int cd_control(uint8_t command, const uint8_t *p, uint8_t *result) {
    (void)result; last_command = command; if (command == 2) position = cd_pos_to_lba(p); return 1;
}
int cd_control_f(uint8_t command, const uint8_t *p) { return cd_control(command, p, 0); }
int cd_read(int sectors, void *to, int mode) {
    assert(mode == 0x80 || mode == 0xc8);
    sectors_read[reads] = sectors; read_at[reads] = position; destination[reads] = to;
    if (!reads++ && mode == 0x80) memcpy(to, header, sizeof header);
    return 1;
}
static int drive_mode, modes;
int pv2_cd_mode(void) { return drive_mode; }
int pv2_read_mode(unsigned mode) { drive_mode = (int)(mode | 0x20u); ++modes; return 1; }
int cd_read_sync(int mode, uint8_t *result) { assert(!mode && !result); return reads == 2 ? sync_result : 0; }

int main(void) {
    for (unsigned i = 0; i < 2048; ++i) header[i] = (uint8_t)(i * 7u);
    uint32_t load = 0x80012000u; memcpy(header + 0x18, &load, 4);
    uint32_t *exec = pv2_cd_read_exec("\\game\\main.exe");
    assert(exec && reads == 2 && read_at[0] == 1000 && read_at[1] == 1001);
    assert(sectors_read[0] == 1 && sectors_read[1] >= 10);
    assert(destination[1] == (void *)(uintptr_t)load);
    uint32_t want[15]; memcpy(want, header + 16, sizeof want); want[8] = want[9] = 0;
    assert(!memcmp(exec, want, sizeof want));
    reads = 0; sync_result = -1; assert(!pv2_cd_read_exec("\\game\\main.exe"));
    reads = 0; search_ok = 0; assert(!pv2_cd_read_exec("\\game\\main.exe") && !reads);
    assert(pv2_cd_read_mode(1) == 0 && pv2_cd_read_mode(0) == 1 && pv2_cd_read_mode(0) == 0);
    /* The first search reads the directories with CdRead, which sets the drive's mode; a later one has them. */
    assert(modes == 1 && drive_mode == 0xa0);
    /* CdRead with whole sectors: they are there at once, and one ordinary read is left, of the last one's data. */
    static uint8_t whole[3 * 2340 + 4];
    for (int count = 1; count <= 3; ++count) {
        memset(whole, 0x55, sizeof whole); reads = stopped = cancels = 0; cd_state.current_lba = 4;
        assert(cd_read_whole(count, whole, 0xe8) == 1 && stopped == 1 && cancels == 1 && !cd_state.pumping);
        assert(reads == 1 && sectors_read[0] == 1 && destination[0] == whole + 2340 * (count - 1) + 12 && cd_state.current_lba == 4 + count - 1);
        for (int i = 0; i < 2340 * count; ++i) assert(whole[i] == 4 + i / 2340);
        assert(whole[2340 * count] == 0x55);
    }
    reads = 0; cd_state.current_lba = 9; assert(cd_read_whole(1, whole, 0xe8) && reads == 1 && !cd_state.pumping);
    reads = stopped = 0; cd_state.remaining = 2; assert(cd_read_whole(2, whole, 0xe8) && !stopped && sectors_read[0] == 2 && destination[0] == whole);   /* cd_read refuses it */
    reads = 0; cd_state.remaining = 0; assert(cd_read_whole(2, whole, 0xc8) && !stopped && sectors_read[0] == 2 && destination[0] == whole);
    puts("disc API tests passed");
    return 0;
}
