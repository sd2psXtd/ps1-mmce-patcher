#ifndef PV2_REQUEST_H
#define PV2_REQUEST_H
/* Request of a host (the game menu, the MMCE Suite) to the patcher.
 *
 * The host copies the launcher image (loader.bin, linked at PV2_LAUNCHER_ADDRESS) into RAM, writes this request,
 * flushes the I-cache and jumps to PV2_LAUNCHER_ADDRESS with any stack. The launcher copies the request out before it
 * uses that RAM and clears the magic. Without a valid request it looks for an image itself.
 *
 * The address is that of the ps1-exe-loader's request (PSX_LOADER_REQUEST_ADDRESS), which has no magic: a launcher
 * started through that loader ignores it. */
#include <stdint.h>

#define PV2_LAUNCHER_ADDRESS 0x801c0000u
#define PV2_LAUNCHER_LIMIT 0x801f0c00u     /* image + BSS end (exclusive) */
#define PV2_LAUNCHER_LOW 0x801bb000u       /* NOLOAD calibration buffers */
#define PV2_REQUEST_ADDRESS 0x801f8000u
#define PV2_REQUEST_MAGIC 0x52325650u      /* "PV2R" */
#define PV2_REQUEST_PATH 240u              /* = launcher NAME_CAP */

/* In slot: a bar that grows, above it the percentage and below it what is being done, instead of the patcher's
 * messages, unless it has to stop. The host has drawn its picture and the bar's frame. The GPU keeps its drawing area
 * (the bar inside it, offset 0), 512 columns, and the texture page with the font: 4 bits, 25 letters in a row from
 * the space on, 9 pixels apart, 8 x 8 and a shadow. */
#define PV2_REQUEST_BAR 0x100u
/* In slot: reads begin at half the usual speed (some receivers of wireless controllers lose their way on a fast bus). */
#define PV2_REQUEST_CAREFUL 0x200u
/* In slot: patch the game into its image and do not start it. Then, or if it cannot be patched, the program
 * PV2_REQUEST_HOST of the same card starts, and finds the answer at PV2_REQUEST_ADDRESS. */
#define PV2_REQUEST_PREPARE 0x400u
#ifndef PV2_REQUEST_HOST       /* test builds have another one */
#define PV2_REQUEST_HOST "BOOT.EXE"
#endif
#define PV2_REQUEST_FLAGS (PV2_REQUEST_BAR | PV2_REQUEST_CAREFUL | PV2_REQUEST_PREPARE)
#define PV2_ANSWER_MAGIC 0x41325650u       /* "PV2A" */
enum { PV2_BAR_WIDTH = 256, PV2_BAR_HEIGHT = 6, PV2_BAR_PERCENT = -13, PV2_BAR_STAGE = 12,       /* lines from the bar's top */
       PV2_FONT_ACROSS = 25, PV2_FONT_CELL = 9, PV2_FONT_STEP = 8 };

struct pv2_request {
    uint32_t magic, check;                 /* check = ~magic ^ slot */
    uint32_t slot;                         /* 0 or 1, and PV2_REQUEST_FLAGS */
    char cue[PV2_REQUEST_PATH];            /* path of the image or playlist on that slot's card, NUL at the end */
    struct pv2_bar {                       /* with PV2_REQUEST_BAR */
        uint32_t color, back, at, clut;         /* 0xBBGGRR twice; y << 16 | x in VRAM; the text's palette */
    } bar;
};
struct pv2_answer {                        /* to PV2_REQUEST_PREPARE */
    uint32_t magic;
    char why[60];                          /* empty: the game is ready; else why it cannot be patched */
};

#endif
