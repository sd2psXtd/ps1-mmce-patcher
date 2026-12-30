/* payload/v2_stream.c (test.sh gives its registers an address here) against programs that take their
 * sectors in different ways: each sector must arrive once, whole and in order, at the drive's pace. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t gpustat, dicr, chcr4, dpcr = 0x0fffffff, dma0[8]; static uint16_t root1;
/* The channel may move a block between two reads of its registers: every second look finds one block less to go
 * than the address says (real PS1: two looks at a transfer ended 0x80 bytes apart, and it was taken for two). */
static unsigned looks, less;
static uint32_t *dma0_look(void) {
    dma0[1] += less << 16; less = dma0[2] && dma0[1] >> 16 && ++looks % 2;
    dma0[1] -= less << 16;
    return dma0;
}
static volatile void *io(uint32_t at) {
    switch (at) {
    case 0xbf801814u: return &gpustat;
    case 0xbf801080u: return dma0_look();
    case 0xbf8010f4u: return &dicr;
    case 0xbf8010f0u: return &dpcr;
    case 0xbf8010c8u: return &chcr4;
    case 0xbf801110u: return &root1;
    default: abort();
    }
}
/* No overlay with a dma_execute of its own here (st_dma_match.h). */
static uint32_t pv2_st_dma_of(uint32_t callback) { (void)callback; return 0; }
/* The drive's controller with its Sound Map, as measured (cd-sound tests, 2026-12-24): three buffers; the last byte of a sector counts only in
 * the right CPU cycle. READY comes after a sector if one is still free, else when the one that plays is over: so not after a third one. With
 * the Sound Map off the one that plays ends, and the next one starts when it is on again. */
static struct { uint8_t bank, control, coding, flags, play[3], codings[3]; unsigned in, queued, right, first, last; uint32_t at[3], lba, left, ticks; unsigned played, dry, lost, wrong, missed, steps, dry_at, late, stood, loses, tries; } chip;   /* loses: every so many is lost in the right cycle too (2 % of the real one's) */
#define WRONG (fprintf(stderr, "the controller, line %d (VBlank %u: %u in it, %u.%u lines; %u missed, %u tries; stood %u)\n", __LINE__, chip.steps, chip.queued, chip.ticks / 10, chip.ticks % 10, chip.missed, chip.tries, chip.stood), ++chip.wrong)
static uint32_t sound_after(uint32_t lba), time_after(uint32_t lba);
static uint8_t coding(void);
enum { WINDOW = 0x60000 };   /* sound sectors of audio tracks: 53.3 ms each */
static uint32_t cd_delay;   /* the bus of the controller: a movie library changes it, and bytes are lost if it is the faster one */
static uint16_t serial_control = 0x300, serial_baud = 1;   /* the port for a cable, as Wipeout leaves it: its clock is what tells the right cycle */
static void chip_byte(uint8_t value, int in_time) {
    if (cd_delay != 0x20943 || serial_baud != 0x88) WRONG;
    if (!(chip.control & 0x40)) { WRONG; return; }
    if (chip.in >= 2304) { WRONG; return; }
    if (chip.in < 4) chip.lba = chip.lba >> 8 | (uint32_t)value << 24;
    if (++chip.in < 2304) return;
    cd_delay = 0x20843;
    if (!in_time || chip.late || (chip.loses && ++chip.tries % chip.loses == 0)) { ++chip.missed; return; }
    if (chip.queued == 3) { WRONG; return; }
    if (chip.coding != coding()) WRONG;
    chip.coding = 0xff;
    if (chip.last && chip.lba != sound_after(chip.last)) ++chip.lost;
    chip.last = chip.lba; chip.at[chip.queued++] = chip.lba;
    if (chip.queued == 1) chip.ticks = 0;
    if (chip.queued < 3) chip.flags |= 0x10;
}
static void chip_put(int reg, uint8_t value) {
    switch (reg ? chip.bank * 4 + reg : 0) {
    case 0: chip.bank = value & 3; break;
    case 3: if (value & 0x20 && !(chip.control & 0x20)) chip.flags |= 0x10; if (value & 0x40) { chip.in = 0; chip.late = chip.control & 0xc0; } chip.control = value; break;
    case 5: chip_byte(value, 0); break;
    case 7: if (value & 0x20) chip.queued = 0; chip.flags &= (uint8_t)~value; break;
    case 9: chip.coding = value; break;
    default: WRONG;
    }
}
static uint8_t chip_get(int reg) { return !reg ? (uint8_t)(chip.bank | 0x18 | (chip.queued ? 4 : 0)) : chip.bank == 1 ? 0xe0 | chip.flags : 0; }
static unsigned chip_ran;   /* in this VBlank */
static unsigned region = 8391;   /* a console with one video clock only: a sector has 831.4 lines instead of 839.1 (launcher: measure_lines) */
static void chip_run(unsigned time) {   /* tenths of a line. A sector plays as long as the drive needs to the next one */
    chip_ran += time;
    if (!chip.queued) return;
    const unsigned normal = chip.at[0] >= WINDOW ? 8391 : 1049 * time_after(chip.at[0]), length = normal * region / 8391;
    if ((chip.ticks += time) < length) return;
    if (!(chip.control & 0x20)) { chip.ticks = length; ++chip.stood; return; }
    chip.ticks -= length; ++chip.played; --chip.queued; chip.at[0] = chip.at[1]; chip.at[1] = chip.at[2];
    if (chip.queued == 2) chip.flags |= 0x10;   /* only if there was none free */
    if (!chip.queued) { chip.flags |= 0x18; ++chip.dry; chip.dry_at = chip.steps; }
}
static void chip_time(void) {   /* the rest of a VBlank */
    ++chip.steps;
    while (chip_ran < 2630) chip_run(2630 - chip_ran < 500 ? 2630 - chip_ran : 500);
    chip_ran = 0;
}
#define CD_PUT(reg, value) chip_put(reg, (uint8_t)(value))
#define CD_GET(reg) chip_get(reg)
#define CD_PUT_AT(parity, value) (chip.in == 2303 ? chip_byte((uint8_t)(value), (parity) == chip.right) : chip_byte((uint8_t)(value), 0))
int pv2_drv_init_volume(void) { return 0; }
const volatile int *idle_vcount;
static int vcount, owed;   /* every VBlank, after our tick; sometimes only after the next one's */
static unsigned line_clock = 1;
unsigned pv2_line_clock(void) { return line_clock; }
static void copying(void);
#define COPYING copying();
static int in_interrupt;
#define IN_INTERRUPT in_interrupt
#define CHANNELS (&dpcr)
#define CD_DELAY cd_delay
#define SERIAL_CONTROL serial_control
#define SERIAL_BAUD serial_baud
int cd_mix(const uint8_t *volumes) { assert(volumes[0] == 0x80); return 1; }
#include "stream_host.c"

volatile struct mmce_config mmce_config = {0x45434d4d, 0, 3, 2352, 24};
struct cd_state cd_state;
int cd_stream_reading(void);
void cd_make_status(uint8_t *to, int error) {
    for (unsigned i = 0; to && i < 8; ++i) to[i] = 0;
    if (to) to[0] = (uint8_t)(error ? 3 : (cd_stream_reading() ? 0x22 : 2) | cd_playing);
}
void cd_copy_reply(uint8_t *to, const uint8_t *from) { if (to) memcpy(to, from, 8); }
volatile struct pv2_irq pv2_irq;
volatile uint8_t pv2_in_step;
int (*volatile pv2_burst_base)(unsigned, uint8_t, uint32_t, void *, uint32_t, int);
static int base(unsigned a, uint8_t b, uint32_t c, void *d, uint32_t e, int f) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return -1; }

