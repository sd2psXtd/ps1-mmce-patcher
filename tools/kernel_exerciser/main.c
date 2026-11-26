/* Kernel RAM exerciser (investigation only): drives the BIOS memory-card
 * file system and pad driver so the kernel RAM survey also sees the buffers
 * those use. One asm stub per BIOS function (start.S). */
#include <stdint.h>
void exit_critical(void);
int init_pad(void *, int, void *, int); int start_pad(void); int init_card(int); int start_card(void);
int bu_init(void); int k_open(const char *, int); int k_read(int, void *, int); int k_write(int, const void *, int);
int k_close(int); int first_file(const char *, void *); int next_file(void *); int k_erase(const char *);
int k_printf(const char *, ...);

static uint8_t pad1[34], pad2[34], block[8192], dir[40];

static void wait(unsigned n) { for (volatile unsigned i = 0; i < n * 20000u; ++i) { } }

int main(void) {
    exit_critical();
    init_pad(pad1, 34, pad2, 34);           /* InitPad */
    start_pad();                  /* StartPad */
    init_card(1);                  /* InitCard(pad_enable) */
    start_card();                  /* StartCard */
    bu_init();                  /* _bu_init */
    for (unsigned round = 0; round < 6; ++round) {
        for (unsigned i = 0; i < sizeof block; ++i) block[i] = (uint8_t)(i + round);
        int fd = k_open("bu00:PV2KSURVEY", 0x200 | (1 << 16));   /* create, 1 block */
        if (fd < 0) fd = k_open("bu00:PV2KSURVEY", 2);             /* exists: open write */
        int w = fd >= 0 ? k_write(fd, block, sizeof block) : -1;
        if (fd >= 0) k_close(fd);
        fd = k_open("bu00:PV2KSURVEY", 1);
        int r = fd >= 0 ? k_read(fd, block, sizeof block) : -1;
        if (fd >= 0) k_close(fd);
        int files = 0;
        if (first_file("bu00:*", dir)) { ++files; while (next_file(dir)) ++files; }
        int e = k_erase("bu00:PV2KSURVEY");                       /* erase */
        k_printf("KSURVEY round w=%d\n", w);
        k_printf("KSURVEY round r=%d\n", r);
        k_printf("KSURVEY round files=%d\n", files);
        k_printf("KSURVEY round erase=%d\n", e);
        wait(50);
    }
    k_printf("KSURVEY done %d\n", 0);
    return 0;
}
