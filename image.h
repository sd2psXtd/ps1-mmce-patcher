#ifndef PATCHER_V2_IMAGE_H
#define PATCHER_V2_IMAGE_H
#include <stddef.h>
#include <stdint.h>

/* A loaded executable image: its bytes and the guest address of the first. */
typedef struct { const uint8_t *bytes; size_t size; uint32_t base; } pv2_image;
#endif
