/* launcher/core.c: sector reads that ask for as much as possible at once, and which boot EXEs the
 * launcher can hold (the others start from the pack). */
#include "../launcher/core.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SECTORS = 40 };
static uint8_t image[SECTORS * 2352];
static unsigned requests;
static int read_image(void *ctx, uint32_t at, void *to, uint32_t length) {
    (void)ctx;
    ++requests;
    if (at > sizeof image || length > sizeof image - at) return -1;
    memcpy(to, image + at, length);
    return 0;
}
static void read_tests(uint32_t stride, uint32_t offset) {
    static struct iso iso;
    static uint8_t out[SECTORS * 2048 + 16], want[SECTORS * 2048];
    static uint8_t part[2048];
    iso = (struct iso){.image = {read_image, 0, SECTORS * stride}, .stride = stride, .offset = offset, .sector = part};
    for (uint32_t i = 0; i < sizeof image; ++i) image[i] = (uint8_t)(rand() >> 5);
    const struct extent e = {3, 20 * 2048 + 700};
    for (uint32_t i = 0; i < e.size; ++i) want[i] = image[(e.lba + i / 2048) * stride + offset + i % 2048];
    for (int k = 0; k < 4000; ++k) {
        uint32_t at = (uint32_t)rand() % (e.size + 1), n = (uint32_t)rand() % (e.size - at + 1);
        if (k & 1) at &= ~2047u;
        if (k & 2) n &= ~2047u;
        memset(out, 0xa5, sizeof out);
        requests = 0;
        assert(!iso_read(&iso, e, at, out, n));
        assert(!memcmp(out, want + at, n));
        assert(out[n] == 0xa5);
        if (stride == 2048) assert(requests <= 3);   /* a part, whole sectors, a part */
    }
    assert(iso_read(&iso, e, e.size, out, 1) == -1);
    const struct extent late = {SECTORS - 2, 4 * 2048};   /* the file goes on after the end of the disc */
    assert(!iso_read(&iso, late, 0, out, 2 * 2048));
    assert(iso_read(&iso, late, 0, out, 3 * 2048) == -1);
}

static uint8_t head[2048];
static void put(unsigned at, uint32_t v) { for (unsigned i = 0; i < 4; ++i) head[at + i] = (uint8_t)(v >> 8 * i); }
/* 1 direct, 2 staged, 0 not held */
static int boot(uint32_t base, uint32_t size, uint32_t bss, uint32_t bss_size, uint32_t sp) {
    struct exe_header h;
    uint32_t load = 0;
    memset(head, 0, sizeof head);
    memcpy(head, "PS-X EXE", 8);
    put(16, base + 16); put(24, base); put(28, size); put(40, bss); put(44, bss_size); put(48, sp);
    if (pv2_boot_header_parse(head, size + 2048, &h, &load)) return 0;
    const uint32_t alias = base < 0x00200000u ? base | 0x80000000u : base;
    assert(h.base == alias && h.size == size && h.entry == alias + 16 && h.kuseg == (alias != base));
    if (load == alias) return 1;
    assert(load >= 0x80010000u && load + size <= 0x801c0000u && !(load & 15u));
    return 2;
}
static void entry(uint8_t *p, const char *name, uint32_t lba, uint32_t size, int directory) {
    const unsigned n = (unsigned)strlen(name) + !*name;
    p[0] = (uint8_t)(33 + n + (~n & 1)); p[25] = directory ? 2 : 0; p[32] = (uint8_t)n; memcpy(p + 33, name, n);
    for (unsigned i = 0; i < 4; ++i) {
        p[2 + i] = p[9 - i] = (uint8_t)(lba >> 8 * i); p[10 + i] = p[17 - i] = (uint8_t)(size >> 8 * i);
    }
}
static void disc_tests(void) {
    static uint8_t part[2048];
    struct iso iso = {.image = {read_image, 0, SECTORS * 2048}, .stride = 2048, .sector = part};
    struct extent e;
    char name[NAME_CAP];
    memset(image, 0, sizeof image);
    memcpy(image + 16 * 2048, "\1CD001\1", 7);
    entry(image + 16 * 2048 + 156, "", 20, 2048, 1);
    entry(image + 20 * 2048, "PSX.EXE;1", 21, 4096, 0);
    assert(!iso_find(&iso, "PSX.EXE;1", &e) && e.lba == 21 && e.size == 4096);
    assert(iso_find(&iso, "SYSTEM.CNF;1", &e) == ISO_ABSENT);
    iso.image.size = 20 * 2048;                       /* a disc that cannot be read is another matter */
    assert(iso_find(&iso, "SYSTEM.CNF;1", &e) == -1);
    assert(!boot_parse("", name, sizeof name) && !strcmp(name, "PSX.EXE;1"));
    assert(!boot_parse("TCB = 4\r\nEVENT = 10\r\n", name, sizeof name) && !strcmp(name, "PSX.EXE;1"));
    assert(!boot_parse("TCB = 4\r\nBOOT = cdrom:\\A\\SLUS_000.01;1\r\n", name, sizeof name) && !strcmp(name, "A/SLUS_000.01;1"));
    assert(boot_parse("BOOT = cdrom:\r\n", name, sizeof name) == -1);
}
int main(void) {
    disc_tests();
    read_tests(2048, 0);
    read_tests(2352, 24);
    assert(boot(0x80010000u, 0x80000, 0, 0, 0x801ffff0u) == 1);
    assert(boot(0x00010000u, 0x80000, 0, 0, 0) == 1);
    assert(boot(0x80010000u, 0x1b0000, 0, 0, 0) == 1);
    assert(boot(0x80010000u, 0x1b0800, 0, 0, 0) == 0);              /* too large */
    assert(boot(0x80160000u, 0x77800, 0, 0, 0) == 2);               /* where the launcher is */
    assert(boot(0x80010000u, 0x80000, 0x801e0000u, 0x1000, 0) == 2);
    assert(boot(0x80160000u, 0x98800, 0, 0, 0) == 0);               /* too high */
    assert(boot(0x80010000u, 0x80000, 0x801f0000u, 0x9000, 0) == 0);
    assert(boot(0x80010000u, 0x80000, 0, 0, 0x80203ff0u) == 1);     /* not looked at */
    assert(boot(0x8000e800u, 0x5c800, 0, 0, 0) == 1 && boot(0x0000ea60u, 0x55000, 0, 0, 0) == 1);   /* in the kernel's free end */
    assert(boot(0x8000e000u, 0x5c800, 0, 0, 0) == 0);              /* over its tables */
    assert(boot(0x80010000u, 0x80002, 0, 0, 0) == 0);
    head[3] = 'Y';
    struct exe_header h; uint32_t load;
    assert(pv2_boot_header_parse(head, 0x100000, &h, &load) == -1);
    puts("core: batched reads, boot EXE limits OK");
    return 0;
}
