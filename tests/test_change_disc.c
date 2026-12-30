/* The lid and the change of the disc (pv2_change_tick, change_disc: payload/mmce_pipe.c, cut out by test.sh) against a
 * model of the console's CD controller and of a card with CHANGE_DISC (ps1-mmce-disc.md). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "starter.h"
#include "libcd/disc_services.h"

#define KEEP(x) (void)(x)
#define CD_LID 0x10u
enum { FS_POLL = 0x0d, STATUS_BUSY = 0xf0, CRASH_MMCE_BUSY = -16, BURST_NONE = 77 };
static void die(const char *why) { fprintf(stderr, "change disc: %s\n", why); exit(1); }
static struct { uint32_t slot; } mmce_config;
volatile struct cd_disc_config cd_disc_config;
static uint32_t burst_asked, pending_active, read_remaining, ticks, in_game = 1;
static int read_pumping, stream = 1;
static uint8_t cd_playing, cd[4], ctrl_select, i_mask_sio;
#define CTRL (ctrl_select ? 2u : 0u)
#define R16(a) (i_mask_sio ? 0x80u : 0u)
static unsigned bus_taken(void) { return CTRL | R16(0); }

/* ---- card: three discs ---- */
enum { DISCS = 3 };
static struct pv2_disc_record record[DISCS + 1];
static int mounted = 1, asked, busy, refusals, deaf, changes, selected, aborts, reads;
static uint8_t sent[4]; static int sent_count;
static void cd_stream_stop(void) { stream = 0; }
static void crash_mmce_cancel_read(void) { read_remaining = 0; }
static int read_pack(uint32_t offset, uint8_t *dst, uint32_t length) {
    if (offset < PV2_PACK_DISC || offset - PV2_PACK_DISC + length > sizeof record[0]) die("read outside the record");
    if (asked || pending_active) die("read while a command waits");
    memcpy(dst, (uint8_t *)&record[mounted] + (offset - PV2_PACK_DISC), length);
    ++reads;
    return 0;
}
static int begin_transaction(uint32_t slot, uint8_t command) {
    if (slot || selected) die("selection");
    if (command != 0x1b && command != FS_POLL) die("unknown command");
    selected = 1; sent[0] = command; sent_count = 1;
    return 0;
}
static int send_zeroed(uint8_t b) { if (sent_count > 2) die("too many parameters"); sent[sent_count++] = b; return 0; }
static int receive_byte(uint8_t *b) {
    if (deaf) { --deaf; return -1; }
    if (sent[0] == 0x1b) {
        if (sent_count != 3 || asked) die("CHANGE_DISC");
        if (sent[1] != 1) die("disc handle");
        if (refusals) { --refusals; *b = 9; return 0; }
        asked = sent[2]; busy = rand() % 300; *b = STATUS_BUSY;
        return 0;
    }
    if (sent_count != 2 || sent[1] || !asked) die("POLL");
    if (busy) { --busy; *b = STATUS_BUSY; return 0; }
    if (asked < 1 || asked > DISCS) die("no such disc");
    mounted = asked; asked = 0; ++changes; *b = 0;
    return 0;
}
static void close_transaction(void) { selected = 0; }
static int finish_abort(void) { if (!pending_active) die("no ABORT needed"); ++aborts; pending_active = 0; asked = 0; return 0; }
static int game_code(uint32_t epc) { return epc == 1; }
static void pv2_irq_tick(uint32_t epc) { (void)epc; ++ticks; }
static volatile uint8_t *cd_regs(uint32_t a) { if (a != 0xbf801800u) die("register"); return cd; }
#include "change_disc.inc"

/* ---- the drive: answers CdlNop in time for the next tick, with bit 4 as long as the lid is open and once more ---- */
static int lid_open, sticky, silent, waiting;
static void tick(void) {
    cd[0] = 9; cd[2] = 0;
    if (waiting) { waiting = 0; cd[3] = 3; cd[1] = (uint8_t)(2 | (lid_open || sticky ? 0x10 : 0)); sticky = lid_open; }
    const uint8_t before = cd[3];
    pv2_change_tick(in_game);
    if (cd[0] != 9) die("the program's register bank is gone");
    if (cd[1] == 1) { if (before & 7) die("a command before the answer was taken"); cd[1] = 0; if (!silent) waiting = 1; }
    if (cd[3] == 7) cd[3] = 0;                    /* acknowledged */
}
static void run(int n) { while (n--) tick(); }

int main(void) {
    for (int d = 1; d <= DISCS; ++d) {
        record[d] = (struct pv2_disc_record){.disc = 1, .next = (uint32_t)d % DISCS + 1, .bytes = 24 + 4 * 5};
        for (unsigned i = 0; i < 105; ++i) record[d].disc_config[i] = (uint32_t)d * 1000 + i;
    }
    cd_disc_config.magic = 5; cd_disc_config.subq_find = 6; cd_disc_config.track_lba[5] = 0x12345678;
    sticky = 1;                                    /* since power on */
    run(1000);
    if (changes || cd_playing || ticks != 1000) die("a lid that stays closed");
    for (int round = 1; round <= 12; ++round) {
        const int from = mounted, all = changes;
        lid_open = 1; run(20 + rand() % 400);
        if (cd_playing != CD_LID || changes != all) die("the open lid is not reported");
        stream = 1; burst_asked = 5; deaf = round % 4 == 0 ? 1 + rand() % 3 : 0; refusals = round % 5 == 0 ? 1 + rand() % 3 : 0;
        if (round == 3) in_game = 0;               /* the BIOS or the resident is interrupted: not now */
        if (round == 4) ctrl_select = 1;
        if (round == 5) i_mask_sio = 1;
        if (round == 6) read_pumping = 1;
        if (round == 7) read_remaining = 3;        /* a CdRead goes on: two seconds, then all the same */
        lid_open = 0; run(100);
        if (round >= 3 && round <= 7) {
            if (changes != all || cd_playing != CD_LID) die("changed at a bad moment");
            in_game = 1; ctrl_select = i_mask_sio = 0; read_pumping = 0;
            run(200);
        }
        if (changes != all + 1 || mounted != from % DISCS + 1 || cd_playing) die("not the next disc");
        if (stream || burst_asked != BURST_NONE || read_remaining) die("a read of the old disc goes on");
        if (memcmp((const void *)&cd_disc_config.count, record[mounted].disc_config, 44) || cd_disc_config.magic != 5 || cd_disc_config.subq_find != 6 ||
            cd_disc_config.track_lba[5] != 0x12345678) die("track table");
        run(300);
        if (changes != all + 1) die("more than one disc for one opening");
    }
    if (!aborts) die("no refusal was seen");
    /* a card that refuses for good: the old disc stays, with its table, and the lid counts as closed */
    refusals = 1000; lid_open = 1; run(50); lid_open = 0; run(100);
    if (mounted != 1 || cd_playing || lid.open) die("refused for good");
    refusals = 0;
    /* a drive that does not answer, and a lid that is never closed */
    silent = 1; run(500); silent = 0; lid_open = 1; run(5000);
    if (mounted != 1) die("changed without a closed lid");
    memset(&lid, 0, sizeof lid); cd_playing = cd[3] = 0; waiting = 0; run(5000);
    if (cd_playing || mounted != 1) die("a console that is used with an open lid");
    puts("disc change tests passed");
    return 0;
}
