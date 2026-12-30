/* libcd_layout.c and libcd_detect.c data_callbacks on synthetic programs (no
 * game or library code): the list of detected functions is made up here. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../libcd_detect.c"
static uint32_t check_sum, direct_sum;   /* of the made-up console check below */
#define CONSOLE_CHECK check_sum
#define DIRECT_CHECK direct_sum
#include "../libcd_layout.c"

#define BASE 0x80020000u
#define AT(word) (BASE + 4u * (word))
static uint32_t img[73728];
static struct pv2_libcd_workspace dws;
static struct pv2_libcd_result det;
static struct pv2_layout_workspace ws;
static struct pv2_layout_result r;
static uint8_t hooked[PV2_LIBCD_NAMES];

static uint32_t jal(uint32_t word) { return 0x0c000000u | ((AT(word) >> 2) & 0x03ffffffu); }
static uint32_t lui(unsigned reg, uint32_t a) { return 0x3c000000u | reg << 16 | ((a + 0x8000u) >> 16); }
static uint32_t op(uint32_t code, unsigned reg, uint32_t a) { return code << 26 | reg << 21 | 2u << 16 | (a & 0xffffu); }   /* rt = v0 */
enum { ADDIU = 9, LH = 33, LW = 35, SB = 40, SW = 43, V0 = 2, A0 = 4, S0 = 16, JR_RA = 0x03e00008 };
static void function(uint16_t name, uint32_t word, uint16_t words) {
    dws.accepted[det.accepted_count++] = (struct pv2_libcd_accept){AT(word), name, words};
    det.address[name] = det.count[name]++ ? 0 : AT(word);
}
enum { INIT = 1000, CONTROL = 1020, SYNC = 1040, INTR = 1060, CW = 1090, FLUSH = 1150, SYNC2 = 1170, END = 1190 };
static void reset(void) {
    memset(img, 0, sizeof img); memset(&det, 0, sizeof det); memset(hooked, 0, sizeof hooked);
    function(PV2_LIBCD_CdInit, INIT, 20); function(PV2_LIBCD_CdControl, CONTROL, 20); function(PV2_LIBCD_CdSync, SYNC, 20);
    function(PV2_LIBCD_getintr, INTR, 30); function(PV2_LIBCD_CD_cw, CW, 60); function(PV2_LIBCD_CD_flush, FLUSH, 20);
    hooked[PV2_LIBCD_CdInit] = hooked[PV2_LIBCD_CdControl] = hooked[PV2_LIBCD_CdSync] = 1;
    hooked[PV2_LIBCD_CD_cw] = hooked[PV2_LIBCD_CD_flush] = 1;
    img[CW + 5] = jal(INTR); img[CW + 1] = img[INTR + 1] = 0x3c021f80u;   /* they use the hardware */
    img[10] = jal(INIT);
}
static uint32_t run(void) {
    const pv2_image im = {(const uint8_t *)img, sizeof img, BASE, 0, 0};
    pv2_libcd_layout(&im, &dws, &det, hooked, &ws, &r);
    return r.status;
}
static int calls(uint16_t name) {
    int n = 0;
    for (uint32_t i = 0; i < r.call_count; ++i) n += r.calls[i].name == name;
    return n;
}
static int replaced(uint16_t name) {
    int n = 0;
    for (uint32_t i = 0; i < r.hooked_count; ++i) n += r.hooked[i].name == name;
    return n;
}

/* Room at the address of `word`? */
static int room(uint32_t word) {
    for (uint32_t i = 0; i < r.range_count; ++i) if (AT(word) >= r.ranges[i].start && AT(word) < r.ranges[i].end) return 1;
    return 0;
}

