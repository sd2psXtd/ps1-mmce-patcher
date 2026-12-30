/* image_facts.c on synthetic programs: kernel RAM use, BIOS call sites, file
 * names, the write range of modules (no game code involved; an image without
 * libcd calls stops after the layout check, so the parts are called directly). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../image_facts.c"

#define BASE 0x80020000u
static uint32_t img[4096];
static struct pv2_image_facts f;
static uint32_t jal(uint32_t to) { return 0x0c000000u | ((to >> 2) & 0x03ffffffu); }
static uint32_t j(uint32_t to) { return 0x08000000u | ((to >> 2) & 0x03ffffffu); }
static void stub(uint32_t at, uint32_t table, uint32_t fn) {
    img[at] = 0x240a0000u | table; img[at + 1] = 0x01400008u; img[at + 2] = 0x24090000u | fn;
}
static void reset(void) { memset(img, 0, sizeof img); memset(&f, 0, sizeof f); }
static uint32_t stubs_of(struct stub *s) { return find_stubs(img, 4096, s); }

int main(void) {
    struct stub s[STUBS];
    const struct pv2_program p = {(const uint8_t *)img, BASE, sizeof img, BASE, 1, 0, 0, 0};
    const pv2_image im = image_of(&p);

    /* no caller: the BIOS CD driver stays, no kernel RAM facts */
    reset(); stub(100, 0xa0, 0x72);
    kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.removes_cd_driver && !f.kernel_cuts);
    img[4000] = jal(BASE + 400);
    kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.removes_cd_driver && !f.kernel_cuts);
    /* own kernel RAM: a write (sw t1,-0x900(0xa0010000)), a read, and what is neither */
    img[10] = 0x3c08a001u; img[11] = 0xad09f700u;
    img[20] = 0x3c088001u; img[21] = 0x9109df08u;                       /* lbu */
    img[30] = 0x3c088001u; img[31] = 0x8d090010u;                       /* 0x80010010: the program */
    img[40] = 0x3c088000u; img[41] = 0x3508ff00u;                       /* 0x8000ff00: a mask */
    img[50] = 0x3c088000u; img[51] = 0x8d090100u;                       /* 0x80000100: BIOS tables */
    kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.kernel_cuts == 2 && f.kernel_cut[0].start == 0x8000f6c0u && f.kernel_cut[0].end == 0x8000f740u && !f.kernel_cut[0].exact &&
           f.kernel_cut[1].start == 0x8000dec8u && f.kernel_cut[1].exact);
    /* SysInitMemory(0xa000f000, 0x800), and a caller whose arguments do not resolve */
    reset(); stub(100, 0xa0, 0x72); img[50] = jal(BASE + 400);
    stub(200, 0xc0, 8);
    img[300] = 0x3c04a000u; img[301] = 0x3484f000u; img[302] = jal(BASE + 800); img[303] = 0x24050800u;
    kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x8000f000u && f.kernel_cut[0].end == 0x8000f800u && f.kernel_cut[0].exact && !f.heap_at);
    img[400] = jal(BASE + 800);
    kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.kernel_cuts == 2 && f.kernel_cut[1].start == 0x8000e000u && f.kernel_cut[1].end == 0x80010000u && !f.kernel_cut[1].exact);
    /* Sony's library makes new tables at 0xa000e800: the patcher keeps them where they are, so only those are cut out. Its size
     * comes from the numbers of threads that the callers of that function (word 290) pass; the largest counts */
    reset(); stub(100, 0xa0, 0x72); img[50] = jal(BASE + 400); stub(200, 0xc0, 8);
    img[290] = 0x27bdffe0u; img[300] = 0x3c04a000u; img[301] = 0x3484e800u; img[302] = jal(BASE + 800); img[303] = 0x24051000u;
    kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.heap_at == BASE + 1204 && f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x8000e000u && f.kernel_cut[0].end == 0x8000e300u && f.kernel_cut[0].exact);
    img[500] = jal(BASE + 1160); img[501] = 0x24050004u; img[510] = jal(BASE + 1160); img[511] = 0x24050008u; img[520] = jal(BASE + 1160); img[521] = 0x24050002u;
    f.kernel_cuts = f.heap_at = 0; kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.heap_at == BASE + 1204 && f.kernel_cuts == 1 && f.kernel_cut[0].end == 0x8000e900u);
    img[303] = 0x24050800u;   /* another size: not that function */
    f.kernel_cuts = f.heap_at = 0; kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.heap_at && f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x8000e800u && f.kernel_cut[0].end == 0x8000f000u);
    /* the file goes on behind the start of the heap: no place for our code there, unless the library's driver is there too */
    {
        static const uint32_t start[] = {0x3c1d8020u, 0x3c048002u, 0x34842000u, 0x3c05001cu, 0x0c008010u, 0};   /* sp 0x80200000, heap 0x80022000 */
        struct pv2_layout_result l = {.range_count = 3, .ranges = {{BASE + 0x100, BASE + 0x200}, {BASE + 0x1f00, BASE + 0x2100}, {BASE + 0x3000, BASE + 0x3100}}};
        reset(); memcpy(img, start, sizeof start);
        leave_exchanged_part(&im, BASE, BASE + 0x2500, &l); assert(l.ranges[1].end == BASE + 0x2100);
        leave_exchanged_part(&im, BASE, 0, &l); assert(l.ranges[1].end == BASE + 0x2100);
        leave_exchanged_part(&im, BASE, BASE + 0x1000, &l);
        assert(l.ranges[0].end == BASE + 0x200 && l.ranges[1].start == BASE + 0x1f00 && l.ranges[1].end == BASE + 0x2000 && l.ranges[2].start == l.ranges[2].end);
    }
    /* the program copies its data in place again and goes to its start: no place for our code there. A copy to elsewhere does not count */
    {
        struct pv2_layout_result l = {.range_count = 2, .ranges = {{BASE + 0x100, BASE + 0x200}, {BASE + 0x1f00, BASE + 0x2100}}};
        reset(); img[50] = 0x3c040000u | (BASE + 0x2000) >> 16; img[51] = 0x34842000u; img[52] = jal(BASE + 800); img[53] = 0x24066000u;
        leave_renewed_part(&im, img, 4096, BASE + 0x400, &l); assert(l.ranges[1].end == BASE + 0x2100);   /* does not go there */
        img[54] = jal(BASE + 0x400); img[50] = 0x3c04801fu;
        leave_renewed_part(&im, img, 4096, BASE + 0x400, &l); assert(l.ranges[1].end == BASE + 0x2100);
        img[50] = 0x3c040000u | BASE >> 16;
        leave_renewed_part(&im, img, 4096, BASE + 0x400, &l);
        assert(l.ranges[0].end == BASE + 0x200 && l.ranges[1].start == BASE + 0x1f00 && l.ranges[1].end == BASE + 0x2000);
    }
    /* the other forms of a stub: and t2; ori t2; and t1; then jr and ori t1, or the other way round */
    reset(); stub(100, 0xa0, 0x72); img[50] = jal(BASE + 400);
    img[200] = 0x01405024u; img[201] = 0x354a00c0u; img[202] = 0x01204824u; img[203] = 0x35290008u; img[204] = 0x01400008u;
    img[300] = 0x3c04a000u; img[301] = 0x3484f000u; img[302] = jal(BASE + 800); img[303] = 0x24050800u;
    kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x8000f000u && f.kernel_cut[0].end == 0x8000f800u && f.kernel_cut[0].exact);
    /* it allocates kernel memory: from its own heap; from the BIOS's, behind the tables */
    img[400] = 0x01405024u; img[401] = 0x354a00b0u; img[402] = 0x01204824u; img[403] = 0x01400008u; img[404] = 0x35290000u;
    img[500] = jal(BASE + 1600);
    f.kernel_cuts = 0; kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x8000f000u);
    img[302] = 0;
    f.kernel_cuts = 0; kernel_use(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x8000e000u && f.kernel_cut[0].end == 0x80010000u && !f.kernel_cut[0].exact);
    /* a timer's handler (word 700) runs with the kernel's $gp: what it and the function it calls (800) reach through $gp,
     * 0x39c to 0x5d0 from there. Passed to OpenEvent directly, then through a function around it (900) */
    for (int through = 0; through < 2; ++through) {
        reset(); f.removes_cd_driver = 1; stub(200, 0xb0, 8);
        img[700] = 0x27bdffe8u; img[701] = jal(BASE + 3200); img[703] = 0x8f82039cu; img[704] = 0x03e00008u; img[705] = 0x27bd0018u; img[706] = 0xaf820700u;
        img[800] = 0x24020001u; img[801] = 0x03e00008u; img[800] = 0x8f820564u; img[802] = 0xaf8205d0u;
        if (!through) { img[300] = 0x3c078002u; img[302] = jal(BASE + 800); img[303] = 0x24e70000u | 2800u; }
        else {
            img[900] = 0x27bdffe0u; img[901] = jal(BASE); img[902] = 0x00808021u; img[904] = jal(BASE + 800); img[905] = 0x02003821u;   /* move s0,a0; move a3,s0 */
            img[300] = 0x3c028002u; img[301] = 0x24440000u | 2800u; img[302] = jal(BASE + 3600);
        }
        kernel_use(&im, img, 4096, s, stubs_of(s), &f);
        assert(f.kernel_cuts == 2 && f.kernel_cut[0].start == 0x8000f7d0u && f.kernel_cut[0].end == 0x8000f810u && f.kernel_cut[0].exact &&
               f.kernel_cut[1].start == 0x8000f9a0u && f.kernel_cut[1].end == 0x8000fa50u);
        /* no address of code; one that sets $gp itself; a table that is zero in the file; a handler that comes from memory */
        f.kernel_cuts = 0; img[through ? 301 : 303] ^= 2u;
        kernel_use(&im, img, 4096, s, stubs_of(s), &f);
        assert(!f.kernel_cuts);
        img[through ? 301 : 303] ^= 2u; img[700] = 0x3c1c8002u;
        kernel_use(&im, img, 4096, s, stubs_of(s), &f);
        assert(!f.kernel_cuts);
        img[700] = 0;
        kernel_use(&im, img, 4096, s, stubs_of(s), &f);
        assert(!f.kernel_cuts);
        img[700] = 0x27bdffe8u; img[through ? 905 : 303] = 0x8e070000u;
        kernel_use(&im, img, 4096, s, stubs_of(s), &f);
        assert(!f.kernel_cuts);
    }
    /* an element of the kernel's chain of interrupts (word 1000): its handler there from the start, then stored by the program */
    for (int stored = 0; stored < 2; ++stored) {
        reset(); f.removes_cd_driver = 1; stub(200, 0xc0, 2);
        img[300] = 0x3c058002u; img[302] = jal(BASE + 800); img[303] = 0x24a50000u | 4000u;   /* a1 */
        img[700] = 0x8f8200d8u; img[704] = 0x03e00008u; img[705] = 0xaf8200d8u;
        if (!stored) img[1002] = BASE + 2800;
        else { img[400] = 0x3c0e8002u; img[401] = 0x25ce0000u | 2800u; img[402] = 0x3c018002u; img[403] = 0xac2e0000u | 4004u; img[404] = 0x3c0e1234u; }
        kernel_use(&im, img, 4096, s, stubs_of(s), &f);
        assert(f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x8000f510u && f.kernel_cut[0].end == 0x8000f550u && f.kernel_cut[0].exact);
        f.kernel_cuts = 0; img[stored ? 402 : 300] ^= 1u;   /* another element */
        kernel_use(&im, img, 4096, s, stubs_of(s), &f);
        assert(!f.kernel_cuts);
    }
    /* stubs one behind the other: the function number of the one before is not theirs */
    reset(); stub(100, 0xa0, 0x51); stub(103, 0xb0, 0x51); stub(106, 0xc0, 8); stub(109, 0xb0, 0);
    assert(stubs_of(s) == 3 && s[0].at == 100 && s[0].fn == 0x51u && s[1].at == 106 && s[1].table == 0xc0u && s[2].at == 109 && !s[2].fn);
    /* more cuts than fit: everything */
    reset();
    for (uint32_t i = 0; i <= PV2_FACTS_KERNEL_CUTS; ++i) kernel_cut(&f, 0x80009000u + i * 64u, 0x80009040u + i * 64u, 0);
    assert(f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x80000000u && f.kernel_cut[0].end == 0x80010000u);

    /* the kernel's thread table: li t0,0x100; lw v1,0x10(t0); sw a2,0x94(v1); or lui, lw 0x110 */
    reset(); img[10] = 0x24080100u; img[20] = 0x8d030010u;
    assert(!thread_table(img, 4096));
    img[36] = 0xac660094u;
    assert(thread_table(img, 4096));
    img[10] = 0x24080200u;
    assert(!thread_table(img, 4096));
    img[10] = 0x3c088000u; img[20] = 0x8d030110u;
    assert(thread_table(img, 4096));
    img[10] = 0x3c088001u;
    assert(!thread_table(img, 4096));

    /* LoadExec (jal, j) and the stub of _96_init; not from replaced code */
    reset(); stub(100, 0xa0, 0x71);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.exec_sites && !f.cd_init[0]);
    img[500] = jal(BASE + 400); img[501] = 0; img[510] = jal(BASE + 400);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.exec_sites && f.cd_init[0] == BASE + 400 && !f.cd_init[1]);
    f.cd_init[0] = 0; f.layout.range_count = 1; f.layout.ranges[0].start = BASE + 2000; f.layout.ranges[0].end = BASE + 2044;
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.cd_init[0]);
    stub(110, 0xa0, 0x51); img[600] = jal(BASE + 440); img[610] = j(BASE + 440); img[700] = jal(BASE + 440);
    f.layout.range_count = 1; f.layout.ranges[0].start = BASE + 2800; f.layout.ranges[0].end = BASE + 2900;
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.exec_sites == 2 && f.exec_site[0] == BASE + 2400 && f.exec_site[1] == BASE + 2440 && f.cd_init[0] == BASE + 400);
    /* code with stubs of its own that runs elsewhere, 0x4000 below */
    reset(); f.layout.range_count = 0; f.copied_loader = 0; f.cd_init[0] = f.cd_init[1] = 0;
    stub(620, 0xa0, 0x51); stub(624, 0xa0, 0x71); stub(628, 0xa0, 0x72);
    img[600] = jal(BASE + 2512 - 0x4000); img[602] = jal(BASE + 2496 - 0x4000); img[610] = jal(BASE + 2480 - 0x4000);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.copied_loader && !f.exec_sites && f.cd_init[0] == BASE + 2496 && !f.cd_init[1]);
    img[600] = img[602] = 0; f.cd_init[0] = 0;   /* a jump to nowhere */
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.copied_loader && !f.cd_init[0]);
    img[602] = jal(BASE + 2496); img[610] = jal(BASE + 2480);   /* where it is */
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.copied_loader && f.exec_sites == 1 && f.cd_init[0] == BASE + 2496);
    f.cd_init[0] = 0;
    /* a program that starts others with BIOS Exec, and may be returned to */
    reset(); stub(100, 0xa0, 0x43);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.starts_programs);
    img[500] = jal(BASE + 400);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.starts_programs && !f.exec_sites && f.exec_stub == BASE + 400);
    img[100] = 0x3c0a0000u; img[101] = 0x354a00a0u; img[102] = 0x01400008u; img[103] = 0x24090043u; f.exec_stub = 0;   /* a stub of another form */
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.exec_stub);
    /* goes back to the caller of Exec by itself */
    {
        static const uint32_t back[] = {0x24020001u, 0x8c9f0034u, 0x8c9d0028u, 0x8c9e002cu, 0x8c9c0030u, 0x03e00008u, 0x8c900038u};
        reset(); assert(!own_return(&im, img, 4096));
        memcpy(img + 700, back, sizeof back); assert(own_return(&im, img, 4096) == BASE + 2800);
        img[706] = 0; assert(!own_return(&im, img, 4096));
        img[706] = back[6]; img[700] = 0; assert(!own_return(&im, img, 4096));
        reset(); memcpy(img + 4091, back, 20); assert(!own_return(&im, img, 4096));   /* cut off at the end */
    }
    /* LoadTest: its stub, once for all calls, and only if somebody calls it */
    reset(); f.exec_sites = 0; stub(100, 0xa0, 0x41); stub(110, 0xa0, 0x42);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.exec_sites);
    img[500] = jal(BASE + 400); img[510] = jal(BASE + 400); img[520] = jal(BASE + 440);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.exec_sites == 2 && f.exec_function[0] == 0x41u && f.exec_site[0] == BASE + 400 && f.exec_function[1] == 0x42u && f.exec_site[1] == BASE + 2080);
    /* Load and Exec without stubs, for a copy of the code elsewhere */
    reset(); img[500] = 0x240a00a0u; img[501] = 0x0140f809u; img[502] = 0x24090042u;
    img[509] = 0x240a00a0u; img[510] = 0x0140f809u;
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.exec_sites);
    img[511] = 0x24090043u;
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.exec_sites == 1 && f.exec_function[0] == 0x43u && f.exec_site[0] == BASE + 2004);
    /* SetConf in use: the kernel's tables may grow */
    reset(); stub(100, 0xa0, 0x9c);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(!f.kernel_cuts);
    img[500] = jal(BASE + 400);
    exec_sites(&im, img, 4096, s, stubs_of(s), &f);
    assert(f.kernel_cuts == 1 && f.kernel_cut[0].start == 0x8000e000u && f.kernel_cut[0].end == 0x80010000u && !f.exec_sites);

    /* CdInit (word 0) calls CdReset (100), that CD_init (200): puts (300), ResetCallback (400) */
    reset(); img[2] = jal(BASE + 400); img[8] = img[108] = img[240] = img[310] = 0x03e00008u;
    img[104] = jal(BASE + 800); img[210] = jal(BASE + 1200); img[230] = jal(BASE + 1600);
    assert(!reset_callback(&im, BASE, 2));
    img[400] = 0x3c028002u; img[401] = 0x8c421000u; img[402] = 0x27bdffe8u; img[403] = 0xafbf0010u; img[404] = 0x8c42000cu;
    assert(reset_callback(&im, BASE, 2) == BASE + 1600 && !reset_callback(&im, BASE, 1));
    img[404] = 0x8c420004u;   /* another entry of the table: DMACallback */
    assert(!reset_callback(&im, BASE, 2));

    /* the same with zeros between that are not in memory (image.h): calls from both sides, stubs behind */
    {
        enum { AT = 1024, HOLE = 2048 };
        static uint32_t cut[4096 - HOLE];
        reset(); stub(3500, 0xa0, 0x71); stub(3510, 0xa0, 0x51); stub(3520, 0xa0, 0x72); stub(3530, 0xc0, 8);
        img[300] = jal(BASE + 14000); img[310] = j(BASE + 14040); img[320] = jal(BASE + 14080);
        img[3600] = jal(BASE + 14000); img[3610] = jal(BASE + 14040);
        img[3620] = 0x3c04a000u; img[3621] = 0x3484e800u; img[3622] = jal(BASE + 14120); img[3623] = 0x24051000u;
        for (uint32_t i = 0; i < 4096 - HOLE; ++i) cut[i] = img[i < AT ? i : i + HOLE];
        const struct pv2_program c = {(const uint8_t *)cut, BASE, sizeof img, BASE, 1, 0, 4 * AT, 4 * HOLE};
        const pv2_image ci = image_of(&c);
        static struct pv2_image_facts g;
        memset(&g, 0, sizeof g);
        kernel_use(&im, img, 4096, s, stubs_of(s), &f); exec_sites(&im, img, 4096, s, stubs_of(s), &f);
        const uint32_t n = find_stubs(cut, 4096 - HOLE, s);
        kernel_use(&ci, cut, 4096 - HOLE, s, n, &g); exec_sites(&ci, cut, 4096 - HOLE, s, n, &g);
        assert(n == 4 && f.exec_sites == 2 && f.exec_site[1] == BASE + 14440 && f.cd_init[0] == BASE + 14000 && f.removes_cd_driver && f.kernel_cuts == 1);
        assert(!memcmp(&f, &g, sizeof f));
    }
    /* too many stubs are reported, not dropped */
    reset(); for (uint32_t i = 0; i <= STUBS; ++i) stub(100 + 4 * i, 0xa0, 0x51);
    assert(stubs_of(s) == STUBS + 1u);

    /* no start-up code: may write everywhere; an overlay from its text, or from the lowest address it builds */
    reset(); assert(writes_from(&p, &im, img, 4096) == 0x80010000u);
    img[0] = 0x3c1c8002u; img[1] = 0x279c1000u; img[2] = j(BASE + 64);
    assert(pv2_overlay_entry(&p) && writes_from(&p, &im, img, 4096) == BASE);
    img[40] = 0x3c028002u; img[41] = 0xac40f004u;   /* sw zero,-0xffc(0x80020000) */
    assert(writes_from(&p, &im, img, 4096) == 0x8001f004u);

    /* libds: the driver's two callback variables from the calls through them, the ready one first */
    reset();
    img[60] = 0x3c028009u; img[61] = 0x8c425a64u; img[63] = 0x0040f809u;   /* lui v0; lw v0,0x5a64(v0); jalr v0 */
    img[70] = 0x3c028009u; img[71] = 0x8c425a60u; img[73] = 0x0040f809u;
    assert(callback_slots(&im, BASE + 200) == 0x80095a60u);
    img[71] = 0x8c425a68u; assert(!callback_slots(&im, BASE + 200));
    img[71] = 0x8c425a60u; img[66] = 0x03e00008u; assert(!callback_slots(&im, BASE + 200));
    /* what CdSyncCallback keeps its argument in, and whether code that stays makes that address */
    static struct pv2_libcd_result own;
    static struct pv2_layout_result dead;
    reset();
    img[60] = 0x3c028009u; img[61] = 0x8c425a60u; img[62] = 0x3c018009u; img[63] = 0x03e00008u; img[64] = 0xac245a60u;   /* lui at; jr ra; sw a0,(at) */
    own.address[PV2_LIBCD_CdSyncCallback] = BASE + 240;
    assert(!kept_in(&im, &own, PV2_LIBCD_CdSyncCallback));
    own.count[PV2_LIBCD_CdSyncCallback] = 1;
    assert(kept_in(&im, &own, PV2_LIBCD_CdSyncCallback) == 0x80095a60u);
    dead.range_count = 1; dead.ranges[0].start = BASE + 240; dead.ranges[0].end = BASE + 260;
    assert(!named(&im, img, 4096, &dead, 0x80095a60u));                     /* only libcd itself, which goes */
    img[300] = 0x3c088009u; img[303] = 0xad005a60u;
    assert(named(&im, img, 4096, &dead, 0x80095a60u) && !named(&im, img, 4096, &dead, 0x80095a64u));
    /* ... and DsRead's busy word */
    reset(); assert(!ds_reading(img, 4096));
    img[500] = 0x3c10800au; img[501] = 0x2610c0d0u;                         /* s0 = 0x8009c0d0 */
    img[510] = 0xae02ffe0u; img[511] = 0xae13ffe4u; img[512] = 0x1640000au; img[513] = 0xae14ffe8u;
    assert(ds_reading(img, 4096) == 0x8009c0d0u);
    img[511] = 0; assert(!ds_reading(img, 4096));

    /* the movie library's second callback: what CdRead2 passes to CdDataCallback, not what it passes to others */
    static struct pv2_libcd_result found;
    reset();
    img[100] = 0x27bdffe0u; img[101] = 0x3c048002u; img[102] = 0x24840400u; img[103] = jal(BASE + 1200);   /* a0 = BASE + 0x400 */
    img[105] = 0x3c048002u; img[106] = 0x24840800u; img[107] = jal(BASE + 1600); img[110] = 0x03e00008u;
    found.address[PV2_LIBCD_CdRead2] = BASE + 400; found.address[PV2_LIBCD_CdDataCallback] = BASE + 1200;
    assert(!data_ready(&im, &found));
    found.count[PV2_LIBCD_CdRead2] = found.count[PV2_LIBCD_CdDataCallback] = 1;
    assert(data_ready(&im, &found) == BASE + 0x400u);
    img[102] = 0; assert(!data_ready(&im, &found));                         /* half an address */
    img[104] = 0x24840400u; assert(data_ready(&im, &found) == BASE + 0x400u); /* in the delay slot */
    img[101] = 0x3c040002u; assert(data_ready(&im, &found) == BASE + 0x400u); /* KUSEG */
    img[101] = 0x3c048003u; assert(!data_ready(&im, &found));               /* not in the program */
    img[101] = 0x3c048002u; img[102] = 0x03e00008u; assert(!data_ready(&im, &found));   /* behind its end */

    /* a function that takes a sector onto its stack: itself, or through one that only passes it on */
    static struct pv2_layout_result calls;
    reset();
    const uint32_t word = (BASE - 0x80000000u) / 4u;
    calls.call_count = 1; calls.calls[0] = (struct pv2_layout_call){word + 220u, 0, PV2_LIBCD_CdGetSector};
    img[200] = 0x27bdf6b8u; img[210] = 0x03e00008u; img[220] = jal(BASE + 8000);   /* 2376 bytes; one return in the middle */
    assert(sector_frame(&im, img, 4096, &calls) == 2376u);
    img[200] = 0x27bdf6bcu; assert(sector_frame(&im, img, 4096, &calls) == 2376u);   /* 2372: in eights */
    img[200] = 0; img[221] = 0x27bdf6b8u; assert(sector_frame(&im, img, 4096, &calls) == 2376u);   /* the delay slot */
    img[221] = 0; img[200] = 0x27bdfc00u; assert(!sector_frame(&im, img, 4096, &calls));   /* 1 KiB: no sector */
    img[200] = 0x27bdefd0u; assert(!sector_frame(&im, img, 4096, &calls));   /* more than libetc's stack has: no callback */
    img[200] = 0x27bdf6b8u; calls.calls[0].name = PV2_LIBCD_CdControl; assert(!sector_frame(&im, img, 4096, &calls));
    calls.calls[0].name = PV2_LIBCD_CD_getsector2;
    img[200] = 0x27bdffe8u; assert(!sector_frame(&im, img, 4096, &calls));
    img[300] = 0x27bdf7c0u; img[310] = jal(BASE + 800); assert(sector_frame(&im, img, 4096, &calls) == 2112u);
    img[310] = jal(BASE + 792); assert(sector_frame(&im, img, 4096, &calls) == 2112u);   /* two words before its frame */
    img[310] = jal(BASE + 804); assert(!sector_frame(&im, img, 4096, &calls));
    calls.calls[0].word = word; img[1] = 0; assert(!sector_frame(&im, img, 4096, &calls));   /* no frame up to the start */

    /* CdRead asked for whole sectors: the mode is a constant, in the delay slot or before the call */
    calls.calls[0] = (struct pv2_layout_call){word + 220u, 0, PV2_LIBCD_CdRead};
    img[221] = 0x240600e8u; assert(whole_reads(&im, &calls));                 /* li a2,0xe8 */
    img[221] = 0x34060010u; assert(whole_reads(&im, &calls));                 /* ori; CdlModeSize0 */
    img[221] = 0x24060080u; assert(!whole_reads(&im, &calls));
    img[221] = 0x34c60160u; assert(whole_reads(&im, &calls));                 /* ori a2,a2: added to what is there */
    img[221] = 0x34c60080u; assert(!whole_reads(&im, &calls));
    img[221] = 0x24050020u; assert(!whole_reads(&im, &calls));                /* another argument */
    img[215] = 0x240600a0u; assert(whole_reads(&im, &calls));
    img[218] = 0x00003021u; assert(!whole_reads(&im, &calls));                /* move a2,zero after it */
    img[218] = 0x8fa60010u; assert(!whole_reads(&im, &calls));                /* from memory: not known */
    img[218] = 0; calls.calls[0].name = PV2_LIBCD_CdRead2; assert(!whole_reads(&im, &calls));

    /* temporary registers kept over a call */
    reset(); img[100] = jal(BASE - 4u); img[102] = 0x8de40000u;               /* lw a0,(t7) */
    assert(!kept_temps(&im, img, 4096));                                      /* no function there: data */
    img[100] = jal(BASE + 800u); assert(kept_temps(&im, img, 4096) == 1);
    img[102] = 0x8c8f0000u; img[103] = 0x01e02021u; assert(!kept_temps(&im, img, 4096));       /* lw t7 first */
    img[102] = 0x3c0f8001u; assert(!kept_temps(&im, img, 4096));                               /* lui t7 */
    img[102] = 0x480f0000u; assert(!kept_temps(&im, img, 4096));                               /* mfc2 t7 */
    img[102] = 0; assert(kept_temps(&im, img, 4096) == 1);
    img[103] = 0xac8f0000u; assert(kept_temps(&im, img, 4096) == 1);                           /* sw t7 */
    img[103] = 0xc88f0000u; assert(!kept_temps(&im, img, 4096));                               /* lwc2 */
    img[103] = 0x03e00008u; img[104] = 0x01e02021u; assert(!kept_temps(&im, img, 4096));       /* jr ra */
    img[103] = 0x10400003u; assert(!kept_temps(&im, img, 4096));                               /* a branch */
    img[103] = 0x4fe00000u; assert(!kept_temps(&im, img, 4096));                          /* no instruction */
    img[103] = 0x02802021u; img[104] = 0; assert(!kept_temps(&im, img, 4096));                 /* s4 */
    img[103] = 0x01402021u; assert(!kept_temps(&im, img, 4096));                               /* t2: libcd does use it */

    /* a whole run: no libcd */
    static struct pv2_libcd_workspace dws; static struct pv2_layout_workspace lws; static uint8_t hooked[PV2_LIBCD_NAMES];
    pv2_image_facts(&p, hooked, &dws, &lws, &f);
    assert(f.status == PV2_FACTS_NO_CALLS);
    puts("image facts tests passed");
    return 0;
}
