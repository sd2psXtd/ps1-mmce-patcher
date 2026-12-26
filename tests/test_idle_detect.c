/* pv2_find_vsync_idle: "synthetic" checks inputs that must not match (no
 * game or SDK code is embedded); with a PS-X EXE path it prints the result as
 * JSON (test.sh checks it against a known game when PV2_TEST_EXE is set). */
#include "idle_detect.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void put(uint8_t *p, uint32_t w) { p[0] = (uint8_t)w; p[1] = (uint8_t)(w >> 8); p[2] = (uint8_t)(w >> 16); p[3] = (uint8_t)(w >> 24); }

static int synthetic(void) {
    static uint8_t text[1024];
    struct pv2_idle_site s = {0, 0, 0};
    memset(text, 0, sizeof text);
    assert(pv2_find_vsync_idle(&(pv2_image){.bytes = text, .size = sizeof text, .base = 0x80011000u}, &s) == 0);     /* all zero */
    assert(pv2_find_vsync_idle(&(pv2_image){.bytes = text, .size = 0x40u, .base = 0x80011000u}, &s) == 0);           /* too short */
    for (unsigned i = 0; i < sizeof text / 4; ++i)                             /* prologues only */
        put(text + 4 * i, 0x27bdffe0u);
    assert(pv2_find_vsync_idle(&(pv2_image){.bytes = text, .size = sizeof text, .base = 0x80011000u}, &s) == 0);
    uint32_t x = 0x12345678u;                                                  /* noise */
    for (unsigned i = 0; i < sizeof text / 4; ++i) {
        x = x * 1664525u + 1013904223u;
        put(text + 4 * i, i % 32 ? x : 0x27bd0000u | (x & 0xffffu));
    }
    assert(pv2_find_vsync_idle(&(pv2_image){.bytes = text, .size = sizeof text, .base = 0x80011000u}, &s) == 0);
    assert(s.hook == 0 && s.function == 0 && s.counter == 0);
    puts("idle detect synthetic tests passed");
    return 0;
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "synthetic")) return synthetic();
    if (argc != 2) return 2;
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2;
    static uint8_t exe[0x200000]; size_t n = fread(exe, 1, sizeof exe, f); fclose(f);
    if (n < 2048) return 2;
    uint32_t base = exe[24] | exe[25] << 8 | exe[26] << 16 | (uint32_t)exe[27] << 24;
    uint32_t size = exe[28] | exe[29] << 8 | exe[30] << 16 | (uint32_t)exe[31] << 24;
    if (size > n - 2048) size = (uint32_t)(n - 2048);
    struct pv2_idle_site s = {0, 0, 0};
    int r = pv2_find_vsync_idle(&(pv2_image){.bytes = exe + 2048, .size = size & ~3u, .base = base}, &s);
    printf("{\"result\": %d, \"hook\": \"0x%08x\", \"function\": \"0x%08x\", \"counter\": \"0x%08x\"}\n", r, s.hook, s.function, s.counter);
    return 0;
}
