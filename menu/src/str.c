/* Strings, bytes and checksums; there is no C library. */
#include "str.h"

unsigned str_len(const char *s) {
    unsigned n = 0;
    while (s[n]) ++n;
    return n;
}

unsigned str_put(char *to, unsigned end, unsigned room, const char *s) {
    while (*s && end + 1 < room) to[end++] = *s++;
    if (end < room) to[end] = 0;
    return end;
}

unsigned str_number(char *to, unsigned end, unsigned room, unsigned value) {
    char digits[11];
    unsigned n = 10;
    digits[10] = 0;
    do {
        digits[--n] = (char)('0' + value % 10u);
    } while (value /= 10u);
    return str_put(to, end, room, digits + n);
}

unsigned lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32u : c; }

int str_same(const char *a, const char *b) {
    while (*a && lower((uint8_t)*a) == lower((uint8_t)*b)) {
        ++a;
        ++b;
    }
    return lower((uint8_t)*a) == lower((uint8_t)*b);
}

int has_suffix(const char *name, const char *suffix) {
    const unsigned n = str_len(name), k = str_len(suffix);
    return n > k && str_same(name + n - k, suffix);
}

/* The code point that begins with `c`; *s: behind it. */
static unsigned utf8_next(unsigned c, const uint8_t **s, const uint8_t *end) {
    unsigned more = 0;
    if (c >= 0xf0) {
        more = 3;
    } else if (c >= 0xe0) {
        more = 2;
    } else if (c >= 0xc0) {
        more = 1;
    }
    c &= 0x3fu >> more;
    for (unsigned i = 0; i < more && *s < end && (**s & 0xc0) == 0x80; ++i) c = c << 6 | (*(*s)++ & 0x3fu);
    return c;
}

/* An acute accent that stands behind its letter. */
static void accent(char *letter) {
    static const char plain[] = "aeiouAEIOU", with[] = "\xe1\xe9\xed\xf3\xfa\xc1\xc9\xcd\xd3\xda";
    for (unsigned i = 0; i < 10; ++i) {
        if (*letter == plain[i]) {
            *letter = with[i];
            return;
        }
    }
}

void latin1(char *to, unsigned room, const char *utf8, unsigned length) {
    const uint8_t *s = (const uint8_t *)utf8, *const stop = s + length;
    unsigned n = 0;
    while (s < stop && *s && n + 1 < room) {
        unsigned c = *s++;
        if (c >= 0x80) {
            c = utf8_next(c, &s, stop);
            if (c == 0x2019 || c == 0x2018) c = '\'';
            if (c == 0x2013 || c == 0x2014) c = '-';
            if (c == 0x301 && n) {                     /* a Mac takes letters and their accents apart */
                accent(&to[n - 1]);
                continue;
            }
            if (c >= 0x300 && c < 0x370) continue;
            if (c < 0xa1 || c > 0xff) c = '?';
        }
        to[n++] = (char)c;
    }
    to[n] = 0;
}

void copy(void *to, const void *from, unsigned bytes) {
    uint8_t *d = to;
    const uint8_t *s = from;
    while (bytes--) *d++ = *s++;
}

void clear(void *to, unsigned bytes) {
    uint8_t *d = to;
    while (bytes--) *d++ = 0;
}

uint32_t checksum_on(uint32_t h, const void *data, unsigned bytes) {     /* FNV-1a */
    const uint8_t *s = data;
    while (bytes--) h = (h ^ *s++) * 0x01000193u;
    return h;
}

uint32_t checksum(const void *data, unsigned bytes) { return checksum_on(CHECKSUM_START, data, bytes); }