/* Sectors of XA sound, as a movie or a scene has them: 0 none, 1 all, n every nth, and some where the pattern breaks. */
static unsigned sound;
static int even;   /* a sound that plays: as many sectors as it takes */
static unsigned songs;                                                  /* the others are sound too, of other channels (music, eight pieces in a file); 2: at single speed */
static uint32_t song_ends = ~0u;                                        /* from there on data in the place of our channel's sound: how a program sees the end */
static uint8_t coding(void) { const unsigned every = songs == 2 ? 2 * sound : sound; return !every ? 0x01 : every == 4 ? 0x11 : every == 8 ? 0x01 : every == 16 ? 0x00 : 0x04; }   /* 8 bits; both channels; one; and half the rate */
static int is_sound(uint32_t lba) { return lba >= WINDOW ? 1 : even ? lba % sound == 1 : sound && (sound == 1 || lba % (lba / 256 % 3 == 2 ? sound * 2 : sound) == lba / 512 % sound); }
static uint32_t sound_after(uint32_t lba) { do ++lba; while (!is_sound(lba)); return lba; }
static uint32_t time_after(uint32_t lba) { return (sound_after(lba) - lba) << (songs == 2); }
static uint32_t film, frames;   /* its first sector, if the sectors are a movie's: ten for a frame, or nine and sound (every eighth) for so many */
static uint32_t size_of(uint32_t frame) { return frame > 70 && frame <= 100 ? 1 : 9; }
static int empties;              /* a frame does not fill its place: empty sectors to the next one (Need for Speed III) */
static uint32_t sectors_of(uint32_t frame) { const uint32_t size = size_of(frame); return size == 1 || !empties ? size : frame > 120 && frame <= 124 ? 4 : 8; }
static uint8_t made(uint32_t lba, uint32_t at) {
    static const uint8_t sub[4] = {0, 0, 8, 0};
    const uint32_t number = (lba - film) / 10 + 1, picture = lba - film - (lba - film + 6) / 8;
    if (frames && at >= 24 && at < 36 && !is_sound(lba) && lba >= film) {
        uint32_t in = picture, n = 0;                                  /* some black ones take a single sector */
        while (n < frames && in >= size_of(n + 1)) in -= size_of(++n);
        if (n++ < frames) return in >= sectors_of(n) ? 0 : (uint8_t[12]){0x60, 1, 1, 0x80, (uint8_t)in, 0, (uint8_t)sectors_of(n), 0, (uint8_t)n, (uint8_t)(n >> 8)}[at - 24];
    }
    if (film && !frames && at >= 24 && at < 36) return (uint8_t[12]){0x60, 1, 1, 0x80, (uint8_t)(lba % 10), 0, 10, 0, (uint8_t)number, (uint8_t)(number >> 8)}[at - 24];
    if (at < 12) return at && at < 11 ? 255 : 0;
    if (at < 16) return at == 15 ? 2 : (uint8_t)(lba >> 8 * (at - 12));
    if (at < 24 && songs) return (uint8_t[4]){0, (uint8_t)(lba % sound), lba >= song_ends && lba % sound == 1 ? 0x08 : 0x64, coding()}[at % 4];
    if (at < 24) return at % 4 == 2 && is_sound(lba) ? 0x64 : at % 4 == 3 && is_sound(lba) ? coding() : sub[at & 3];
    if (at < 28 && is_sound(lba)) return (uint8_t)(lba >> 8 * (at - 24));
    return (uint8_t)(lba * 7u + at);
}
static uint8_t raw(uint32_t lba, uint32_t at) {   /* a sector is read in many pieces */
    static struct { uint32_t lba, film, frames; unsigned sound; int even, empties; unsigned songs; uint32_t song_ends; } is = {~0u, 0, 0, 0, 0, 0, 0, 0}; static uint8_t bytes[2352];
    if (is.lba != lba || is.film != film || is.frames != frames || is.sound != sound || is.even != even || is.empties != empties || is.songs != songs || is.song_ends != song_ends) {
        is.lba = lba; is.film = film; is.frames = frames; is.sound = sound; is.even = even; is.empties = empties; is.songs = songs; is.song_ends = song_ends;
        for (uint32_t i = 0; i < 2352; ++i) bytes[i] = made(lba, i);
    }
    return bytes[at];
}
static unsigned cancels, moved, most = 4096;
static uint32_t refused = ~0u;   /* no sector from here on */
int crash_mmce_read_step(unsigned slot, uint8_t fd, uint32_t at, void *to, uint32_t bytes, int wait) {
    (void)slot; (void)fd; (void)wait;
    if (at / 2352 >= refused) return -1;
    if (bytes > most) bytes = most;
    for (uint32_t i = 0; i < bytes; ++i) ((uint8_t *)to)[i] = raw((at + i) / 2352, (at + i) % 2352);
    moved += bytes;
    return (int)bytes;
}
void crash_mmce_cancel_read(void) { ++cancels; }
void pv2_sdk_deliver(void (*invoke)(void (*)(int, uint8_t *), int, uint8_t *)) { (void)invoke; }
void worker_invoke_callback(cd_stream_callback_t f, int event, uint8_t *result) { f(event, result); }
uint8_t *cd_lba_to_pos(int lba, uint8_t *p) { for (unsigned i = 0; i < 3; ++i) p[i] = (uint8_t)(lba >> 8 * i); return p; }
int cd_pos_to_lba(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16; }
/* Tracks 2 and 3 are audio. A GetlocP: BCD track, index, time in the track, time on the disc. */
volatile struct cd_disc_config cd_disc_config = {.count = 3, .lead_out = 11000, .data_sectors = 10000, .track_lba = {0, 10000, 10500}};
static uint8_t bcd(int n) { return (uint8_t)(n / 10 * 16 + n % 10); }
int cd_disc_location(int lba, uint8_t r[8]) {
    if (lba >= (int)cd_disc_config.lead_out) return 0;
    int track = lba < 10000 ? 0 : lba < 10500 ? 1 : 2, in = lba - (int)cd_disc_config.track_lba[track];
    r[0] = bcd(track + 1); r[1] = 1; r[2] = bcd(in / 4500); r[3] = bcd(in / 75 % 60); r[4] = bcd(in % 75);
    lba += 150; r[5] = bcd(lba / 4500); r[6] = bcd(lba / 75 % 60); r[7] = bcd(lba % 75);
    return 1;
}
volatile uint8_t cd_playing;
static int cd_mode; int pv2_cd_mode(void) { return cd_mode; }
const int *pv2_play_list;
int pv2_play_next(void) { if (!*++pv2_play_list) pv2_play_list = 0; return pv2_play_list ? *pv2_play_list : 0; }
int cd_disc_id(uint8_t result[8]) { (void)result; return 0; }
int cd_control(uint8_t command, const uint8_t *p, uint8_t *result) { return cd_stream_control(command, p, result); }

/* ---- programs ---- */
static uint32_t header[3], data[512];
static unsigned wanted, taken, restarts, sound_busy, waited;
static void seek(int lba) {
    uint8_t p[4]; cd_lba_to_pos(lba, p);
    assert(cd_stream_control(6, p, 0) == 1);
}
static void check(uint32_t lba) { for (unsigned i = 0; i < 2048; ++i) assert(((uint8_t *)data)[i] == raw(lba, 24 + i)); }

