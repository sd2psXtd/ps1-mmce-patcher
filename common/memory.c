/* SPDX-License-Identifier: MIT */
#include <stddef.h>
void *memset(void *destination, int value, size_t length) {
    unsigned char *p = destination;
    while (length--)
        *p++ = (unsigned char)value;
    return destination;
}
