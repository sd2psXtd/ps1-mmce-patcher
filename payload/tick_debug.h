/* What a test build measures and reports in the VBlank tick (irq_work in mmce_pipe.c, the only place that includes this).
 * In a release build all of it is nothing: macros, because the compiler leaves some 80 bytes behind for empty functions.
 *
 * The reports are lines of text for the card's USB serial port (debug_line). bench/sersum.py reads them, so their
 * letters are an interface. The switches, for PV2_PAYLOAD_DEFINES:
 *   PV2_DEBUG        once a second: where the program is, CD commands, the state of the reads, bursts
 *   PV2_DEBUG_MORE   with it: the cost of transfers, events of the stream
 *   PV2_PEEK1 ... 4  with that: words of the program at these addresses
 *   PV2_DBG_FIRE     with PV2_DEBUG: why a ready event could not be told
 *   PV2_DBG_PAD      time left to the controller; counted always, reported with PV2_DEBUG
 *   PV2_DBG_SOUND    every 64 VBlanks: sectors of sound; 2: each of them
 *   PV2_DBG_MOVIE    every 64 VBlanks: frames of a film */
#ifndef PV2_TICK_DEBUG_H
#define PV2_TICK_DEBUG_H

#ifdef PV2_STATS
static volatile uint32_t irq_dbg_last, irq_dbg_est;
static void debug_step(uint16_t lines, unsigned steps_left, uint32_t limit, uint32_t bytes, unsigned clock, int full, int spin) {
    ++pv2_idle_stats.irq_steps;
    irq_dbg_last = ((uint32_t)steps_left << 16) | lines;
    irq_dbg_est = ((uint32_t)xfer_lpk << 16) | (limit & 0xfffu) | ((uint32_t)(bytes >> 8) << 12) | ((uint32_t)clock << 31) |
                  ((uint32_t)(full && !spin) << 30) | ((uint32_t)spin << 29);
}
#endif
#ifdef PV2_DBG_PAD   /* VBlanks with a pad or card still selected; ticks that ended less than 64 lines before the next VBlank; the longest tick */
static volatile uint32_t pv2_dbg_pad_sel, pv2_dbg_pad_late, pv2_dbg_pad_max;
#endif
#ifdef PV2_DBG_MOVIE
extern volatile uint16_t pv2_dbg_movie[10];
extern volatile uint32_t pv2_dbg_lap[4];
#endif
#if defined(PV2_DEBUG) || defined(PV2_DBG_MOVIE) || defined(PV2_DBG_SOUND)
/* Sends the line that ends before `end` (a space, by debug_hex). Returns where the next one begins. */
static char *debug_send(char *line, char *end) {
    end[-1] = 0;
    (void)debug_line(line);
    return line;
}
#endif

#ifdef PV2_DBG_PAD
#define DEBUG_TICK_BEGINS() do { if (CTRL & 2) ++pv2_dbg_pad_sel; } while (0)
#else
#define DEBUG_TICK_BEGINS() do { } while (0)
#endif

/* May a ready event be told now? If not, why: four 8-bit counters, PC, read pump, SIO select, SIO interrupt. */
#ifdef PV2_DBG_FIRE
#define DEBUG_MAY_FIRE(may_fire, game_pc) do { \
        if (!(may_fire)) pv2_dbg_mf += (!(game_pc) ? 1u : 0u) | (read_pumping ? 0x100u : 0u) | ((CTRL & 2) ? 0x10000u : 0u) | \
                                       ((R16(0xbf801074) & 0x80) ? 0x1000000u : 0u); \
    } while (0)
#else
#define DEBUG_MAY_FIRE(may_fire, game_pc) do { } while (0)
#endif

#if defined(PV2_DBG_PAD) || defined(PV2_DBG_MOVIE)
static void debug_tick_ends(uint16_t start, unsigned clock, uint32_t frame) {
    const uint32_t used = (uint16_t)(T1_COUNT - start);
    (void)clock; (void)frame;
#ifdef PV2_DBG_MOVIE
    pv2_dbg_movie[3] = (uint16_t)(pv2_dbg_movie[3] + used);
#endif
#ifdef PV2_DBG_PAD
    if (clock && used + 64u > frame) ++pv2_dbg_pad_late;
    if (clock && used > pv2_dbg_pad_max) pv2_dbg_pad_max = used;
#endif
}
#define DEBUG_TICK_ENDS(start, clock, frame) debug_tick_ends(start, clock, frame)
#else
#define DEBUG_TICK_ENDS(start, clock, frame) do { } while (0)
#endif

