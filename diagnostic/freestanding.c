#include <stddef.h>

void *memcpy(void *destination, const void *source, size_t length) {
    unsigned char *dst = (unsigned char *)destination;
    const unsigned char *src = (const unsigned char *)source;
    size_t i;
    for (i = 0; i < length; ++i)
        dst[i] = src[i];
    return destination;
}

void *memset(void *destination, int value, size_t length) {
    unsigned char *dst = (unsigned char *)destination;
    size_t i;
    for (i = 0; i < length; ++i)
        dst[i] = (unsigned char)value;
    return destination;
}
