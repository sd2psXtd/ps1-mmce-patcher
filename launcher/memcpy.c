#include <stddef.h>
/* memset comes from common/memory.c; struct copies need memcpy. */
void *memcpy(void *destination, const void *source, size_t length) {
    unsigned char *dst = destination;
    const unsigned char *src = source;
    while (length--) *dst++ = *src++;
    return destination;
}