#ifdef PV2_DEBUG_MORE
static void debug_report_more(char *line) {
    extern int cd_stream_location(void);
    char *q = line;   /* transport profile, cumulative */
    q = debug_hex(q, "pb", pv2_prof_pb);
    q = debug_hex(q, "pl", pv2_prof_pl);
    q = debug_hex(q, "tc", pv2_prof_tc);
    q = debug_hex(q, "tl", pv2_prof_tl);
    q = debug_hex(q, "db", delivered.bytes);
    q = debug_send(line, q);
#ifdef PV2_PEEK1
#ifndef PV2_PEEK2
#define PV2_PEEK2 PV2_PEEK1
#endif
#ifndef PV2_PEEK3
#define PV2_PEEK3 PV2_PEEK1
#endif
#ifndef PV2_PEEK4
#define PV2_PEEK4 PV2_PEEK1
#endif
    q = debug_hex(q, "k1", R32(PV2_PEEK1));
    q = debug_hex(q, "k2", R32(PV2_PEEK2));
    q = debug_hex(q, "k3", R32(PV2_PEEK3));
    q = debug_hex(q, "k4", R32(PV2_PEEK4));
    q = debug_send(line, q);
#endif
    /* stream events, cumulative */
    extern volatile uint32_t pv2_dbg_ready_fired, pv2_dbg_get_words, pv2_dbg_unannounced, pv2_dbg_get_refused, pv2_dbg_last_cb, pv2_dbg_last_ev;
    q = debug_hex(q, "rf", pv2_dbg_ready_fired);
    q = debug_hex(q, "gw", pv2_dbg_get_words);
    q = debug_hex(q, "un", pv2_dbg_unannounced | (pv2_dbg_get_refused << 16));
    q = debug_hex(q, "st", (uint32_t)cd_stream_location());
    q = debug_send(line, q);
    q = debug_hex(q, "cb", pv2_dbg_last_cb);
    q = debug_hex(q, "ev", pv2_dbg_last_ev);
    (void)debug_send(line, q);
}
#endif
#ifdef PV2_DEBUG
static void debug_report(uint32_t epc) {
    extern int cd_data_sync(int mode), cd_stream_location(void), pv2_cd_mode(void);
    extern uint32_t pv2_dbg_sync_cb(void), pv2_dbg_readcb(void);
    extern volatile uint32_t pv2_dbg_delivered, pv2_dbg_queued, pv2_cmd_log[4], pv2_cmd_count, pv2_dbg_readcb_calls;
    char line[64], *q = line;
    q = debug_hex(q, "v", TICKS());
    q = debug_hex(q, "pc", epc);
    q = debug_hex(q, "cb", pv2_dbg_sync_cb());
    q = debug_hex(q, "g", idle_vcount ? (uint32_t)*idle_vcount : 0xffffffffu);
    q = debug_hex(q, "q", (pv2_dbg_queued << 16) | (pv2_dbg_delivered & 0xffffu));
    q = debug_send(line, q);

    const uint32_t c = pv2_cmd_count;
    q = debug_hex(q, "sl", (uint32_t)cd_stream_location() | ((uint32_t)cd_stream_busy() << 31));
    q = debug_hex(q, "n", c);
    q = debug_hex(q, "e", (uint32_t)(cd_data_sync(1) < 0) | (read_remaining << 8));
    q = debug_hex(q, "", pv2_cmd_log[(c - 1u) & 3u]);
    q = debug_hex(q, "m", (uint32_t)idle_state.mode | ((uint32_t)R16(0xbf801118) << 16));
    q = debug_hex(q, "k", (pv2_idle_stats.no_clock << 16) | (pv2_idle_stats.steps & 0xffffu));
    q = debug_send(line, q);

    /* last four CD commands, oldest first (cmd | param0 << 8 | accepted << 16) */
    for (uint32_t i = 4; i; --i) q = debug_hex(q, "c", pv2_cmd_log[(c - i) & 3u]);
    q = debug_send(line, q);

    /* CdRead completion callback: calls, registered pointer */
    q = debug_hex(q, "rc", pv2_dbg_readcb_calls);
    q = debug_hex(q, "rp", pv2_dbg_readcb());
    q = debug_hex(q, "md", (uint32_t)pv2_cd_mode());
    q = debug_send(line, q);
#ifdef PV2_DBG_FIRE
    q = debug_hex(q, "fa", pv2_dbg_fire[0]);
    q = debug_hex(q, "fb", pv2_dbg_fire[1]);
    q = debug_hex(q, "fm", pv2_dbg_mf);
    q = debug_send(line, q);
#endif
#ifdef PV2_DBG_PAD
    q = debug_hex(q, "ps", pv2_dbg_pad_sel);
    q = debug_hex(q, "pl", pv2_dbg_pad_late);
    q = debug_hex(q, "pm", pv2_dbg_pad_max);
    q = debug_send(line, q);
#endif
    /* read transport state */
    q = debug_hex(q, "x", (uint32_t)owned | ((uint32_t)!!sec_active << 1) | ((uint32_t)!!sec_done << 2) |
                          ((uint32_t)!!abort_pending << 3) | ((uint32_t)!!pending_active << 4) |
                          ((uint32_t)(sec_idle & 0xffu) << 8) | ((uint32_t)(abort_polls & 0xffu) << 16));
    q = debug_hex(q, "bd", mmce_baud);
    q = debug_hex(q, "l", sec_lba);
    q = debug_hex(q, "r", irq_dbg_est);
    q = debug_hex(q, "u", irq_dbg_last);
    q = debug_hex(q, "t", pv2_idle_stats.irq_steps);
    q = debug_send(line, q);

    /* failed file reads: see dbg_fail */
    q = debug_hex(q, "f", dbg_fail[0]); q = debug_hex(q, "", dbg_fail[1]); q = debug_hex(q, "", dbg_fail[2]);
    q = debug_hex(q, "n", dbg_fail[6]); q = debug_hex(q, "a", dbg_fail[7]);
    q = debug_send(line, q);
    q = debug_hex(q, "g", dbg_fail[3]); q = debug_hex(q, "", dbg_fail[4]); q = debug_hex(q, "", dbg_fail[5]);
    q = debug_send(line, q);

    /* disc bursts: pieces, failures, reads by the base path, bytes delivered, pv2_session.burst */
    q = debug_hex(q, "bu", pv2_burst_stats[0]);
    q = debug_hex(q, "bf", pv2_burst_stats[1]);
    q = debug_hex(q, "bb", pv2_burst_stats[2]);
    q = debug_hex(q, "by", delivered.bytes);
    q = debug_hex(q, "bs", pv2_session.burst);
    (void)debug_send(line, q);
#ifdef PV2_DEBUG_MORE
    debug_report_more(line);
#endif
}
#endif
#ifdef PV2_DBG_SOUND
static void debug_report_sound(uint32_t epc) {
    extern volatile uint16_t pv2_dbg_sound[5];
    static uint8_t sound_ticks;
    if (++sound_ticks < 64u || read_pumping || bus_taken()) return;
    char line[64], *q = line;
    q = debug_hex(q, "sd ", (uint32_t)pv2_dbg_sound[0] << 16 | pv2_dbg_sound[1]);
    q = debug_hex(q, "", (uint32_t)pv2_dbg_sound[2] << 16 | pv2_dbg_sound[3]);
    q = debug_hex(q, "", (uint32_t)pv2_dbg_sound[4] << 16 | sound_ticks);
    q = debug_hex(q, "pc ", epc);
    q = debug_send(line, q);
    sound_ticks = 0;
#if PV2_DBG_SOUND + 0 > 1
    extern volatile uint16_t pv2_dbg_sound_log[48]; extern volatile uint8_t pv2_dbg_sound_at;
    for (unsigned i = 0; i < pv2_dbg_sound_at && i < 48u;) {
        q = debug_hex(q, "sl ", (uint32_t)pv2_dbg_sound_log[i] << 16 | pv2_dbg_sound_log[i + 1]);
        for (i += 2; i & 7u; i += 2) q = debug_hex(q, "", (uint32_t)pv2_dbg_sound_log[i] << 16 | pv2_dbg_sound_log[i + 1]);
        q = debug_send(line, q);
    }
    pv2_dbg_sound_at = 0;
#else
    (void)q;
#endif
}
#endif
#ifdef PV2_DBG_MOVIE
static void debug_report_movie(void) {
    char line[64], *q = line;
    if (pv2_dbg_lap[0] && !read_pumping && !bus_taken()) {
        for (int i = 0; i < 4; ++i) q = debug_hex(q, i ? "" : "ml ", pv2_dbg_lap[i]);
        pv2_dbg_lap[0] = 0;
        q = debug_send(line, q);
    }
    if (++pv2_dbg_movie[7] < 64u || read_pumping || bus_taken()) return;
    for (int i = 0; i < 6; i += 2) q = debug_hex(q, i ? "" : "mv ", (uint32_t)pv2_dbg_movie[i] << 16 | pv2_dbg_movie[i + 1]);
    q = debug_hex(q, "", (uint32_t)pv2_dbg_movie[8] << 16 | pv2_dbg_movie[9]);
    pv2_dbg_movie[0] = pv2_dbg_movie[1] = pv2_dbg_movie[2] = pv2_dbg_movie[3] = pv2_dbg_movie[7] = pv2_dbg_movie[8] = pv2_dbg_movie[9] = 0;
    (void)debug_send(line, q);
}
#endif
#if defined(PV2_DEBUG) || defined(PV2_DBG_MOVIE) || defined(PV2_DBG_SOUND)
static void debug_reports(uint32_t epc) {
    (void)epc;
#ifdef PV2_DEBUG
    static uint32_t debug_ticks;
    if (++debug_ticks >= 60u && !read_pumping && !bus_taken()) { debug_ticks = 0; debug_report(epc); }
#endif
#ifdef PV2_DBG_SOUND
    debug_report_sound(epc);
#endif
#ifdef PV2_DBG_MOVIE
    debug_report_movie();
#endif
}
#define DEBUG_REPORTS(epc) debug_reports(epc)
#else
#define DEBUG_REPORTS(epc) do { } while (0)
#endif
#endif
