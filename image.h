#ifndef MMCE_GAME_PATCHER_IMAGE_H
#define MMCE_GAME_PATCHER_IMAGE_H
#include <stddef.h>
#include <stdint.h>

/* A loaded executable image: its bytes and the guest address of the first.
 *
 * It may have a hole: `hole` zero bytes from guest offset hole_at on that are not
 * in memory; the bytes behind it follow at once. That is how a program of up
 * to 2 MB is analysed beside the launcher (launcher/pack.c): most of it is
 * working memory that was linked as zeros. At least PV2_HOLE_EDGE zero bytes before
 * and behind the hole are in memory, more than any look ahead or back of the analysis, so it
 * finds the same with and without the hole (tests/image_facts_tool.c checks).
 * size: guest bytes, with the hole. */
typedef struct { const uint8_t *bytes; size_t size; uint32_t base, hole_at, hole; } pv2_image;
#define PV2_HOLE_EDGE 2048u

/* Bytes in memory, the guest address of one, and where a guest address is (inside the hole:
 * at zeros). */
static inline uint32_t image_stored(const pv2_image *im) { return (uint32_t)im->size - im->hole; }
uint32_t __attribute__((weak, noinline)) image_pc(const pv2_image *im, uint32_t off) {
    return im->base + off + (off >= im->hole_at ? im->hole : 0u);
}
const uint8_t *__attribute__((weak, noinline)) image_at(const pv2_image *im, uint32_t address) {
    uint32_t off = address - im->base;
    if (off >= im->hole_at) off = off - im->hole_at < im->hole ? im->hole_at - PV2_HOLE_EDGE : off - im->hole;
    return im->bytes + off;
}
#endif
