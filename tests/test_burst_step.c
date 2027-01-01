/* pv2_burst_step (payload/mmce_pipe.c, cut out by test.sh) against a model of
 * READ_SECTORS_BURST: every byte it delivers, nothing beside the destination,
 * and the way back to the base path. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STREAM_BLOCK_READY = 1, STREAM_COMPLETE = 2, STREAM_ZEROS = 0xac, STATUS_BUSY = 0xf0 };
enum { MMCE_FS_BUSY = -16, MMCE_FS_TRANSPORT = -1, CRASH_MMCE_PENDING = 0, MMCE_FS_ARGUMENT = -3 };
#include "shared_config.h"
static struct mmce_config mmce_config = {.fd = 9};
static struct pv2_session pv2_session;
static uint32_t dma_channels = 0x0fedcba9;   /* DPCR, the only register used: the DMA channels that may run */
#define R32(at) (*((at) == 0xbf8010f0 ? &dma_channels : NULL))
static pv2_read_step_t pv2_burst_base;

/* ---- device ---- */
static uint8_t request[11], asked[11], status_next;   /* asked: the last request that was complete */
static unsigned got, selected, refuse, busy_every, bad_every, count_busy, count_bad, pieces, base_reads, cancels, slow_pieces;
static unsigned zero_answers, first_answer, works_from, best_pieces, clock_mode, slow_line, next, nexts;
static uint32_t lba, format, piece, index_, sectors;
/* Half of the sectors end in zeros, up to their error correction; some have nothing else. */
static uint8_t raw(uint32_t sector, uint32_t at) {
    const uint32_t user = mmce_config.user_offset, used = user + sector * 977u % 4096u;
    if (at >= used && at < user + 2048u) return 0;
    return (uint8_t)((sector * 2654435761u + at * 40503u) >> 11 ^ at);
}
static uint32_t slice_start(void) { return mmce_config.stride == 2048 ? 0 : format == 1 ? 12 : format == 3 ? 24 : format == 2 ? 0 : mmce_config.user_offset; }
static uint32_t slice_size(void) { return format == 1 ? 2340 : format == 3 ? 2328 : format == 2 ? 2352 : 2048; }
static void die(const char *why) { fprintf(stderr, "burst step: %s\n", why); exit(1); }
static void crash_mmce_cancel_read(void) { ++cancels; }
static int begin_transaction(unsigned slot, uint8_t command) {
    if (slot || (command != 0x18 && command != 0x1a) || selected) die("begin");
    if (rand() % 50 == 0) return MMCE_FS_BUSY;
    if (rand() % 400 == 0) return -1;
    selected = 1; got = 0;
    if ((next = command == 0x1a)) { memcpy(request, asked, sizeof request); got = sizeof request - 1; ++nexts; }
    return 0;
}
static int send_zeroed(uint8_t v) { if (!selected || got >= sizeof request) die("request length"); request[got++] = v; return 0; }
static int send_u16(uint16_t v) { return send_zeroed((uint8_t)(v >> 8)) || send_zeroed((uint8_t)v); }
static int send_u32(uint32_t v) { return send_u16((uint16_t)(v >> 16)) || send_u16((uint16_t)v); }
static int receive_byte(uint8_t *v) {
    if (got == sizeof request) {
        ++got;
        if (next) {
            lba = ((uint32_t)request[2] << 16 | (uint32_t)request[3] << 8 | request[4]) + (request[10] >> 4);
            for (unsigned i = 4; i > 1; --i) { request[i] = (uint8_t)lba; lba >>= 8; }
            request[10] &= 15u;
        }
        memcpy(asked, request, sizeof request);
        clock_mode = request[7] >> 4; request[7] &= 15u;
        if (!(request[7] & 4u)) die("the card may send zeros");
        request[7] &= 3u; first_answer = 1;
        if (clock_mode && clock_mode != 8 && clock_mode < 12) die("clock mode");
        lba = (uint32_t)request[1] << 24 | (uint32_t)request[2] << 16 | (uint32_t)request[3] << 8 | request[4];
        format = request[7]; piece = (uint32_t)request[8] << 8 | request[9]; index_ = request[10];
        sectors = request[6];
        if (request[0] != 3 || request[5] || sectors != 8 || piece != (format ? 412u : 256u)) die("request");
        if (mmce_config.stride == 2048 && format) die("format of a 2048-byte image");
        status_next = refuse || index_ * piece >= slice_size() ? STREAM_COMPLETE : busy_every && ++count_busy % busy_every == 0 ? STATUS_BUSY : STREAM_BLOCK_READY;
    } else if (got != sizeof request + 1) die("status before the request was complete");
    if (status_next == STREAM_BLOCK_READY && index_ * piece >= slice_size()) {
        if (--sectors) { ++lba; index_ = 0; } else status_next = STREAM_COMPLETE;
    }
    *v = status_next;
    if (status_next == STREAM_BLOCK_READY && !first_answer && index_ * piece < (slice_size() < 2072u ? slice_size() : 2072u) / piece * piece) {
        unsigned any = 0, end = (slice_size() < 2072u ? slice_size() : 2072u) / piece;
        for (uint32_t i = index_ * piece; i < end * piece; ++i) any |= raw(lba, slice_start() + i);
        if (!any) { *v = STREAM_ZEROS; index_ = end; ++zero_answers; }
    }
    first_answer = 0;
    return 0;
}
static void close_transaction(void) { if (dma_channels != 0x0fedcba9) die("DMA channels left off"); selected = 0; }
static int burst_rx(uint32_t *data, uint32_t bytes, uint32_t seed, unsigned speed) {
    unsigned reload = speed & 0xfffu;
    if ((speed >> 12 & 15u) != clock_mode) die("the loop needs the clock mode");
    if (dma_channels & 0x08888888) die("a DMA runs beside a piece");
    if (speed >> 16) die("speed");
    uint32_t size = slice_size() - index_ * piece, a = 0x31425344u ^ (lba | index_ << 20 | format << 26 | 3u << 28);
    if (size > piece) size = piece;
    if (reload < 3 || reload > 33 || reload == 9) die("reload");
    if ((uintptr_t)data & 3) die("alignment");
    /* the line of a wired controller: its clock modes by rate */
    if (slow_line && clock_mode != (reload == 5 ? 14u : reload < 10 ? 13u : reload == 10 ? 8u : 0u)) die("clock mode of this rate");
    if (clock_mode & 3u) { *data++ = 0; bytes -= 4; }
    if (reload != 3) ++slow_pieces;
    if (reload == works_from) ++best_pieces;
    if (bytes != size) die("piece length");
    for (uint32_t i = 0; i < bytes; ++i) ((uint8_t *)data)[i] = raw(lba, slice_start() + index_ * piece + i);
    ++pieces;
    if (reload < works_from || (bad_every && ++count_bad % bad_every == 0)) { ((uint8_t *)data)[rand() % bytes] ^= 0x40; return 1; }
    ++index_;
    return a != seed;
}
#define BURST_STAT(i) ((void)0)
static int burst_ends(void) { return 0; }    /* no tick here: a load by itself */
#include "burst_step.inc"
static struct { uint32_t pack_fd; } pack_session = {7};
#define wait_us(us) ((void)0)
#define CRASH_MMCE_BUSY MMCE_FS_BUSY
static int read_result(int n) { return n; }
#define pv2_session pack_session
#include "read_pack.inc"
#undef pv2_session

