/* Drive commands without a stream (control_impl, payload/libcd/hooks.c, cut out by test.sh): what programs wait for. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MMCE_STREAM
#define CD_AUDIO 0x80u
static void die(const char *why) { fprintf(stderr, "commands: %s\n", why); exit(1); }
static uint8_t cd_playing;
static struct { uint8_t mode; } sdk = {0xe0};
#define SDK __typeof__(sdk) *s = &sdk
#define mode sdk.mode
static struct { uint8_t command_result[8 + 3]; int command_error, preserve_location, current_lba, completion_pending, pumping; uint32_t remaining; } state;
#define CD __typeof__(state) *cd = &state
static int streams, cancelled, played = -1, stops;
static void cd_stream_stop(void);
static int cd_stream_control(uint8_t cmd, const uint8_t *p, uint8_t *r) {
    (void)p;
    if (cmd == 8 || cmd == 9) { cd_stream_stop(); return 1; }   /* it stops itself, once: a second stop would lose the sector it keeps */
    if (cmd != 6 && cmd != 0x1b && cmd != 0x0e && cmd != 0x10 && cmd != 0x11 && cmd != 0x1a) return -1;
    memset(r, 0, 8); r[0] = cmd == 0x11 ? 1 : 0x22; ++streams;   /* GetlocP: the track */
    return 1;
}
static int cd_disc_control(uint8_t cmd, const uint8_t *p, uint8_t *r) { (void)p; (void)r; return cmd == 0x13 || cmd == 0x14 ? 1 : -1; }
enum { NO_LBA = -1000 };
static int cd_pos_to_lba(const uint8_t *p) { return p[0] > 0x99 ? NO_LBA : p[1] ? p[2] : p[2] - 150; }
static int located;
static void cd_stream_set_location(int lba) { located = lba; }
static void cd_stream_play(int track) { played = track; }
static void cd_stream_stop(void) { cd_playing = 0; ++stops; }
static void crash_mmce_cancel_read(void) { ++cancelled; }
static int pv2_cd_mode(void) { return mode; }
static int locks;
static int pv2_sdk_busy(void) { return 0; }
static void pv2_sdk_deliver(void *invoke) { (void)invoke; }
static uint32_t worker_lock(void) { ++locks; return 0; }
static void worker_unlock(uint32_t sr) { (void)sr; --locks; }
#define invalidate_completion() ((void)(cd->completion_pending = 0))
#define cd_state state
static struct { uint8_t read_mode; } cd_stream_config = {0x20};   /* CdlModeSize1 of a later library's CdRead */
static int streaming;
static int cd_stream_reading(void) { return streaming; }
#define command_status(p) ((p) ? (void)memcpy(p, cd->command_result, 8) : (void)0)
static int poc_cd_control(uint8_t cmd, const uint8_t *p, uint8_t *r);
#undef mode
#include "commands.inc"
#define mode sdk.mode
static int modes, set_to;
static int poc_cd_control(uint8_t cmd, const uint8_t *p, uint8_t *r) {
    if (cmd != 0x0e) die("CdRead: another command than Setmode");
    ++modes; set_to = p[0];
    const int accepted = control_impl(cmd, p, r);
    if (locks) die("interrupts stay off");
    return accepted;
}

int main(void) {
    uint8_t r[8], time[3] = {0, 2, 17}, bad[3] = {0xff, 0, 0}, file[2] = {3, 9};
    /* Whatever there is: no program may wait for ever until the drive takes a command. */
    for (unsigned cmd = 1; cmd < 0x20; ++cmd) {
        const uint8_t *p = cmd == 2 || cmd == 0x15 || cmd == 0x16 ? time : cmd == 0x0d ? file : 0;
        memset(r, 0x55, 8);
        if (!control_impl((uint8_t)cmd, p, r) || (r[0] & 1) != (cmd == 0x11) || state.command_error) die("command refused");
    }
    if (control_impl(2, bad, r) || r[0] != 3) die("a position that does not exist");
    if (state.current_lba != 17) die("Setloc");
    /* CdStatus has the error until the next command (bit 0), CdSync tells it once. Track 1 of a GetlocP is none (Spyro 2). */
    if (cd_sync(1, r) != 5 || cd_sync(1, r) != 2 || !(state.command_error & 1)) die("an error is told once, and stays in the status");
    if (!control_impl(0x11, 0, r) || r[0] != 1 || state.command_error & 1 || cd_sync(1, r) != 2 || r[0] != 1) die("GetlocP: the track is no error");
    if (!control_impl(2, (uint8_t[3]){0, 0, 0}, r) || r[0] == 3 || state.command_error || state.current_lba) die("a position before the first track");
    state.current_lba = 17;
    static const uint8_t want[8] = {2, 0xe0, 0, 3, 9, 0, 0, 0};
    if (!control_impl(0x0f, 0, r) || memcmp(r, want, 8)) die("Getparam");
    /* Play: from here, or from a position, as with ReadN (libcd sends Setloc first). A raw drive would take a track. */
    located = played = -1;
    if (!control_impl(3, 0, r) || played || located != -1 || r[0] != 0x82) die("Play");
    if (!control_impl(3, time, r) || played || located != 17 || r[0] != 0x82) die("Play from a position");
    if (!control_impl(0x0b, 0, r) || !(state.command_result[10] & 1) || !control_impl(0x0c, 0, r) || state.command_result[10] & 1) die("Mute, Demute");
    state.remaining = 5; cancelled = 0;
    stops = 0;
    if (!control_impl(9, 0, r) || r[0] != 2 || state.remaining || !cancelled || stops != 1) die("Pause");
    /* CdRead sets the drive's mode, with whole sectors, and CdMode tells it afterwards; once is enough. */
    static const uint8_t asked[][2] = {{0x80, 0xa0}, {0x80, 0xa0}, {0xa0, 0xa0}, {0, 0x20}, {0x80, 0xa0}};
    mode = 0;
    for (unsigned i = 0, sent = 0; i < sizeof asked / sizeof *asked; ++i) {
        sent += mode != asked[i][1];
        pv2_read_mode(asked[i][0]);
        if (mode != asked[i][1] || modes != (int)sent || set_to != mode) die("the mode of a CdRead");
    }
    if (modes != 3) die("Setmode without need");
    /* The drive's status: reading while something is read, and for the CdReadSync that sees the end of a CdRead (0x20). */
    static const struct { uint8_t streaming, left, playing, error, want; } drive[] = {
        {0, 0, 0, 0, 0x02}, {0, 3, 0, 0, 0x22}, {1, 0, 0, 0, 0x22}, {0, 0, 0x80, 0, 0x82}, {0, 0, 0, 1, 0x03}, {0, 0, 0, 0x20, 0x22}, {0, 0, 0, 0x21, 0x23}};
    for (unsigned i = 0; i < sizeof drive / sizeof *drive; ++i) {
        streaming = drive[i].streaming; state.remaining = drive[i].left; cd_playing = drive[i].playing;
        memset(r, 0x55, 8); cd_make_status(r, drive[i].error); cd_make_status(0, 0);
        uint8_t wanted[8] = {drive[i].want};
        if (memcmp(r, wanted, 8)) die("the drive's status");
    }
    puts("command tests passed");
    return 0;
}