/* Header first; its completion fetches the data; that one's completion counts the sector (Army Men 3D). */
static void on_header(void);
static void on_data(void) { check(wanted); ++wanted; ++taken; cd_data_callback(0); }
static void on_header(void) {
    if (cd_pos_to_lba((uint8_t *)header) == (int)wanted) { cd_data_callback(on_data); assert(cd_get_sector(data, 512)); }
    else { ++restarts; cd_data_callback(0); seek((int)wanted); }
}
static void two_parts(int event, uint8_t *result) {
    (void)result; assert(event == 1);
    cd_data_callback(on_header); assert(cd_get_sector(header, 3));
}
/* Everything in the ready callback, then to sound RAM; the next call waits for the end of that. */
static void to_sound(int event, uint8_t *result) {
    (void)result; assert(event == 1);
    if (sound_busy) ++waited;
    assert(cd_get_sector(header, 3) && cd_get_sector(data, 512)); check(wanted); assert(cd_pos_to_lba((uint8_t *)header) == (int)wanted);
    ++wanted; ++taken; sound_busy = 1; chcr4 = 1u << 24;
}

/* The ready callback fetches, the data callback counts: a sector never counts in a read the program started after
 * it had fetched it (Croc). */
static unsigned fetched;
static void on_counted(void) { check(wanted); ++wanted; ++taken; }
static void counted(int event, uint8_t *result) {
    (void)result; assert(event == 1 && fetched == taken);
    ++fetched; assert(cd_get_sector(header, 3) && cd_get_sector(data, 512));
}
static void takes(int event, uint8_t *result) {
    (void)result; assert(event == 1 && cd_get_sector(header, 3) && cd_get_sector(data, 512)); check(wanted); ++wanted; ++taken;
}
static void takes_again(int event, uint8_t *result) { takes(event, result); (void)cd_ready_callback(takes_again); }
/* The sector behind the file is refused: no error while the program may still pause. */
static unsigned errors;
static void to_end(int event, uint8_t *result) {
    (void)result;
    if (event == 5) { ++errors; return; }
    assert(cd_get_sector(header, 3) && cd_get_sector(data, 512)); check(wanted); ++wanted; ++taken;
}

/* A movie player: a frame is unpacked in some VBlanks to one of its buffers, and the MDEC takes it in while the next
 * one comes. With one buffer (Syphon Filter 2) nothing may be unpacked before the MDEC is done. The ring has room for
 * some frames. */
enum { MDEC_BUSY = 1 << 24 };
static unsigned buffers, rate, unpack, ring, unpacking, unpacked, frame, beside;   /* rate: blocks a VBlank, 0: such an input never ends, SWIFT: no VBlank sees it */
enum { SWIFT = 1000, HALF };   /* HALF: every other one is seen (Street Sk8er) */
static int deep, later;   /* a film in 24 bits: no sector while the MDEC puts out, but in the interrupt after the slice (StCdIntrFlag) */
static void player(int event, uint8_t *result) {
    (void)result; assert(event == 1);
    if (deep && rate && dma0[2]) { later = 1; return; }
    assert(cd_get_sector(header, 3) && cd_get_sector(data, 512)); check(wanted); ++wanted; ++taken;
    if (wanted % 10 == 0) ++ring;
}
static void movie(void) {
    dma0[1] += less << 16; less = 0;
    if (dma0[2] && rate) {
        const uint32_t blocks = dma0[1] >> 16, at_once = rate == HALF ? 22 : rate, some = at_once < blocks ? at_once : blocks;
        dma0[0] += some * 128; dma0[1] -= some << 16;
        if (later) {
            later = 0;
            const uint32_t control = dma0[2];
            const int event = cd_ready(1, 0);   /* 5: not yet, the MDEC still reads */
            dma0[2] = 0;
            if (event == 1) player(1, 0);
            dma0[2] = control;
        }
        if (some == blocks) dma0[2] = 0;
    }
    if (unpacking && !--unpacking) unpacked = 1;
    if (unpacked && (!dma0[2] || !rate)) {
        unpacked = 0; ++frame;
        dma0[0] = 0x80100000u + frame % buffers * 0x10000u; dma0[1] = (40u + frame / 3 * 7 % 9) << 16 | 32u; dma0[2] = MDEC_BUSY;
        if (rate == SWIFT || (rate == HALF && frame % 2)) { dma0[0] += (dma0[1] >> 16) * 128u; dma0[1] = 32; dma0[2] = 0; }
    }
    if (!unpacking && !unpacked && ring) {   /* the next one, at once */
        --ring; unpacking = unpack;
        if (dma0[2] && rate) { ++beside; assert(buffers > 1); }
    }
}

/* One VBlank: the tick with some steps, then the program, whose interrupts are served. */
static unsigned helps, helped;                                         /* steps in the VBlank itself when the sound asks for them (pv2_irq_tick) */
static void vblank(unsigned steps, unsigned bytes) {
    const uint16_t line = root1 = (uint16_t)(root1 + 263);
    chip_ran = 0;
    pv2_in_step = 0;
    if (sound_busy) { sound_busy = 0; chcr4 = 0; dicr = 0; }
    const int late = cd_stream_vblank(1);
    if (cd_stream_extra_lines() & 4u) assert((late & 0x84) == 4);   /* a film is read late, with four rounds, also right after its sound */
    pv2_in_step = 1;
    if (late & 2 && helps) { ++helped; for (unsigned i = 0; i < helps; ++i) if (cd_stream_busy()) cd_stream_tick(4096); }
    for (unsigned i = 0; i < steps; ++i) {
        if (cd_stream_busy()) cd_stream_tick(bytes);
        root1 = (uint16_t)(line + 200u * (i + 1) / steps); chip_run(2000 / steps);
        if (chcr4 && i & 1) { chcr4 = 0; dicr = 1u << 28; }   /* over, its interrupt has to wait */
    }
    root1 = line;
    if (owed) vcount += 2, owed = 0;
    else if (vcount % 5 == 3) owed = 1;
    else ++vcount;
    pv2_in_step = 0;
}
/* The program does not let the interrupt through: its loop gives the card some steps, and libetc counts this one and the next as one. */
static void no_vblank(unsigned steps, unsigned bytes) {
    const uint16_t line = root1 = (uint16_t)(root1 + 263);
    chip_ran = 0;
    for (unsigned i = 0; i < steps; ++i) {
        if (cd_stream_busy()) cd_stream_tick(bytes);
        root1 = (uint16_t)(line + 200u * (i + 1) / steps); chip_run(2000 / steps);
    }
    root1 = line;
}
static unsigned broken;
int cd_control_f(uint8_t command, const uint8_t *parameter) { assert(!parameter); broken = command; return 1; }
static void start(cd_stream_callback_t callback, unsigned lba) {
    static uint32_t buffer[2340 / 4], never;
    cd_stream_config.buffer = (uintptr_t)buffer; cd_stream_config.capacity = sizeof buffer; cd_stream_config.ds_reading = (uintptr_t)&never;
    cd_stream_config.audio = (uintptr_t)cd_stream_audio;
    cd_stream_config.mdec = (uintptr_t)cd_stream_mdec; cd_stream_config.pace = (uintptr_t)cd_stream_pace;
    cd_stream_reset(); cd_ready_callback(callback);
    uint8_t mode = 0xa0; assert(cd_stream_control(0x0e, &mode, 0) == 1);
    stream_state.credit = 0;                /* the disc turns (first_sector) */
    wanted = lba; taken = restarts = waited = 0; seek((int)lba);
}
/* A read that was only started, with a callback for its completion: the program looks once a picture (Beast Wars Transmetals). */
static void begun_only(unsigned bytes) {
    start(two_parts, 1000); vblank(24, bytes); cd_stream_control(9, 0, 0);
    wanted = 2000; taken = 0; cd_stream_late(); seek(2000);
    vblank(24, bytes); assert(!taken);
    for (unsigned v = 0; v < 6; ++v) vblank(24, bytes);
    assert(taken);
    cd_stream_late(); assert(cd_stream_control(6, 0, 0) == 1);   /* this one begins nothing (Strider) */
    const unsigned had = taken;
    for (unsigned v = 0; v < 2; ++v) vblank(24, bytes);
    assert(taken > had);
}
/* After CdInit a drive needs a quarter of a second to its first sector: Novastorm still uses the buffer until then. */
static void first_sector(unsigned bytes) {
    start(two_parts, 1000); stream_state.credit = 0; cd_stream_reset(); cd_ready_callback(two_parts);
    uint8_t mode = 0xa0; assert(cd_stream_control(0x0e, &mode, 0) == 1);
    seek(1000);
    for (unsigned v = 0; v < 12; ++v) vblank(24, bytes);
    assert(!taken);
    for (unsigned v = 0; v < 8; ++v) vblank(24, bytes);
    assert(taken && taken < 20);
}