int main(void) {
    const uint32_t inside = AT(CONTROL + 7);

    /* a part of libcd behind 256 KiB of data belongs to the start of the program, which loads over it later */
    enum { FAR = END + 0x10100 };
    for (int code = 0; code < 2; ++code) {
        reset(); function(PV2_LIBCD_CdSearchFile, FAR, 40); hooked[PV2_LIBCD_CdSearchFile] = 1; img[11] = jal(FAR);
        if (code) img[END + 0x2000] = JR_RA;   /* no data: functions of the game */
        assert(!run() && calls(PV2_LIBCD_CdSearchFile) == 1 && replaced(PV2_LIBCD_CdSearchFile) == 1);
        assert(room(INIT) && room(FAR + 5) == code);
    }

    /* one call: everything else is dead, the driver too */
    reset();
    assert(!run() && calls(PV2_LIBCD_CdInit) == 1 && replaced(PV2_LIBCD_CdSync) == 1 && !replaced(PV2_LIBCD_CD_cw));
    assert(r.dead_total == 4u * (FLUSH + 20 - INIT) && r.dead_ranges == 1);

    /* a store to a place inside a function: the place is taken, the function still replaced */
    img[20] = lui(A0, inside); img[21] = op(SW, A0, inside);
    assert(!run() && r.dead_ranges == 2 && r.dead_total == 4u * (FLUSH + 20 - INIT - 20) && replaced(PV2_LIBCD_CdControl) == 1);
    img[21] = op(ADDIU, A0, inside); assert(!run() && r.dead_ranges == 2);
    /* a load there, or an address between two instructions: numbers */
    img[21] = op(LW, A0, inside); assert(!run() && r.dead_ranges == 1);
    img[21] = op(ADDIU, A0, inside + 1u); assert(!run() && r.dead_ranges == 1);
    /* the register's value ends at a call, a saved register's does not */
    img[21] = jal(3000); img[23] = op(ADDIU, A0, inside); assert(!run() && r.dead_ranges == 1);
    img[20] = lui(S0, inside); img[23] = op(ADDIU, S0, inside); assert(!run() && r.dead_ranges == 2);
    /* ... and at the end of the function */
    img[21] = JR_RA; assert(!run() && r.dead_ranges == 1);

    /* the same out of a function that stays: an odd address is a number there, too */
    reset(); img[30] = jal(CW); assert(!run()); const uint32_t dead = r.dead_total;
    img[CW + 20] = lui(A0, inside); img[CW + 21] = op(ADDIU, A0, inside + 3u); assert(!run() && r.dead_total == dead);
    img[CW + 40] = lui(A0, AT(INTR) + 3u); img[CW + 41] = op(ADDIU, A0, AT(INTR) + 3u); assert(!run() && r.dead_total == dead);

    /* a program linked at the start of the memory without 0x80000000 (Sol Divide): there a word such as 0x00021080 is an
     * instruction as well as a place, and a program has more of them than there is room for places. One inside a function
     * counts only beside another one (a jump table), the function's entry always */
    reset(); pv2_libcd_layout_kuseg(1); hooked[PV2_LIBCD_CdControl] = 0; img[30] = lui(A0, AT(2000)); img[31] = op(LW, A0, AT(2000));
    for (uint32_t i = 0; i < 3; ++i) img[2000 + i] = AT(CONTROL + 5 + 3 * i) & 0x1fffffffu;
    assert(!run() && r.dead_ranges == 2);
    img[2001] = 0; assert(!run() && r.dead_ranges == 1);
    for (uint32_t i = 2000; i < 4096; i += 2) img[i] = AT(CONTROL + 5) & 0x1fffffffu;
    assert(!run() && r.dead_ranges == 1);
    img[2000] = AT(CONTROL) & 0x1fffffffu; assert(!run() && r.dead_ranges == 2);
    pv2_libcd_layout_kuseg(0); assert(!run());

    /* two copies of a function are both replaced */
    reset(); function(PV2_LIBCD_CdSync, SYNC2, 20); img[30] = jal(SYNC); img[32] = jal(SYNC2);
    assert(!run() && calls(PV2_LIBCD_CdSync) == 2 && replaced(PV2_LIBCD_CdSync) == 2);

    /* the driver: replaced where the program calls it, getintr below it stays dead */
    reset(); img[30] = jal(CW);
    assert(!run() && calls(PV2_LIBCD_CD_cw) == 1 && replaced(PV2_LIBCD_CD_cw) == 1 && !replaced(PV2_LIBCD_CD_flush));
    assert(r.sure_hooked == r.hooked_count);
    /* one that code outside of the program may call: it keeps an entry, behind the others */
    reset(); function(PV2_LIBCD_CD_initvol, SYNC2, 20); hooked[PV2_LIBCD_CD_initvol] = 1;
    assert(!run() && r.hooked_count == r.sure_hooked + 1 && r.hooked[r.sure_hooked].name == PV2_LIBCD_CD_initvol);
    img[30] = jal(SYNC2); assert(!run() && r.hooked_count == r.sure_hooked && replaced(PV2_LIBCD_CD_initvol) == 1);
    /* a pointer to it that live code uses: refused */
    reset(); img[2000] = AT(CW); img[30] = lui(A0, AT(2000)); img[31] = op(LW, A0, AT(2000));
    assert(run() == PV2_LAYOUT_LIVE_UNSUPPORTED);
    /* its jump table: used by itself only */
    reset(); img[2000] = AT(CW + 9); img[2001] = AT(CW + 12); img[CW + 20] = lui(A0, AT(2000)); img[CW + 21] = op(LW, A0, AT(2000));
    assert(!run() && !replaced(PV2_LIBCD_CD_cw) && r.dead_ranges == 1);
    img[30] = jal(CW); assert(!run() && replaced(PV2_LIBCD_CD_cw) == 1);
    /* a second driver: nobody can serve two */
    reset(); function(PV2_LIBCD_CD_cw, SYNC2, 20); img[30] = jal(CW);
    assert(run() == PV2_LAYOUT_LIVE_UNSUPPORTED || r.status == PV2_LAYOUT_AMBIGUOUS_HOOK);

    /* data that dead code alone uses is dead too: a text, a table of texts, a switch's table, 32 small numbers; what follows is not */
    {
        enum { TEXT = 2000, NAMES = 2100, SWITCH = 2200, NUMBERS = 2300, CODE = 4u * (FLUSH + 20 - INIT) };
        reset();
        memset(img + TEXT, 'a', 71); img[TEXT + 18] = 0x80012345u;                                  /* 72 bytes with the NUL */
        memset(img + TEXT + 40, 'b', 79); img[TEXT + 60] = 7;
        for (uint32_t i = 0; i < 20; ++i) { img[NAMES + i] = AT(TEXT + 40); img[SWITCH + i] = AT(CW + 30 + i); }
        img[NAMES + 20] = AT(TEXT + 60); img[SWITCH + 20] = AT(20);
        img[NUMBERS + 3] = img[NUMBERS + 9] = img[NUMBERS + 10] = 1; img[NUMBERS + 30] = 3;
        const uint32_t use[] = {TEXT, NAMES, SWITCH, NUMBERS};
        for (uint32_t i = 0; i < 4; ++i) { img[CW + 10 + 4 * i] = lui(A0, AT(use[i])); img[CW + 11 + 4 * i] = op(ADDIU, A0, AT(use[i])); }
        assert(!run() && r.dead_total == CODE + 72 + 80 + 80 + 80 + 128 && r.dead_ranges == 6);
        img[NUMBERS - 1] = 0x1f801803u; assert(!run() && r.dead_ranges == 5);                       /* behind the registers and an empty list */
        img[NUMBERS - 32] = 1; assert(!run() && r.dead_ranges == 6);                                /* which is none */
        img[NUMBERS - 1] = img[NUMBERS - 32] = 0;
        img[NUMBERS + 30] = 0; assert(!run() && r.dead_ranges == 5);                                 /* few numbers: variables */
        img[NUMBERS + 30] = 4; img[NUMBERS + 29] = 1; assert(!run() && r.dead_ranges == 5);          /* not all of them small */
        /* the program uses the table: its texts stay, too; a table's tail; a text */
        img[30] = lui(V0, AT(NAMES)); img[31] = op(ADDIU, V0, AT(NAMES)); assert(!run() && r.dead_total == CODE + 72 + 80);
        img[30] = lui(V0, AT(NAMES + 17)); img[31] = op(LW, V0, AT(NAMES + 17)); assert(!run() && r.dead_total == CODE + 72 + 68 + 80);
        img[30] = lui(V0, AT(TEXT)); img[31] = op(ADDIU, V0, AT(TEXT)); assert(!run() && r.dead_total == CODE + 80 + 80 + 80);
    }

    /* direct use of the CD controller: refused, but for a program that clears the index and the request register */
    reset(); img[30] = lui(1, 0x1f801800u); img[31] = op(SB, 1, 0x1f801800u); img[32] = lui(1, 0x1f801803u); img[33] = op(SB, 1, 0x1f801803u);
    img[31] &= ~(31u << 16); img[33] &= ~(31u << 16); assert(!run());
    img[33] |= 2u << 16; assert(run() == PV2_LAYOUT_CUSTOM_CD);                       /* sb v0 */
    img[33] = op(LW, 1, 0x1f801803u); assert(run() == PV2_LAYOUT_CUSTOM_CD);
    /* the same through libcd's table */
    reset(); for (uint32_t i = 0; i < 4; ++i) img[2000 + i] = 0x1f801800u + i;
    img[INTR + 1] = lui(V0, AT(2000)); img[INTR + 2] = op(LW, V0, AT(2000));
    img[30] = lui(V0, AT(2003)); img[31] = op(LW, V0, AT(2003)); img[33] = 0xa0400000u; assert(!run());
    img[34] = jal(3000); img[35] = 0xa0400000u; img[36] = 0xa0430000u; assert(!run());        /* v0 is gone after a call */
    img[34] = 0; assert(run() == PV2_LAYOUT_CUSTOM_CD);                                         /* sb v1,0(v0) */
    img[36] = 0; img[31] = op(LW, V0, AT(2002)); assert(run() == PV2_LAYOUT_CUSTOM_CD);         /* another register */
    img[31] = op(LW, V0, AT(2003)); img[33] = 0x90430000u; assert(run() == PV2_LAYOUT_CUSTOM_CD); /* it reads there */
    /* a half-word there is no pointer */
    img[31] = op(LH, V0, AT(2002)); assert(!run());
    /* its address: used, unless an index is added and half-words are read from there (libspu's table, less the index) */
    img[31] = op(ADDIU, V0, AT(2002)); img[33] = 0; img[34] = 0x00431021u; img[35] = 0;             /* addu v0,v0,v1 */
    for (uint32_t i = 32; i < 45; ++i) {
        img[36] = i << 26 | 2u << 21 | 3u << 16;
        assert(run() == (i == 33 || i == 37 || i == 41 ? 0u : PV2_LAYOUT_CUSTOM_CD));
    }
    img[34] = 0; img[36] = (uint32_t)LH << 26 | 2u << 21 | 3u << 16; assert(run() == PV2_LAYOUT_CUSTOM_CD);

    /* the check for modified consoles (made up: real entry and dispatch branch), recognised as a whole;
     * other code that uses the controller is refused, here and outside it */
    enum { CHECK = 3000 };
    reset(); for (uint32_t i = 0; i < CHECK_WORDS; ++i) img[CHECK + i] = 0x24020000u + i;
    img[CHECK] = 0x3c03bfc8u; img[CHECK + 1] = 0x9063ff52u; img[CHECK + 37] = 0x1040023au; img[CHECK + 100] = jal(10); img[CHECK + 101] = 0;
    img[CHECK + 200] = lui(1, 0x1f801800u); img[CHECK + 201] = op(LW, 1, 0x1f801800u);
    img[CHECK + 300] = lui(V0, AT(2000)); img[CHECK + 301] = op(LW, V0, AT(2000)); img[2000] = 0x1f801800u;
    check_sum = 2166136261u;
    for (uint32_t i = 0; i < CHECK_WORDS; ++i)
        check_sum = (check_sum ^ (i == 100 ? 3u : i < 2 || i == 200 || i == 201 || i == 300 || i == 301 ? img[CHECK + i] >> 16 : img[CHECK + i])) * 16777619u;
    assert(!run() && r.check_pc == AT(CHECK));
    img[CHECK + 100] = jal(20); assert(!run());                                                 /* linked elsewhere */
    img[CHECK + 400] ^= 1u; assert(run() == PV2_LAYOUT_CUSTOM_CD); img[CHECK + 400] ^= 1u;      /* changed */
    img[CHECK + 1] ^= 1u; assert(run() == PV2_LAYOUT_CUSTOM_CD); img[CHECK + 1] ^= 1u;          /* another address */
    img[60] = lui(1, 0x1f801800u); img[61] = op(LW, 1, 0x1f801800u); assert(run() == PV2_LAYOUT_CUSTOM_CD);
    img[60] = lui(V0, AT(2000)); img[61] = op(LW, V0, AT(2000)); assert(run() == PV2_LAYOUT_CUSTOM_CD);
    img[60] = img[61] = 0; assert(!run());

    /* Same dispatcher, four-word initialiser. Do not exempt any of the
     * next 23 words just because the other version has a longer prefix. */
    img[CHECK] = 0x24020001u; img[CHECK + 1] = 0; img[CHECK + 14] = 0x1040023au;
    direct_sum = 2166136261u;
    for (uint32_t i = 0; i < DIRECT_WORDS; ++i)
        direct_sum = (direct_sum ^ (i == 100 ? 3u : i == 200 || i == 201 || i == 300 || i == 301 ? img[CHECK + i] >> 16 : img[CHECK + i])) * 16777619u;
    assert(!run() && r.check_pc == AT(CHECK));
    img[CHECK + DIRECT_WORDS - 1] ^= 1; assert(run() == PV2_LAYOUT_CUSTOM_CD && !r.check_pc);
    img[CHECK + DIRECT_WORDS - 1] ^= 1;
    pv2_image short_image = {(const uint8_t *)(img + CHECK), 4u * DIRECT_WORDS, AT(CHECK), 0, 0};
    assert(find_check(&short_image, DIRECT_WORDS) == AT(CHECK));
    assert(!find_check(&short_image, DIRECT_WORDS - 1));
    img[CHECK + DIRECT_WORDS] = lui(1, 0x1f801800u);
    img[CHECK + DIRECT_WORDS + 1] = op(LW, 1, 0x1f801800u);
    assert(run() == PV2_LAYOUT_CUSTOM_CD);

    /* a function of the library that no signature covers calls getintr: that counts only if the program reaches it */
    enum { UNKNOWN = 1170, READ_SYNC = 1190 };
    reset(); function(PV2_LIBCD_CdReadSync, READ_SYNC, 20); hooked[PV2_LIBCD_CdReadSync] = 1;
    for (uint32_t i = 0; i < 20; ++i) img[UNKNOWN + i] = 0x24020001u;                             /* li v0,1: instructions */
    img[UNKNOWN + 4] = jal(INTR); img[UNKNOWN + 18] = JR_RA; img[UNKNOWN + 19] = 0;
    assert(!run() && replaced(PV2_LIBCD_CdReadSync) == 1);
    img[40] = jal(UNKNOWN); assert(run() == PV2_LAYOUT_LIVE_UNSUPPORTED);
    /* no function, for a word among them is no instruction: refused as before; next to the call: that is data, too */
    img[40] = 0; img[UNKNOWN + 13] = 0xffffffffu; assert(run() == PV2_LAYOUT_LIVE_UNSUPPORTED);
    img[UNKNOWN + 12] = 0xffffffffu; assert(!run());
    /* the same for one that is there twice, and is called only there */
    reset(); function(PV2_LIBCD_CdReadSync, READ_SYNC, 20); hooked[PV2_LIBCD_CdReadSync] = 1; function(PV2_LIBCD_CD_cw, 1210, 60);
    for (uint32_t i = 0; i < 20; ++i) img[UNKNOWN + i] = 0x24020001u;
    img[UNKNOWN + 4] = jal(CW); img[UNKNOWN + 18] = JR_RA; img[UNKNOWN + 19] = 0;
    assert(!run());
    img[40] = jal(UNKNOWN); assert(run());                                                          /* CD_cw, or getintr that it calls */

    /* CdDataCallback by libetc's DMACallback; li a0,3 of both assemblers */
    reset(); memset(&det, 0, sizeof det);
    for (uint32_t i = 50; i <= 110; i += 30) {
        img[i] = 0x27bdffe8u; img[i + 1] = 0xafbf0010u; img[i + 2] = 0x00802821u; img[i + 3] = jal(200); img[i + 4] = 0x24040003u;
    }
    img[83] = img[113] = jal(220); img[84] = 0x34040003u;
    img[200] = 0x3c028009u; img[201] = 0x8c425678u; img[202] = 0x27bdffe8u; img[203] = 0xafbf0010u; img[204] = 0x8c420004u;
    memcpy(img + 220, img + 200, 20); img[224] = 0x8c420008u;   /* InterruptCallback */
    const pv2_image im = {(const uint8_t *)img, sizeof img, BASE, sizeof img, 0};
    assert(!data_callbacks(&im, &dws, &det) && det.count[PV2_LIBCD_CdDataCallback] == 1 && det.address[PV2_LIBCD_CdDataCallback] == AT(50));
    img[83] = jal(200);
    memset(&det, 0, sizeof det);
    assert(!data_callbacks(&im, &dws, &det) && det.count[PV2_LIBCD_CdDataCallback] == 2 && det.accepted_count == 2 &&
           !det.address[PV2_LIBCD_CdDataCallback]);
    img[54] = 0x24040004u; memset(&det, 0, sizeof det);         /* DMACallback(4, f) */
    assert(!data_callbacks(&im, &dws, &det) && det.count[PV2_LIBCD_CdDataCallback] == 1 && det.address[PV2_LIBCD_CdDataCallback] == AT(80));
    puts("layout rule tests passed");
    return 0;
}
