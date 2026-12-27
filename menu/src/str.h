#ifndef STR_H
#define STR_H
#include <stdint.h>
unsigned str_len(const char *s);
unsigned str_put(char *to, unsigned at, unsigned room, const char *s);    /* appends; returns the new end, always terminated */
unsigned str_number(char *to, unsigned at, unsigned room, unsigned value);
int str_same(const char *a, const char *b);                              /* without regard to case (ASCII) */
unsigned lower(unsigned c);
int has_suffix(const char *name, const char *suffix);                    /* the suffix in lower case */
void latin1(char *to, unsigned room, const char *utf8, unsigned length); /* what the fonts have; '?' for the rest */
void copy(void *to, const void *from, unsigned bytes);
void clear(void *to, unsigned bytes);
uint32_t checksum(const void *data, unsigned bytes);
#define CHECKSUM_START 0x811c9dc5u
uint32_t checksum_on(uint32_t sum, const void *data, unsigned bytes);    /* in several pieces */
#endif