/* CD audio: what the drive tells while it plays. */
static unsigned reports, ends, last_time;
static void heard(int event, uint8_t *result) {
    if (event == 4) { ++ends; assert(result[0] == 2 && !cd_playing); return; }
    assert(event == 1 && result[0] == 0x82);
    const unsigned time = result[5] >> 4;
    assert(result[4] & 0x80 ? time & 1u || time <= 7u : !(time & 1u));
    assert(time != last_time || !reports);
    last_time = time; ++reports;
}
static void play(int mode, int track, unsigned vblanks) {
    cd_mode = mode; assert(cd_stream_control(0x0e, &(uint8_t){(uint8_t)mode}, 0) == 1);
    reports = ends = 0; cd_stream_play(track);
    for (unsigned v = 0; v < vblanks; ++v) vblank(4, 512);
}
static void audio(void) {
    static const int list[] = {2, 3, 0};
    uint8_t r[8];
    start(heard, 100);
    play(0x01, 2, 100); assert(cd_playing && !reports && !ends);       /* nothing asked for */
    assert(cd_stream_control(0x11, 0, r) == 1 && r[0] == 2 && r[3] == 1);
    play(0x05, 2, 240); assert(reports >= 30 && reports <= 32 && !ends);
    assert(cd_stream_control(0x0e, &(uint8_t){5}, 0) == 1 && cd_playing);   /* a drive plays on */
    for (unsigned v = 0; v < 400; ++v) vblank(4, 512);
    assert(ends == 0 && cd_playing && cd_stream_control(0x11, 0, r) == 1 && r[0] == 3);
    for (unsigned v = 0; v < 400; ++v) vblank(4, 512);
    assert(ends == 1 && !cd_playing);                                  /* the end of the disc */
    assert(cd_stream_control(0x11, 0, r) == 1 && r[0] == 3);
    play(0x07, 2, 399); assert(reports > 45 && !ends && cd_playing);
    play(0x07, 2, 402); assert(ends == 1 && !cd_playing);              /* the end of the track */
    /* CdReadBreak: our own variable stays as it is; the program's gets back what a film replaced, unless it was taken out. */
    const uintptr_t own_slot = cd_stream_config.ready_slot;
    static cd_stream_callback_t its_slot;
    cd_ready_callback(heard); broken = 0; assert(cd_read_break() == 1 && broken == 9 && get_ready() == heard);
    cd_stream_config.ready_slot = (uintptr_t)&its_slot; its_slot = heard;
    assert(cd_ready_callback(heard) == heard && its_slot == heard);
    assert(cd_read_break() == 1 && its_slot == heard);
    cd_ready_callback(heard); cd_ready_callback(0); assert(cd_read_break() == 1 && !its_slot);
    cd_stream_config.ready_slot = own_slot;
    cd_ready_callback(0);                                              /* no callback: CdReady */
    play(0x05, 3, 30);
    assert(cd_ready(1, r) == 1 && r[0] == 0x82 && r[1] == 3 && r[2] == 1 && cd_ready(1, r) == 0);
    play(0x05, 3, 30); assert(cd_stream_control(9, 0, r) == 1 && r[0] == 2 && !cd_playing && cd_ready(1, r) == 0);
    pv2_play_list = list;                                              /* CdPlay */
    play(0x05, 2, 402); assert(cd_playing && cd_stream_control(0x11, 0, r) == 1 && r[0] == 3 && cd_ready(1, r) == 0);
    for (unsigned v = 0; v < 402; ++v) vblank(4, 512);
    assert(!cd_playing && !pv2_play_list);
    play(0x05, 3, 30); start(counted, 3000); cd_data_callback(on_counted); fetched = 0;   /* a read ends it */
    for (unsigned v = 0; v < 60; ++v) { vblank(24, 2048); assert(!cd_playing); }
    assert(taken > 20);
}
/* A VBlank in the middle of CdGetSector: what is being copied must stand till the end. */
static unsigned in_copy, copy_bytes;
static void copying(void) { if (in_copy && !--in_copy) vblank(4, copy_bytes); }
static unsigned told; static void tells(int event, uint8_t *result) { (void)result; assert(event == 1); ++told; }
static void fetch(unsigned v) {
    assert(cd_get_sector(header, 3));
    in_copy = v % 3 ? 0 : 1 + v % 100; assert(cd_get_sector(data, 512)); in_copy = 0;
    assert(cd_pos_to_lba((uint8_t *)header) == (int)wanted); check(wanted); ++wanted; ++taken;
}
static void in_front(unsigned bytes) {
    copy_bytes = bytes;
    start(0, 9000);         /* ReadS again for each sector: a drive that reads goes on, and nothing is lost (Strider) */
    for (unsigned v = 0; v < 900 && taken < 300; ++v) {
        assert(cd_stream_control(0x1b, 0, 0) == 1);
        for (unsigned i = 0; i < 40 && cd_ready(1, 0) != 1; ++i) vblank(12, bytes);
        fetch(v);
        if (v % 4 == 1) vblank(12, bytes);                       /* the next one is there before it is asked for */
        if (v % 8 == 5) assert(cd_stream_control(0x0e, &(uint8_t){0xa0}, 0) == 1);
    }
    assert(taken == 300);
    start(tells, 9000); told = 0;                                /* the callback only tells, the program fetches */
    for (unsigned v = 0; v < 600; ++v) { vblank(12, bytes); if (told) { told = 0; fetch(v); } }
    assert(taken > 200);
}
/* The callback takes the data, the program polls CdReady in its wait loop (Men in Black - Crashdown), and a VBlank comes while a sector is
 * about to be told (cd_overlay_check): it neither tells it again nor reads the next one over it. */
static unsigned look_bytes;
static void before_it(uint32_t callback) { (void)callback; const unsigned bytes = look_bytes; look_bytes = 0; if (bytes) vblank(4, bytes); }
static void polled(unsigned bytes) {
    start(takes, 9000);
    cd_stream_config.overlay_check = (uintptr_t)before_it;
    for (unsigned v = 0; v < 600; ++v) {
        vblank(4, bytes);
        for (unsigned i = 0; i < 8; ++i) { (void)cd_ready(1, 0); look_bytes = bytes; cd_stream_tick(bytes); look_bytes = 0; }
    }
    cd_stream_config.overlay_check = 0;
    assert(taken > 300);
}
/* The same with the ticks of mmce_pipe.c irq_work: the callback runs first in a VBlank, or after four rounds of quiet time (12 lines
 * each) in which the program could clear its flag, then the program has one to take the sector. A tick ends after 215 lines. */
