#ifndef PV2_REQUEST_H
#define PV2_REQUEST_H
/* Launch request from a host menu (MMCE Suite) to the patcher launcher.
 *
 * The host copies the launcher image (loader.bin, linked at
 * PV2_LAUNCHER_ADDRESS) into RAM, writes this request, flushes the I-cache and
 * jumps to PV2_LAUNCHER_ADDRESS with any stack (the launcher sets its own).
 * The launcher copies the request out before it uses that RAM and clears the
 * magic. Without a valid request it searches both MMCE roots for a CUE.
 *
 * The request shares its address with the ps1-exe-loader request
 * (PSX_LOADER_REQUEST_ADDRESS), which has no magic: a launcher started through
 * the generic EXE loader therefore ignores it. */
#include <stdint.h>

#define PV2_LAUNCHER_ADDRESS 0x801c0000u
#define PV2_LAUNCHER_LIMIT 0x801f0c00u     /* image + BSS end (exclusive) */
#define PV2_LAUNCHER_LOW 0x801bb000u       /* NOLOAD calibration buffers */
#define PV2_REQUEST_ADDRESS 0x801f8000u
#define PV2_REQUEST_MAGIC 0x52325650u      /* "PV2R" */
#define PV2_REQUEST_PATH 240u              /* = launcher NAME_CAP */

/* In slot: a bar that grows, above it how far it is in percent and below it what is being done, instead of the patcher's
 * messages, unless it has to stop. The host has drawn its picture and the bar's frame; the GPU keeps its drawing area (the bar
 * inside it, offset 0), 512 columns, the texture page with the font (4 bits, 25 letters in a row from the space on, 9 pixels apart, 8 x 8
 * and a shadow). */
#define PV2_REQUEST_BAR 0x100u
enum { PV2_BAR_WIDTH = 256, PV2_BAR_HEIGHT = 6, PV2_BAR_PERCENT = -13, PV2_BAR_STAGE = 12,       /* lines from the bar's top */
       PV2_FONT_ACROSS = 25, PV2_FONT_CELL = 9, PV2_FONT_STEP = 8 };

struct pv2_request {
    uint32_t magic, check;                 /* check = ~magic ^ slot */
    uint32_t slot;                         /* 0 or 1; PV2_REQUEST_BAR */
    char cue[PV2_REQUEST_PATH];            /* NUL-terminated CUE path on that slot's MMCE */
    struct pv2_bar {                       /* with PV2_REQUEST_BAR */
        uint32_t color, back, at, clut;         /* 0xBBGGRR twice; y << 16 | x in VRAM; the text's palette */
    } bar;
};

#endif