static int base(unsigned slot, uint8_t fd, uint32_t offset, void *to, uint32_t length, int prepare) {
    if (slot || fd != 9) die("base arguments");
    if (!length) return rand() % 90 ? 0 : MMCE_FS_BUSY;   /* before a burst: what it left behind */
    ++base_reads;
    if (prepare) return CRASH_MMCE_PENDING;
    for (uint32_t i = 0; i < length; ++i)
        ((uint8_t *)to)[i] = raw((offset + i) / mmce_config.stride, (offset + i) % mmce_config.stride);
    return (int)length;
}
static void read_all(uint32_t offset, uint32_t length, unsigned shift) {
    static uint32_t memory[700];
    uint8_t *to = (uint8_t *)memory + 64 + shift;
    memset(memory, 0xa5, sizeof memory);
    for (uint32_t done = 0, idle = 0; done < length;) {
        if (rand() % 8 == 0 && pv2_burst_step(0, 9, offset + done, to + done, length - done > 2048u ? 2048u : length - done, 1) != CRASH_MMCE_PENDING) die("prefetch");
        uint32_t part = length - done > 2048u && length != 2340u && length != 2060u ? 2048u : length - done;   /* as v2_stream.c */
        int n = pv2_burst_step(0, 9, offset + done, to + done, part, 0);
        if (n == MMCE_FS_BUSY || n == MMCE_FS_TRANSPORT || !n) { if (++idle > 20000) die("no progress"); continue; }
        if (n < 0 || (uint32_t)n > part) die("result");
        done += (uint32_t)n; idle = 0;
    }
    for (uint32_t i = 0; i < sizeof memory; ++i) {
        uint32_t at = i - 64 - shift;
        uint8_t want = at < length ? raw(offset / mmce_config.stride, offset % mmce_config.stride + at) : 0xa5;
        if (((uint8_t *)memory)[i] != want) die(at < length ? "wrong data" : "wrote outside the destination");
    }
}
/* User data of consecutive sectors, asked for as cd_worker_pump does. */
static void read_sectors(uint32_t sector, unsigned count, uint32_t from) {
    static uint32_t memory[2048 * 9 / 4 + 32];
    uint8_t *to = (uint8_t *)memory + 64;
    uint32_t stride = mmce_config.stride, end = count * 2048u;
    memset(memory, 0xa5, sizeof memory);
    for (uint32_t at = from, idle = 0; at < end;) {
        uint32_t in = at % 2048u, budget = 256u * (1u + (uint32_t)rand() % 48u), length = 2048u - in;
        if (budget > 2048u) length = end - at;
        if (length > budget) length = budget;
        int n = pv2_burst_step(0, 9, (sector + at / 2048u) * stride + mmce_config.user_offset + in, to + at, length, 0);
        if (n == MMCE_FS_BUSY || n == MMCE_FS_TRANSPORT || !n) { if (++idle > 20000) die("no progress"); continue; }
        if (n < 0 || (uint32_t)n > length) die("result");
        at += (uint32_t)n; idle = 0;
    }
    for (uint32_t i = 0; i < sizeof memory; ++i) {
        uint32_t at = i - 64;
        uint8_t want = at >= from && at < end ? raw(sector + at / 2048u, mmce_config.user_offset + at % 2048u) : 0xa5;
        if (((uint8_t *)memory)[i] != want) die("several sectors: wrong data or outside the destination");
    }
}
/* The head of the pack (read_pack), as sectors of the disc and as a file of its own. */
static struct pv2_module_names names;   /* once set */
static uint8_t file_byte(uint32_t at) {
    if (names.name[0] && at - PV2_PACK_NAMES < sizeof names) return ((const uint8_t *)&names)[at - PV2_PACK_NAMES];
    return (uint8_t)(at * 2654435761u >> 11);
}
static int file(unsigned slot, uint8_t fd, uint32_t offset, void *to, uint32_t length, int prepare) {
    if (slot || fd != 7 || prepare || offset % 256u || length != 256u) die("pack arguments");
    for (uint32_t i = 0; i < length; ++i) ((uint8_t *)to)[i] = file_byte(offset + i);
    return (int)length;
}
static void head(unsigned rounds, int pack) {
    static uint8_t memory[4096 + 64];
    pv2_exec.pack = (uint32_t)pack; pv2_exec.step = pack ? file : pv2_burst_step;
    while (rounds--) {
        const uint32_t at = PV2_PACK_WINDOW + (uint32_t)rand() % (PV2_PACK_MODULES - PV2_PACK_WINDOW - 1u), left = PV2_PACK_MODULES - at;
        const uint32_t length = 1u + (uint32_t)rand() % (left < 4096u ? left : 4096u);
        memset(memory, 0xa5, sizeof memory);
        if (read_pack(at, memory + 32, length)) die("head of the pack");
        for (uint32_t i = 0; i < sizeof memory; ++i) {
            uint32_t k = at + i - 32u;
            uint8_t want = i - 32u >= length ? 0xa5 : pack ? file_byte(k) : raw(0x80000u + (k - PV2_PACK_WINDOW) / 2048u, mmce_config.user_offset + k % 2048u);
            if (memory[i] != want) die("head of the pack: wrong data");
        }
    }
}
/* A program by its name: the record and how it starts. */
static void by_name(void) {
    struct pv2_module_start start;
    pv2_exec.pack = 1; pv2_exec.step = file;
    for (uint32_t i = 0; i < PV2_MODULES; ++i) { names.name[i] = 100u + i; names.record[i] = 7u * i; }
    names.name[3] = name_hash("cdrom:\\DEMO\\GAME.EXE;1"); names.name[4] = name_hash("OTHER.EXE"); names.record[4] = 0;
    names.name[PV2_MODULES - 1u] = name_hash("last.exe");
    static const struct { const char *name; uint32_t i; } ask[] = {{"cdrom:/demo/game.exe", 3}, {"cdrom:last.exe;1", PV2_MODULES - 1u}};
    for (uint32_t k = 0; k < 2u; ++k) {
        if (find_program(name_hash(ask[k].name), &start) != 7u * ask[k].i) die("record of a program");
        for (uint32_t b = 0; b < sizeof start; ++b)
            if (((const uint8_t *)&start)[b] != file_byte(PV2_PACK_STARTS + ask[k].i * (uint32_t)sizeof start + b)) die("start of a program");
    }
    if (find_program(name_hash("OTHER.EXE"), &start) || find_program(name_hash("GONE.EXE"), &start)) die("a program that is refused, or not there");
    names.name[0] = 0;
}
static void many(unsigned rounds) {
    uint32_t stride = mmce_config.stride, user = mmce_config.user_offset;
    for (unsigned r = 0; r < rounds; ++r) {
        uint32_t sector = (uint32_t)rand() % 333000u;
        read_all(sector * stride + user, 2048, 0);                               /* a data sector */
        read_sectors(sector, 1u + (unsigned)rand() % 9u, 256u * ((uint32_t)rand() % 8u));
        uint32_t first = (uint32_t)rand() % 8u;
        read_all(sector * stride + user + first * 256u, 256u * (1u + (uint32_t)rand() % (8u - first)), 0);
        if (stride == 2352) {
            read_all(sector * stride + 12, 2340, 0);                             /* raw without sync */
            read_all(sector * stride + 12 + 2048, 292, 0);                       /* its second half */
            if (user == 24) read_all(sector * stride + 24, 2328, 0);             /* XA */
            read_all(sector * stride + 16, 4, 0);                                /* subheader */
        }
        if (stride == 2352) {
            read_all(sector * stride + 12 + 412u * ((uint32_t)rand() % 5u), 412, 0);   /* a piece of the raw sector */
            for (uint32_t s = 0; s < 6; ++s)                                     /* a movie: 2060 bytes of each, one after the other */
                read_all((sector + s * (1u + r % 4u)) * stride + 12, 2060, 0);
        }
        uint32_t at = (uint32_t)rand() % (stride - 1);                           /* anything else */
        read_all(sector * stride + at, 1u + (uint32_t)rand() % (stride - at < 2048u ? stride - at : 2048u), (uint32_t)rand() % 4u);
    }
}
int main(void) {
    static const uint32_t layouts[3][2] = {{2352, 24}, {2352, 16}, {2048, 0}};
    pv2_burst_base = base;
    for (unsigned rate = 0; rate < BURST_LADDER - 1u; ++rate) pv2_session.ladder[rate] = (uint16_t)burst_reload(rate);
    for (unsigned l = 0; l < 3; ++l) {
        mmce_config.stride = layouts[l][0]; mmce_config.user_offset = layouts[l][1];
        busy_every = bad_every = refuse = 0; pv2_session.burst = 3; pieces = slow_pieces = nexts = 0;
        zero_answers = 0;
        many(2000);
        head(300, 1); by_name();
        pv2_burst_base = pv2_burst_last; head(300, 0);                           /* bursts and nothing else */
        for (unsigned r = 0; r < 600; ++r) read_sectors((uint32_t)rand() % 333000u, 1u + r % 9u, 256u * (r % 8u));
        pv2_burst_base = base; head(300, 0);
        if (pieces < 14000 || slow_pieces) die("bursts not used");
        if (zero_answers < 4000) die("no zeros");
        if (l < 2 && nexts < 8000) die("READ_NEXT_BURST not used");
        busy_every = 2; base_reads = 0;                                          /* busy or bad is not refused */
        for (unsigned r = 0; r < 300; ++r) read_sectors((uint32_t)rand() % 333000u, 1u + r % 9u, 0);
        if (base_reads) die("base path without need");
        busy_every = 3; bad_every = 20;                                          /* 5% bad: stays at the first rate */
        pieces = slow_pieces = 0;
        many(2000);
        if (slow_pieces * 50 > pieces) die("too slow with 5% bad pieces");
        bad_every = 0; busy_every = 1; pieces = slow_pieces = 0;                 /* the SD card stalls: not the link's fault */
        { uint8_t to[2048] __attribute__((aligned(4)));
          for (unsigned r = 0; r < 1500; ++r) (void)pv2_burst_step(0, 9, 100u * mmce_config.stride + mmce_config.user_offset, to, 2048, 0); }
        if (pv2_session.burst >> 14) die("slower after busy answers");
        busy_every = 3;
        bad_every = 1; base_reads = pieces = 0;                                  /* every piece bad: base path */
        many(300);
        if (pieces > base_reads) die("hopeless link still used");
        bad_every = busy_every = 0;                                              /* and back */
        many(3000); pieces = slow_pieces = 0; many(200);
        if (pieces < 1400 || slow_pieces) die("did not return to the first rate");
        for (unsigned rate = 1; rate < BURST_LADDER - 1u; ++rate) {                 /* wiring that needs a slower rate */
            works_from = burst_reload(rate);
            many(300); pieces = best_pieces = 0; many(300);
            if (best_pieces * 100 < pieces * 98) die("not at the fastest rate that works");
        }
        works_from = 0;
        many(3000); pieces = slow_pieces = 0; many(200);
        if (slow_pieces) die("did not return to the first rate from the slowest");
        refuse = 1; pieces = 0; many(50); refuse = 0;
        if (pieces) die("refused request delivered data");
    }
    static const uint16_t wired[BURST_LADDER] = {0xe005, 0xd006, 0xd007, 0x800a, 12, 15, 18};
    memcpy(pv2_session.ladder, wired, sizeof wired);
    slow_line = 1; pv2_session.burst = 3; pieces = 0;
    many(1000);
    if (pieces < 14000 || pv2_session.burst >> 14) die("not at the fastest rate with a slow clock");
    for (unsigned r = 0; r < 300; ++r) read_sectors((uint32_t)rand() % 333000u, 1u + r % 9u, 0);
    printf("burst step tests passed\n");
    return 0;
}