static void flagged(void) {
    unsigned now = 0, last = 0, close = ~0u;
    start(tells, 9000); told = 0;
    for (unsigned v = 0; v < 600; ++v) {
        unsigned line = 0, empty = 0;
        root1 = (uint16_t)(root1 + 263); ++vcount;
        (void)cd_stream_vblank(1);
        while (empty < 3 && line < 215) {
            const unsigned rounds = cd_stream_told(), before = moved;
            if (rounds) {
                assert(rounds == 1 || rounds == 9);
                line += rounds == 9 ? 48 : 12;
                if (!told) continue;
                if (taken && now + line - last < close) close = now + line - last;
                last = now + line; told = 0; fetch(taken * 3);
                continue;
            }
            pv2_in_step = 1; cd_stream_tick(12288); pv2_in_step = 0;
            line += (moved - before) / 50; empty += moved == before;
        }
        now += 263;
    }
    assert(taken >= 1200 && taken <= 1505 && close >= 60);   /* 3.8 ms, more than any program needs from the flag to the next look at it */
}
/* Sound between the sectors: the program never gets it, and its first piece is all that is read of it. */
static int with_header;
static void between(int event, uint8_t *result) {
    (void)result; assert(event == 1);
    while (is_sound(wanted)) ++wanted;
    if (with_header) assert(cd_get_sector(header, 3) && cd_pos_to_lba((uint8_t *)header) == (int)wanted);
    chip_put(0, 0); chip_put(3, 0); chip_put(3, 0x80);   /* as StCdInterrupt does */
    assert(cd_get_sector(data, 512)); check(wanted);
    ++wanted; ++taken;
}
static void xa(unsigned bytes) {
    for (sound = 1; sound <= 32; sound *= 2) for (with_header = 0; with_header < 2; ++with_header) {
        uint8_t r[8], mode = with_header ? 0xe0 : 0xc0;
        start(between, 2000); assert(cd_stream_control(0x0e, &mode, 0) == 1);
        seek(2000); moved = 0;
        for (unsigned v = 0; v < 600; ++v) vblank(24, bytes);
        assert(sound == 1 ? !taken && cd_stream_control(0x11, 0, r) == 1 : taken > 200);
        if (!pv2_burst_base || bytes < 4096) continue;
        const unsigned read = sound == 1 ? moved / 412u : wanted - 2000, heard = read - taken;
        if (getenv("FILM") || read <= 1450 || read > 1515) fprintf(stderr, "sound %u: %u read, %u sound, %u bytes\n", sound, read, heard, moved);
        assert(read > 1450 && read <= 1515);   /* and what the start may have saved up */
        assert(moved < taken * 2340u + heard * 412u + (sound == 1 ? 4096u : read / 256u * 8192u));
    }
    sound = 0;
}
/* The same, and the sound plays: whole, in order, without a break; and it sets the pace. */
static void sounding(unsigned bytes) {
    even = 1;
    for (sound = 4; sound <= 32; sound *= 2) for (with_header = 0; with_header < 2; ++with_header) for (unsigned other = 0; other < 5; ++other) {   /* no filter; another channel; this one; no clock; one that the program sets to 0 */
        uint8_t mode = with_header ? 0xe0 : 0xc0;
        cd_stream_config.sound = (uintptr_t)(sound & 8 ? (void *)cd_stream_music : (void *)cd_stream_sound);
        cd_mode = other == 1 || other == 2 ? 8 : 0; cd_state.command_result[8] = 0; cd_state.command_result[9] = other == 1;   /* 1: another channel */
        start(between, 2000); assert(cd_stream_control(0x0e, &mode, 0) == 1);
        memset(&chip, 0, sizeof chip); line_clock = other != 3;
        seek(2000); moved = 0;
        for (unsigned v = 0; v < 600; ++v) { if (v % 97 == 0) chip.right ^= 1u; if (other == 4 && v % 3) root1 = (uint16_t)(v % 3 * 9 - 263); if (other == 3) root1 = (uint16_t)(root1 * 7919u + v); vblank(24, bytes); chip_time(); }
        const unsigned read = wanted - 2000, heard = read - taken;
        const int plays = pv2_burst_base && other != 1;
        if (getenv("FILM")) fprintf(stderr, "sound %u, %u bytes, header %d, filter %u: %u read, %u sound; %u played, %u dry (last %u), %u lost, %u missed\n", sound, bytes, with_header, other, read, heard, chip.played, chip.dry, chip.dry_at, chip.lost, chip.missed);
        assert(!chip.lost && !chip.wrong && (plays || !pv2_burst_base || !chip.played));
        if (!plays || bytes < 4096) continue;
        assert(read > 1430 && read <= 1530 && chip.dry <= 3 && (chip.dry_at < 60 || other == 3) && chip.missed < 32 && chip.played + 4 >= heard);
        const unsigned gaps = chip.dry;   /* a pause: what is there plays on */
        assert(cd_stream_control(9, 0, 0) == 1);
        for (unsigned v = 0; v < 60; ++v) { vblank(24, bytes); chip_time(); }
        assert(chip.dry == gaps + 1 && !chip.queued);
        chip.last = 0; seek(2500); wanted = 2500;      /* and again */
        for (unsigned v = 0; v < 120; ++v) { vblank(24, bytes); chip_time(); }
        assert(chip.dry <= gaps + 4 && !chip.lost && !chip.wrong && chip.played > heard + 40 / (sound / 4));
    }
    sound = even = 0; cd_stream_config.sound = 0; cd_mode = 0; line_clock = 1;
}
/* Music: every sector is sound, one of so many is of our channel. A game is busy, few steps are left. */
static unsigned told;
static int where(void) {                                               /* GetlocL: programs watch it for the end */
    uint8_t p[8]; assert(cd_stream_control(0x10, 0, p) == 1);
    const int lba = cd_pos_to_lba(p);
    assert(p[5] == (unsigned)lba % sound || p[5] == ((const uint8_t *)cd_stream_config.buffer)[5]);
    return lba;
}
static void no_data(int event, uint8_t *result) {
    (void)event; (void)result;
    if (!told++) assert(where() == (int)song_ends);
}
static void song(void) {
    even = 1; told = 0; cd_stream_config.sound = (uintptr_t)cd_stream_sound; cd_state.command_result[8] = 0; cd_state.command_result[9] = 1;
    for (songs = 1; songs <= 2; ++songs) for (sound = 4; sound <= (songs == 2 ? 16 : 32); sound *= 2) for (unsigned steps = 2; steps <= 12; steps += 5) {
        const uint8_t mode = songs == 2 ? 0x48 : 0xc8;
        cd_mode = mode; start(no_data, 2000); assert(cd_stream_control(0x0e, &mode, 0) == 1);
        memset(&chip, 0, sizeof chip); seek(2000); moved = 0;
        for (int v = 0, at = 0, now; v < 600; ++v) {
            vblank(steps, 4096); chip_time();
            if (v > 20) { now = where(); assert(now >= at && now <= 2000 + (v + 1) * 5 / (int)(2 * songs) + 3 * (int)sound); at = now; }
        }
        const unsigned wants = 1500 / songs / sound;
        if (getenv("FILM")) fprintf(stderr, "music: one of %u, %u steps, speed %u: %u played of %u, %u dry (last %u), %u bytes a sector\n", sound, steps, 3 - songs, chip.played, wants, chip.dry, chip.dry_at, moved / chip.played);
        assert(!told && !chip.lost && !chip.wrong);
        if (sound == 4 && steps == 2) continue;                 /* too much */
        assert(chip.played + 5 >= wants && chip.played <= wants + 1 && chip.dry <= 2 && chip.dry_at < 60 && moved / chip.played < 2340 + 3 * 412);
        chip.last = 0; seek(2300); moved = 0;                   /* another place: from there */
        for (unsigned v = 0; v < 30; ++v) { vblank(steps, 4096); chip_time(); }
        assert(!chip.lost && !chip.wrong && chip.last >= 2300 && !told);
        song_ends = 2300 + 200 - 2500 % sound + 1;              /* the end, and nothing else, is told */
        for (unsigned v = 0; v < 200 && !told; ++v) { vblank(steps, 4096); chip_time(); }
        assert(told); told = 0; song_ends = ~0u; chip.last = 0;
        assert(cd_stream_control(9, 0, 0) == 1);
    }
    /* A game that waits in VSync only for one small step: that is not enough, the VBlank has to help, but only then (X-Men vs. Street Fighter). */
    for (songs = 1; songs <= 2; ++songs) for (sound = 4; sound <= 16; sound *= 2) for (unsigned rich = 0; rich < 4; ++rich) {   /* 2, 3: the controller loses one of nine */
        const uint8_t mode = songs == 2 ? 0x48 : 0xc8;
        if (songs == 1 && sound == 4) continue;
        cd_mode = mode; start(no_data, 2000); assert(cd_stream_control(0x0e, &mode, 0) == 1);
        memset(&chip, 0, sizeof chip); chip.loses = rich & 2 ? 9 : 0; seek(2000); helps = 6; helped = 0;
        for (unsigned v = 0; v < 600; ++v) {
            const int blocked = rich & 2 && v % 5 < 2;                  /* in the BIOS, or a pad has the bus */
            helps = blocked ? 0 : 6; vblank(blocked ? 0 : rich & 1 ? 8 : 1, rich & 1 ? 4096 : 512); chip_time();
        }
        const unsigned wants = 1500 / songs / sound;
        if (getenv("FILM")) fprintf(stderr, "short waits: one of %u, speed %u, %s: %u played of %u, %u dry (last %u), %u missed, helped %u\n", sound, 3 - songs, rich & 1 ? "enough" : "one step", chip.played, wants, chip.dry, chip.dry_at, chip.missed, helped);
        assert(!told && !chip.lost && !chip.wrong && chip.played + 5 >= wants && (rich & 2 ? chip.dry <= 4 : chip.dry <= 2 && chip.dry_at < 60));
        assert(cd_stream_control(9, 0, 0) == 1); helps = 0;
    }
    /* Three minutes: the time must not go wrong little by little, on no console. */
    songs = 2; sound = 8;
    for (region = 8391; region >= 8314; region -= 77) {
        cd_mode = 0x48; start(no_data, 2000); assert(cd_stream_control(0x0e, &(uint8_t){0x48}, 0) == 1);
        cd_stream_config.sector_lines[0] = region == 8391 ? 13427 : 13303;
        memset(&chip, 0, sizeof chip); seek(2000); moved = 0;
        for (unsigned v = 0; v < 10800; ++v) { vblank(6, 4096); chip_time(); }
        if (getenv("FILM")) fprintf(stderr, "three minutes, %u.%u lines: %u played, %u dry (last %u)\n", region / 10, region % 10, chip.played, chip.dry, chip.dry_at);
        assert(!chip.lost && !chip.wrong && chip.dry <= 2 && chip.dry_at < 60 && chip.played > (region == 8391 ? 1685u : 1700u) &&
               moved / chip.played < 2340 + 100);     /* the next one of the song at once, no other between */
        assert(cd_stream_control(9, 0, 0) == 1);
    }
    region = 8391; cd_stream_config.sector_lines[0] = 13427;
    songs = 0; sound = even = 0; cd_stream_config.sound = 0; cd_mode = 0; cd_state.command_result[9] = 0;
}
/* A film whose player is too slow for it (each frame takes `decode` tenths of a VBlank): its ring is full, and the card waits.
 * With cd_stream_skip the sound plays on, some frames are left out, never the last one. */
