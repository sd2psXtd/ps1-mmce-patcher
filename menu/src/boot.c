/* Starts a disc image or a playlist through the embedded MMCE Game Patcher, as the MMCE Suite does: the
 * BIOS kernel is put back as a program finds it at its start, the patcher's launcher (linked at
 * PV2_LAUNCHER_ADDRESS) is copied to its place, the request (pv2_request.h) tells it what to start.
 * Success does not return. Needs link.c, the EXE loader and video.c. */
#include "boot.h"
#include "launch.h"
#include "link.h"
#include "loader_bios.h"
#include "platform.h"
#include "pv2_request.h"
#include "str.h"
#include "video.h"

enum { STACK_ROOM = 0x100, BIOS_FLUSH_CACHE = 0x44 };
extern const uint8_t pv2_launcher_begin[], pv2_launcher_end[];
extern const uint8_t pv2_payload_begin[], pv2_payload_end[];
extern uint8_t __bss_end[];

static int str_length_ok(unsigned n) { return n && n < PV2_REQUEST_PATH; }

/* The launcher reads its payload bytes from PV2PAYLD.BIN at the root of the card with the image and
 * refuses a copy from another build. This program carries the right one and keeps the card's copy current. */
static int payload_install(mcfs_t *fs, void (*status)(const char *)) {
    const uint32_t size = (uint32_t)(pv2_payload_end - pv2_payload_begin);
    if (!file_same(fs, PAYLOAD_FILE, pv2_payload_begin, size)) return 0;
    status("Updating the patcher's file");
    return file_write(fs, PAYLOAD_FILE, pv2_payload_begin, size);
}

/* The image and its NOLOAD buffers must not cover this program (which holds the copy source) and the
 * request must stay below the live stack. */
static int launcher_fits(unsigned size) {
    uintptr_t stack;
    const uintptr_t source = (uintptr_t)pv2_launcher_begin;
    __asm__ volatile("move %0,$sp" : "=r"(stack));
    return size && size <= PV2_LAUNCHER_LIMIT - PV2_LAUNCHER_ADDRESS &&
           (uintptr_t)__bss_end <= PV2_LAUNCHER_LOW && source + size <= PV2_LAUNCHER_LOW &&
           stack >= PV2_REQUEST_ADDRESS + sizeof(struct pv2_request) + STACK_ROOM;
}

/* What the launcher is to start. The magic last: it makes the rest valid. */
static void write_request(const char *cue, unsigned length, uint32_t word, const boot_bar_t *bar) {
    volatile struct pv2_request *request = (volatile struct pv2_request *)PV2_REQUEST_ADDRESS;
    for (unsigned i = 0; i < PV2_REQUEST_PATH; ++i) request->cue[i] = i <= length ? cue[i] : 0;
    if (bar) {
        word |= PV2_REQUEST_BAR;
        uint32_t palette, y = video_hand_over(bar->text, &palette);
        request->bar.color = bar->color;
        request->bar.back = bar->back;
        request->bar.at = (y + (uint32_t)bar->y) << 16 | (uint32_t)bar->x;
        request->bar.clut = palette;
    }
    request->slot = word;
    request->check = ~PV2_REQUEST_MAGIC ^ word;
    request->magic = PV2_REQUEST_MAGIC;
}

int boot_disc(mcfs_t *fs, const char *cue, uint32_t flags, void (*status)(const char *), void (*restart)(void),
              const boot_bar_t *bar) {
    const unsigned slot = fs->slot;
    const unsigned size = (unsigned)(pv2_launcher_end - pv2_launcher_begin), length = str_len(cue);
    if (slot > 1 || !str_length_ok(length)) return MMCE_FS_ARGUMENT;
    if (!launcher_fits(size)) return MMCE_FS_RANGE;
    const int error = payload_install(fs, status);
    if (error) return error;
    status("Starting");
    platform_init();
    if (loader_bios_restore()) {
        /* Refused before any kernel RAM changed (unrecognised ROM). */
        platform_init();
        restart();
        return BOOT_REFUSED;
    }
    for (unsigned i = 0; i < size; ++i) ((volatile uint8_t *)PV2_LAUNCHER_ADDRESS)[i] = pv2_launcher_begin[i];
    write_request(cue, length, slot | flags, bar);
    loader_bios_a0(BIOS_FLUSH_CACHE, 0, 0, 0);
    ((void (*)(void))PV2_LAUNCHER_ADDRESS)();
    for (;;) {
    }
}

/* Another program (.EXE, homebrew) through the embedded EXE loader. */
static void (*tell)(const char *);
static void exe_status(void *context, const char *message) {
    (void)context;
    tell(message);
}

int boot_program(mcfs_t *fs, const char *path, void (*status)(const char *)) {
    tell = status;
    /* a program has no checksum, and the loader keeps this speed */
    (void)link_measure(fs, path, 96);
    return psx_launch(fs, path, fs->slot, status ? exe_status : 0, 0);
}