static unsigned shown, left_out, last_frame, frame_now, part, full, waiting, decode, places, in_ring[40];
static int own;                                                        /* it reaches the controller itself (an overlay) */
static void picture_there(void) { if (own) { chip_put(0, 0); chip_put(3, 0); } }     /* and the routine after the DMA */
static unsigned puts_out, looked;                                      /* a film in 24 bits: of 16 times StCdInterrupt is called, so often the MDEC puts out */
static void pictures(int event, uint8_t *result) {
    (void)result; assert(event == 1 || puts_out);
    uint32_t h[8] = {0};
    if (own) { chip_put(0, 0); chip_put(3, 0x80); }
    if (puts_out && event == 1 && looked++ * 7 % 16 < puts_out) { later = 1; return; }   /* it is called again from the interrupt after that (slow), also if it had the sector meanwhile */
    if (puts_out) {                                                    /* it goes on with every other answer, 0 too */
        uint8_t reply[8]; const int answer = cd_ready(1, reply);
        assert((answer == 5) == !!(reply[0] & 4));
        if (puts_out == 8 ? reply[0] & 4 : answer == 5) return;        /* 8: the older library, which looks only at the reply (Wipeout) */
    }
    if (full == places) return;                                        /* as StCdInterrupt does */
    pv2_dma_execute(3, h, 0, 8, 0, 0, 0); pv2_dma_execute(3, data, 0, 504, 0, 1, 0);
    if (h[0] == 0x80010160u) for (unsigned i = 1; i < 2016; ++i) assert(((uint8_t *)data)[i] == (uint8_t)(((uint8_t *)data)[0] + i));   /* all of one sector (Breath of Fire III: the end was the sound's) */
    if (h[0] != 0x80010160u) { assert(last_frame == frames || (empties && !h[0] && !part)); return; }
    if (!(h[1] & 0xffffu)) {
        full -= part; part = 0; frame_now = h[2];                  /* one that lost sectors is gone */
    }
    assert(h[2] == frame_now && (h[1] & 0xffffu) == part);
    ++part; ++full;
    if (part == h[1] >> 16) { part = 0; for (unsigned f = last_frame + 1, gone = 0; f < frame_now; ++f) assert((gone += size_of(f)) <= 63); left_out += frame_now - last_frame - 1; last_frame = frame_now; in_ring[waiting++] = h[1] >> 16; ++shown; }
}
/* skips 2: the skip part is there, but the launcher has not seen the player (own). gone: every sixth VBlank is served by libetc alone; 1: root counter 1 is set to 0 with every picture, the program's count is known; 2: it is not, and the lines count;
 * 3: the program lets no interrupt through for one to four VBlanks (Vagrant Story): what the sound knows of the time must not be behind, and then right again */
static void slow(unsigned time, unsigned bytes, int skips, int gone) {
    int busy = 0;
    if (gone == 1) root1 = 0;                                          /* the first time may look like a second that passed; nothing plays then */
    even = 1; sound = 8; film = 2000; frames = 186; decode = time; idle_vcount = gone & 1 ? &vcount : 0;
    cd_stream_config.sound = (uintptr_t)cd_stream_sound; cd_stream_config.skip = skips ? (uintptr_t)cd_stream_skip : 0;
    shown = left_out = last_frame = part = full = waiting = 0; own = skips == 2;
    cd_stream_config.st_data_ready = own ? 0 : (uintptr_t)picture_there;
    start(pictures, 2000); cd_data_callback(picture_there); cd_stream_config.mdec = 0; assert(cd_stream_control(0x0e, &(uint8_t){0xe0}, 0) == 1);
    memset(&chip, 0, sizeof chip); chip.loses = gone == 2 ? 11 : 0; seek(2000); serial_baud = 1;
    unsigned v = 0;
    for (; v < 1700 && last_frame < frames; ++v) {
        if (gone == 3 && v % 13 < v / 13 % 5) no_vblank(12, bytes);
        else if (gone && gone < 3 && v % 6 == 5) { vcount += 1 + owed; owed = 0; root1 = (uint16_t)(root1 + 263); }
        else vblank(12, bytes);
        if (gone == 1 && v % 4 == 1) root1 = 0;
        if (later) { later = 0; pictures(0, 0); }                                     /* the interrupt after a slice */
        chip_time();
        for (busy -= 10; busy <= 0 && waiting; memmove(in_ring, in_ring + 1, sizeof in_ring - sizeof *in_ring)) { --waiting; full -= *in_ring; busy += (int)(decode * *in_ring / 9); }
        if (busy < 0) busy = 0;
    }
    if (getenv("FILM")) fprintf(stderr, "a frame in %u.%u VBlanks, %u places, %u bytes, %d, %d, %d: %u VBlanks, %u frames, %u left out; %u played, %u dry, %u lost\n", decode / 10, decode % 10, places, bytes, skips, gone, empties, v, shown, left_out, chip.played, chip.dry, chip.lost);
    idle_vcount = 0; cd_data_callback(0);
    assert(last_frame == frames && !chip.wrong && !chip.lost && shown + left_out == frames);
    film = frames = sound = even = 0; cd_stream_config.sound = cd_stream_config.skip = 0;
    /* What the player needs decides how much is left out: a frame has 4.1 VBlanks. */
    if (bytes < 1024) return;                                       /* it waits for the card */
    if (own) { assert(gone || (decode <= 41 ? v < 665 && chip.dry <= 1 : v > 690)); return; }
    if (gone) assert(!skips || (v < 676 && chip.dry <= 1));
    else if (skips) assert(v < 672 && chip.dry <= 1 && (puts_out || (decode <= 41 ? !left_out : (int)(left_out - 18) * (int)decode <= (int)(decode - 39) * 160)));
    else assert(decode <= 41 ? v < 665 && !chip.dry : v > 690 && chip.dry > 40);
}
static void films(void) {
    static const unsigned time[] = {20, 38, 41, 45, 50, 60, 70, 95};
    for (places = 28; places <= 36; places += 4) for (unsigned bytes = 4096; bytes > 500; bytes /= 2) for (unsigned i = 0; i < 8; ++i) for (int on = 0; on < 3; ++on) for (int gone = 0; gone < 4; ++gone) slow(time[i], bytes, on, gone);
    empties = 1; places = 32;
    for (unsigned i = 0; i < 8; ++i) for (int gone = 0; gone < 4; ++gone) slow(time[i], 4096, 1, gone);
    empties = 0;
    in_interrupt = 1;
    for (puts_out = 3; puts_out < 14; puts_out += 5) for (unsigned bytes = 4096; bytes > 500; bytes /= 8) for (unsigned i = 0; i < 8; ++i) slow(time[i], bytes, 1, 0);
    puts_out = later = in_interrupt = 0;
}
/* An audio track plays: in order, without a break, and what the drive tells goes with it. */
static unsigned at_play(void) { uint8_t r[8]; assert(cd_stream_control(0x11, 0, r) == 1); return ((r[5] >> 4) * 10u + (r[5] & 15u)) * 4500u + ((r[6] >> 4) * 10u + (r[6] & 15u)) * 75u + (r[7] >> 4) * 10u + (r[7] & 15u) - 150u; }
static void music(unsigned bytes) {
    cd_stream_config.sound = (uintptr_t)cd_stream_music; cd_stream_config.music = 2;
    for (unsigned lame = 0; lame < 5; ++lame) for (unsigned v = 0; v < 3; ++v) {   /* VBlanks without a tick: none, every tenth, a break of a second; root counter 1 set to 0 with every picture, or it counts no lines */
        memset(&chip, 0, sizeof chip); idle_vcount = lame == 3 ? &vcount : 0; line_clock = lame != 4; root1 = 30000; vblank(1, 512); memset(&chip, 0, sizeof chip);   /* set to 0 in its last 4096 lines, the counter seems to go on */
        start(heard, 100); moved = 0;
        play(v ? 0x0d : 0x05, 2, 0); cd_state.command_result[8] = (uint8_t)v;   /* the filter of XA does not matter */
        unsigned before = 10000;
        for (unsigned n = 0; n < 360; ++n) {
            if (n % 97 == 0) chip.right ^= 1u;
            if (lame == 3 && n % 2) root1 = (uint16_t)-263;
            if (lame == 4) root1 = (uint16_t)(root1 * 7919u + n);
            if (!lame || lame > 2 || (lame == 1 ? n % 10 != 0 : n / 60 != 2)) vblank(6, bytes); else root1 = (uint16_t)(root1 + 263);
            chip_time();
            const unsigned now = at_play();
            assert(now >= before); before = now;
            if (chip.queued && lame != 2) assert(now + 12 >= (chip.at[0] - WINDOW) * 4 && now <= (chip.at[0] - WINDOW) * 4 + 12);
        }
        if (getenv("FILM")) fprintf(stderr, "music, %u bytes, %u: %u played, %u dry (last %u), %u lost, %u missed, %u bytes read, %u reports\n", bytes, lame, chip.played, chip.dry, chip.dry_at, chip.lost, chip.missed, moved, reports);
        assert(!chip.wrong && chip.dry == (lame == 2) && !chip.lost && chip.played >= (lame == 2 ? 92u : 111u) && chip.played <= 113 && reports >= (lame == 2 ? 36u : 42u));
        const unsigned played = chip.played, read = moved;
        cd_state.command_result[10] = 1;                            /* Mute: silent, and the time goes on */
        for (unsigned n = 0; n < 60; ++n) { vblank(6, bytes); chip_time(); }
        assert(chip.played <= played + 2 && !chip.queued && moved - read <= 24 * 2340u && at_play() >= before + 70 && at_play() <= before + 80);
        cd_state.command_result[10] = 0; chip.last = 0;
        for (unsigned n = 0; n < 60; ++n) { vblank(6, bytes); chip_time(); }
        assert(chip.played >= played + 16 && (chip.at[0] - WINDOW) * 4 >= before + 140 && !chip.wrong && !chip.lost);
        assert(cd_stream_control(9, 0, 0) == 1); moved = 0;         /* Pause */
        for (unsigned n = 0; n < 20; ++n) { vblank(6, bytes); chip_time(); }
        assert(!chip.queued && !moved);
    }
    idle_vcount = 0; line_clock = 1;
    seek(500); chip.last = 0; moved = 0; play(0x05, 21, 0);         /* a track the disc does not have, and this one is data: silent, no reports */
    for (unsigned n = 0; n < 200; ++n) { vblank(6, bytes); chip_time(); }
    assert(cd_playing && !reports && !ends && !moved && !chip.last && at_play() >= 720 && at_play() <= 760);
    play(0x07, 2, 0); chip.last = 0;                                /* to the end of the track */
    for (unsigned n = 0; n < 600; ++n) { vblank(6, bytes); chip_time(); }
    assert(ends == 1 && !cd_playing && chip.last - WINDOW >= 10496 / 4 && chip.last - WINDOW <= 10504 / 4);
    refused = WINDOW; play(0x05, 2, 240); refused = ~0u;            /* the card does not do it: as before */
    assert(reports >= 30 && reports <= 32 && !ends && cancels);
    cd_stream_stop(); cd_stream_config.sound = cd_stream_config.music = 0; cd_state.command_result[8] = 0;
}
/* A file search beside the stream (disc_services.c). */
static void search(void) { uint8_t p[8]; int at = cd_stream_suspend(); assert(cd_stream_control(0x10, 0, p) == 1); if (at >= 0) cd_stream_resume(at); }

int main(void) {
    pv2_irq.next = 1;
    if (getenv("MUSIC")) { pv2_burst_base = base; song(); films(); sounding(4096); for (unsigned b = 256; b <= 12288; b *= 2) music(b); return 0; }
    for (int bursts = 0; bursts < 2; ++bursts) for (unsigned bytes = 256; bytes <= 12288; bytes *= 2) {
        pv2_burst_base = bursts ? base : 0;
        const unsigned whole = bursts && bytes >= 4096;
        first_sector(bytes); begun_only(bytes);
        start(two_parts, 1000);
        for (unsigned v = 0; v < 600; ++v) vblank(24, bytes);
        printf("%s, %5u bytes a step: %u sectors in 10 s", bursts ? "bursts" : "acked ", bytes, taken);
        assert(!restarts && taken > (whole ? 1450 : 300) && taken <= 1505);
        for (unsigned v = 0; v < 600; ++v) { vblank(1 + v % 9, bytes); search(); }
        assert(!restarts && taken > 600);
        start(to_sound, 5000);
        for (unsigned v = 0; v < 600; ++v) vblank(24, bytes);
        printf(", %u through sound RAM", taken);
        assert(!waited && taken > 300 && taken <= 1505);
        start(counted, 3000); cd_data_callback(on_counted); fetched = 0;
        for (unsigned v = 0; v < 600; ++v) { vblank(24, bytes); assert(fetched == taken); if (v % 20 == 19) seek((int)(wanted = 3000 + v)); }
        assert(taken > 200);
        start(to_end, 7000); cd_data_callback(0); errors = 0; refused = 7010;
        for (unsigned v = 0; v < 200 && taken < 10; ++v) vblank(24, bytes);
        for (unsigned v = 0; v < 30; ++v) vblank(24, bytes);
        assert(taken == 10 && !errors);
        assert(cd_stream_control(9, 0, 0) == 1);
        for (unsigned v = 0; v < 100; ++v) vblank(24, bytes);
        assert(!errors);
        start(to_end, 7000);   /* one that goes on hears of it */
        for (unsigned v = 0; v < 300; ++v) vblank(24, bytes);
        assert(taken == 10 && errors == 1); refused = ~0u;
        start(counted, 3000); cd_data_callback(on_counted); fetched = 0;
        cd_ready_callback(0);
        for (unsigned v = 0; v < 600; ++v) {
            vblank(24, bytes);
            if (cd_ready(1, 0) != 1) continue;
            ++fetched; assert(cd_get_sector(data, 3) && cd_get_sector(data, 512));
            if (v % 2) seek((int)wanted + 1);
            if (v % 2) assert(fetched == taken);
        }
        assert(taken > 300);
        start(0, 9000);   /* no callback: CdReady */
        for (unsigned v = 0; v < 600; ++v) {
            vblank(12, bytes);
            if (v % 5 == 2) search();
            else if (cd_ready(1, 0) == 1) { assert(cd_get_sector(header, 3) && cd_get_sector(data, 512) && cd_pos_to_lba((uint8_t *)header) == (int)wanted); check(wanted); ++wanted; ++taken; }
        }
        printf(", %u by CdReady\n", taken);
        assert(taken > 200);
        in_front(bytes);
        polled(bytes);
        if (bytes == 4096) flagged();
        xa(bytes); if (bytes == 4096) sounding(bytes);
        if (bursts && bytes == 4096) song();
        if (bursts) music(bytes);
        film = 4000;
        for (rate = 0; rate <= HALF; rate = rate < 50 ? rate + 6 + rate / 4 : rate < SWIFT ? SWIFT : rate + 1) for (buffers = 1; buffers <= 2; ++buffers) for (unpack = 1; unpack < 6; unpack += 2) for (deep = 0; deep < 2; ++deep) {
            start(player, (int)film); later = 0; frame = beside = ring = unpacking = unpacked = 0; dma0[2] = less = 0;
            for (unsigned v = 0; v < 600; ++v) { vblank(24, bytes); movie(); }
            /* one buffer: a frame takes as long as both together; two: as long as the slower one, or as the drive */
            const unsigned in = rate ? 48 / (rate == HALF ? 22 : rate) + 1 : 0, slow = in > unpack ? in : unpack;
            const unsigned most = (deep ? 3800 : 5700) / (buffers == 2 || !rate ? (slow > 4 ? slow : 4) : in + unpack > 4 ? in + unpack : 4);
            if (getenv("FILM") || frame * 12 < most) fprintf(stderr, "film: rate %u buffers %u unpack %u bits %u: %u frames, %u wanted\n", rate, buffers, unpack, deep ? 24 : 16, frame, most / 12);
            assert(frame * 12 >= most && (!beside || buffers > 1));
        }
        film = 0; deep = 0; dma0[2] = 0;
        /* Pause first, then the sector that is there (Legend of Mana); nothing comes after it. */
        start(0, 9000); while (cd_ready(1, 0) != 1) vblank(12, bytes);
        assert(cd_stream_control(9, 0, 0) == 1 && cd_get_sector(header, 3) && cd_get_sector(data, 512)); check(9000);
        for (unsigned v = 0; v < 30; ++v) { vblank(12, bytes); assert(!cd_ready(1, 0)); }
        /* Setloc to the place where the drive begins to read stops nothing (Army Men 3D); to another it does. */
        start(0, 9000); cd_stream_set_location(9000); assert(stream_state.active);
        while (cd_ready(1, 0) != 1) vblank(12, bytes);
        cd_stream_set_location(9001); assert(!stream_state.active && !stream_state.available && cd_stream_location() == 9001);
        start(0, 9000); cd_stream_set_location(9001); assert(!stream_state.active);
        /* A program that takes its sectors in the ready callback wants time between two of them: the tick asks for each. */
        /* Also if it registers itself again each time (Need for Speed III): it is no callback that only sets a flag. */
        for (int again = 0; again < 2; ++again) {
        start(again ? takes_again : takes, 9000); (void)cd_stream_told();
        for (unsigned v = 0; v < 60; ++v) { const unsigned before = taken; pv2_in_step = 1; cd_stream_tick(4096); pv2_in_step = 0; const unsigned t = cd_stream_told(); assert((t == (taken != before) || (t == 9 && !taken)) && !cd_stream_told()); if (v % 4 == 3) { vblank(0, 0); (void)cd_stream_told(); } }
        assert(taken > 20);
        }
        /* A count of 0, or more than the sector has left, takes the rest of it and nothing behind it (Ape Escape). */
        static uint32_t rest[2340 / 4];
        for (int count = 0; count <= 2000; count += 1000) {
            start(0, 9000); memset(rest, 0x5a, sizeof rest);
            while (cd_ready(1, 0) != 1) vblank(12, bytes);
            assert(cd_get_sector(header, 3) && cd_get_sector(rest, count));
            const uint32_t first = rest[0]; assert(cd_get_sector(rest, 1) == 1 && rest[0] == first);   /* the controller is empty: that ends too, and programs try again until it does */
            assert(!memcmp(&rest[582], "ZZZZZZZZZZZZ", 12)); memcpy(data, rest, 2048); check(9000);
        }
    }
    pv2_burst_base = base; films();
    audio();
    puts("stream tests passed");
    return 0;
}
