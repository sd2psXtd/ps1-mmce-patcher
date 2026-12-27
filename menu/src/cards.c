/* The page of the memory cards: what both slots hold, copy, move, delete, bring back, and saves and whole cards as
 * files on the MMCE card. Every sector written is read back; a save's first directory entry is written last. */
#include "app.h"
#include "card/mc_card.h"
#include "library.h"
#include "link.h"
#include "mmce/mmce.h"
#include "saves.h"
#include "state.h"
#include "str.h"
#include "video.h"
enum { NOTHING, READING, READY, BLANK };          /* BLANK: a card, not formatted */
enum { ROW_H = 18, SAVES_DIR_MAX = 200, IMAGE = MC_SECTOR_COUNT * MC_SECTOR_SIZE };
typedef struct {
    int state; unsigned step;                     /* reading: the next sector of the directory, then icon by icon */
    uint8_t dir[16][128];
    save_t save[15]; unsigned count, free, known; /* known: saves whose title and icon are there */
    char name[32];                                /* of the virtual card, if it is an MMCE card */
    int mmce; cursor_t at; uint32_t looked;
} slot_t;
static slot_t slots[2];
static unsigned side;                             /* the slot in use */
static int show_deleted;
static uint8_t image[MC_SECTOR_SIZE + IMAGE + 4]; /* a save or a card on its way; a file that is longer shows */

enum { HEAD = LIST_Y + 1, TOP = HEAD + 21, HALF = PAGE_W / 2 };
static unsigned rows(void) { return (unsigned)(PAGE_END - 1 - TOP) / ROW_H; }
static const char *card_error(int error) {
    switch (error) {
    case MC_VERIFY: return "The card did not keep what was written";
    case MC_CHECKSUM: return "The card's data is damaged";
    }
    return "The memory card does not answer";
}
static int sector_read(unsigned slot, unsigned sector, uint8_t *to) {
    int error = 0;
    for (unsigned tries = 3; tries; --tries) if (!(error = mc_card_read(bus, slot, sector, to))) break;
    return error;
}
static int sector_write(unsigned slot, unsigned sector, const uint8_t *from) {
    uint8_t back[128]; int error = 0;
    for (unsigned tries = 3; tries; --tries) {
        error = mc_card_write_raw(bus, slot, sector, from);
        if (!error) error = mc_card_read(bus, slot, sector, back);
        if (!error) { unsigned i = 0; while (i < 128 && back[i] == from[i]) ++i; if (i == 128) return 0; error = MC_VERIFY; }
    }
    return error;
}
static void read_again(unsigned slot) {
    slot_t *s = &slots[slot];
    s->state = READING; s->step = s->count = s->known = 0; s->looked = video_frame;
}
static void list_saves(slot_t *s) {
    s->count = saves_list((const uint8_t (*)[128])s->dir, s->save, show_deleted, &s->free);
    s->known = 0; cursor_set(&s->at, s->at.at, s->count, rows());
}
void cards_enter(void) { for (unsigned i = 0; i < 2; ++i) { read_again(i); slots[i].mmce = 0; slots[i].name[0] = 0; } }

/* One sector. 1: there is more to do. */
static int slot_step(unsigned slot) {
    slot_t *s = &slots[slot]; uint8_t sector[128];
    if (s->state == NOTHING || (s->state != READING && s->known == s->count)) {      /* still there, or there now? */
        if (video_frame - s->looked < 90) return 0;
        s->looked = video_frame;
        if (mc_card_read(bus, slot, 0, sector)) { if (s->state != NOTHING) { s->state = NOTHING; s->count = 0; } return 0; }
        if (s->state == NOTHING) read_again(slot);
        return 0;
    }
    if (s->state == READING) {
        const int error = s->step ? sector_read(slot, s->step, s->dir[s->step]) : mc_card_read(bus, slot, 0, s->dir[0]);
        if (error) { s->state = NOTHING; s->count = 0; s->looked = video_frame; return 1; }
        if (!s->step) {
            char name[64];
            s->mmce = !mmce_control_command(bus, slot, MMCE_PING);
            s->name[0] = 0;
            if (s->mmce && !mmce_get_card_name(bus, slot, name)) str_put(s->name, 0, sizeof s->name, name);
            if (s->dir[0][0] != 'M' || s->dir[0][1] != 'C') { s->state = BLANK; s->count = s->known = 0; return 1; }
        }
        if (++s->step < 16) return 1;
        s->state = READY; s->step = 0; list_saves(s);
        return 1;
    }
    save_t *v = &s->save[s->known];
    if (sector_read(slot, v->block * 64u + s->step, sector)) { v->frames = 0; ++s->known; s->step = 0; return 1; }
    const unsigned icon = slot * 45u + s->known * 3u;
    if (!s->step) { save_title(v, sector); copy(v->palette, sector + 96, 32); }
    else icon_load(icon + s->step - 1u, v->palette, sector);
    if (s->step++ >= v->frames) { ++s->known; s->step = 0; }
    return 1;
}
int cards_step(void) {
    const int a = slot_step(side);
    return a ? 1 : slot_step(side ^ 1u);
}

/* ---- things that take a while ---- */
static const char *doing;
static void working(unsigned part, unsigned whole) {
    int x, y;
    video_begin(); draw_page();
    window(320, 38, &x, &y, doing);
    progress(x + 14, y + 8, 292, part, whole);
    text(SMALL, x + 14, y + 23, "Do not take a card out now.", theme->dim);
    video_end();
}
static int blocks_read(unsigned slot, const unsigned *chain, unsigned count, uint8_t *to, unsigned whole) {
    for (unsigned i = 0; i < count * 64u; ++i) {
        const int error = sector_read(slot, chain[i / 64u] * 64u + i % 64u, to + i * 128u);
        if (error) return error;
        if (i % 16u == 0) working(i, whole);
    }
    return 0;
}
/* The save at image: its directory entry, then its blocks. */
static int save_put(unsigned slot, unsigned count, unsigned from, unsigned whole) {
    slot_t *s = &slots[slot]; unsigned to[15];
    if (!saves_room((const uint8_t (*)[128])s->dir, count, to)) return -100;
    for (unsigned i = 0; i < count * 64u; ++i) {
        const int error = sector_write(slot, to[i / 64u] * 64u + i % 64u, image + 128u + i * 128u);
        if (error) return error;
        if (i % 8u == 0) working(from + i, whole);
    }
    for (unsigned i = count; i-- > 0;) {
        uint8_t entry[128];
        saves_entry(entry, image, to, count, i);
        const int error = sector_write(slot, to[i], entry);
        if (error) return error;
        copy(s->dir[to[i]], entry, 128);
    }
    return 0;
}
static int save_change(unsigned slot, const save_t *v, int back) {       /* deleted or brought back */
    slot_t *s = &slots[slot]; uint8_t entries[15][128];
    for (unsigned i = 0; i < v->blocks; ++i) {
        copy(entries[i], s->dir[v->chain[i]], 128);
        const int error = back ? mc_dir_undelete_state(entries[i]) : mc_dir_delete_state(entries[i]);
        if (error) return MC_CHECKSUM;
    }
    for (unsigned i = v->blocks; i-- > 0;) {
        const int error = sector_write(slot, v->chain[i], entries[i]);
        if (error) return error;
        copy(s->dir[v->chain[i]], entries[i], 128);
    }
    return 0;
}
/* Is the directory still the one in memory? Someone may have changed the card. */
static int same_card(unsigned slot) {
    uint8_t sector[128];
    for (unsigned k = 0; k < 16; ++k) {
        if (sector_read(slot, k, sector)) { say("The memory card does not answer"); read_again(slot); return 0; }
        for (unsigned i = 0; i < 128; ++i) if (sector[i] != slots[slot].dir[k][i]) { say("The card has changed: please look again"); read_again(slot); return 0; }
    }
    return 1;
}
static void told(int error, const char *good) { say(error == -100 ? "Not enough room on the card" : error ? card_error(error) : good); }
/* A save of the same name that the new one takes the place of; *old: which. 0: the user wants to keep it. */
static int may_replace(unsigned slot, const uint8_t *entry, int ask, save_t *old) {
    save_t all[15]; unsigned room;
    const unsigned n = saves_list((const uint8_t (*)[128])slots[slot].dir, all, 0, &room);
    old->blocks = 0;
    for (unsigned i = 0; i < n; ++i) if (saves_same(slots[slot].dir[all[i].block], entry)) { *old = all[i]; return !ask || confirm("This save is already there", "Replace it"); }
    return 1;
}
/* Returns 0 if it went well; -100: no room; -101: not wanted */
static int save_copy(unsigned from, const save_t *v, int ask) {
    const unsigned to = from ^ 1u, whole = v->blocks * 128u; save_t old; int error;
    if (!saves_fits((const uint8_t (*)[128])slots[to].dir, slots[from].dir[v->block], v->blocks)) return -100;
    if (!may_replace(to, slots[from].dir[v->block], ask, &old)) return -101;
    copy(image, slots[from].dir[v->block], 128);
    if ((error = blocks_read(from, v->chain, v->blocks, image + 128, whole))) return error;
    if (old.blocks && (error = save_change(to, &old, 0))) return error;
    return save_put(to, v->blocks, v->blocks * 64u, whole);
}
/* ---- files ---- */
static int free_name(char path[PATH_MAX], const char *folder, const char *name, const char *suffix) {
    for (unsigned k = 1; k < 100; ++k) {
        mcfs_stat_t stat;
        unsigned n = str_put(path, 0, PATH_MAX, folder); n = str_put(path, n, PATH_MAX, name);
        if (k > 1) { n = str_put(path, n, PATH_MAX, " ("); n = str_number(path, n, PATH_MAX, k); n = str_put(path, n, PATH_MAX, ")"); }
        str_put(path, n, PATH_MAX, suffix);
        const int error = mcfs_stat(&card, path, &stat);
        if (error == MMCE_FS_RESULT_NOT_FOUND) return 0;
        if (error) return error;
    }
    return MMCE_FS_RESULT_EXISTS;
}
#define SAVES HOME "/SAVES/"
#define CARDS HOME "/CARDS/"
static void to_file(const char *folder, const char *name, const char *suffix, uint32_t bytes) {
    char path[PATH_MAX];
    say_now("Writing the file");
    (void)mcfs_mkdir(&card, HOME);
    (void)mcfs_mkdir(&card, folder[sizeof HOME] == 'S' ? HOME "/SAVES" : HOME "/CARDS");
    int error = free_name(path, folder, name, suffix);
    if (!error) error = file_write(&card, path, folder[sizeof HOME] == 'S' ? image : image + 128, bytes);
    say(error ? error_text(error) : folder[sizeof HOME] == 'S' ? "Saved in MMCE-LAUNCHER/SAVES" : "Saved in MMCE-LAUNCHER/CARDS");
}
static void save_to_file(unsigned slot, const save_t *v) {
    char name[80]; int error;
    doing = "Reading the save";
    copy(image, slots[slot].dir[v->block], 128);
    if ((error = blocks_read(slot, v->chain, v->blocks, image + 128, v->blocks * 64u))) { told(error, ""); return; }
    saves_file_name(name, sizeof name, v);
    to_file(SAVES, name, ".mcs", 128u + v->blocks * MC_BLOCK_SIZE);
}
static void card_to_file(unsigned slot) {
    doing = "Reading the card";
    for (unsigned i = 0; i < MC_SECTOR_COUNT; ++i) {
        const int error = sector_read(slot, i, image + 128 + i * 128);
        if (error) { told(error, ""); return; }
        if (i % 32u == 0) working(i, MC_SECTOR_COUNT);
    }
    to_file(CARDS, slots[slot].name[0] ? slots[slot].name : "Memory card", ".mcd", IMAGE);
}
static void from_file(unsigned slot) {
    static char names[SAVES_DIR_MAX][64]; static const char *items[SAVES_DIR_MAX]; static uint8_t whole[SAVES_DIR_MAX];
    unsigned n = 0; mcfs_dir_t d; uint32_t got = 0;
    say_now("Looking for files");
    for (unsigned k = 0; k < 2; ++k) {
        if (mcfs_opendir(&card, k ? HOME "/CARDS" : HOME "/SAVES", &d)) continue;
        while (n < SAVES_DIR_MAX && !mcfs_readdir(&card, &d))
            if (d.type == MMCE_FS_TYPE_FILE && str_len(d.name) < 64 && d.name[0] != '.' && (k ? has_suffix(d.name, ".mcd") || has_suffix(d.name, ".mcr") : has_suffix(d.name, ".mcs"))) {
                str_put(names[n], 0, 64, d.name); items[n] = names[n]; whole[n++] = (uint8_t)k;
            }
        (void)mcfs_closedir(&card, &d);
    }
    say(0);
    if (!n) { say("No files in MMCE-LAUNCHER/SAVES or CARDS"); return; }
    const int i = menu("Put on the memory card", items, n, 0);
    if (i < 0) return;
    if (whole[i] && !confirm("Everything on the memory card is lost", "Overwrite the card")) return;
    char path[PATH_MAX]; str_put(path, str_put(path, 0, sizeof path, whole[i] ? CARDS : SAVES), sizeof path, names[i]);
    say_now("Reading the file");
    int error = file_read(&card, path, whole[i] ? image + 128 : image, whole[i] ? IMAGE + 1u : sizeof image, &got);
    if (error) { say(error_text(error)); return; }
    if (whole[i]) {
        if (got != IMAGE || image[128] != 'M' || image[129] != 'C') { say("This is not an image of a memory card"); return; }
        doing = "Writing the card";
        for (unsigned k = 0; k < MC_SECTOR_COUNT && !error; ++k) { if (k % 8u == 0) working(k, MC_SECTOR_COUNT); error = sector_write(slot, MC_SECTOR_COUNT - 1u - k, image + 128 + (MC_SECTOR_COUNT - 1u - k) * 128u); }
        told(error, "The card is written"); read_again(slot);
        return;
    }
    const unsigned blocks = (unsigned)(got - 128u) / MC_BLOCK_SIZE;
    if (got < 128 + MC_BLOCK_SIZE || (got - 128u) % MC_BLOCK_SIZE || blocks > 15 || image[0] != MC_DIR_ACTIVE_START || image[128] != 'S' || image[129] != 'C') { say("This is not a save"); return; }
    if (slots[slot].state != READY || !same_card(slot)) return;
    doing = "Writing the save";
    save_t old;
    if (!saves_fits((const uint8_t (*)[128])slots[slot].dir, image, blocks)) error = -100;
    else if (!may_replace(slot, image, 1, &old)) return;
    else if (old.blocks) error = save_change(slot, &old, 0);
    if (!error) error = save_put(slot, blocks, 0, blocks * 64u);
    told(error, "The save is on the memory card"); read_again(slot);
}
static void format(unsigned slot) {
    uint8_t sector[128]; int error = 0;
    if (!confirm("Format: everything on the card is lost", "Format the card")) return;
    doing = "Formatting";
    for (unsigned i = 64; i-- > 0 && !error;) { working(64 - i, 64); saves_blank_sector(i, sector); error = sector_write(slot, i, sector); }
    told(error, "The card is formatted"); read_again(slot);
}
static void virtual_card(unsigned slot) {
    static const char *const items[] = {"Next card", "Previous card", "Next channel", "Previous channel"};
    static const uint8_t commands[] = {MMCE_NEXT_CARD, MMCE_PREVIOUS_CARD, MMCE_NEXT_CHANNEL, MMCE_PREVIOUS_CHANNEL};
    static int last;
    const int i = menu("The MMCE card's virtual cards", items, 4, (unsigned)last);
    if (i < 0) return;
    last = i;
    const int error = mmce_control_command(bus, slot, commands[i]);
    for (unsigned k = 0; k < 60; ++k) { video_begin(); draw_page(); video_end(); }
    say(error ? "The card did not switch" : "Switched"); read_again(slot);
}
/* ---- menus ---- */
static const char *to_other(unsigned from, int move) {
    return move ? from ? "Move to slot 1" : "Move to slot 2" : from ? "Copy to slot 1" : "Copy to slot 2";
}
static void save_menu(void) {
    slot_t *s = &slots[side]; const char *items[6]; int todo[6]; unsigned n = 0;
    const save_t v = s->save[s->at.at];
    const int other = slots[side ^ 1u].state == READY;
    if (v.deleted) { items[n] = "Bring it back"; todo[n++] = 4; }
    else {
        if (other) { items[n] = to_other(side, 0); todo[n++] = 0; items[n] = to_other(side, 1); todo[n++] = 1; }
        if (card.ready) { items[n] = "Save as a file on the SD card"; todo[n++] = 2; }
        items[n] = "Delete"; todo[n++] = 3;
    }
    const int choice = menu(v.title, items, n, 0);
    if (choice < 0) return;
    const int what = todo[choice]; int error;
    if (!same_card(side) || (what < 2 && !same_card(side ^ 1u))) return;
    switch (what) {
    case 0: case 1:
        doing = what ? "Moving" : "Copying";
        error = save_copy(side, &v, 1);
        if (error == -101) return;
        if (!error && what) { error = save_change(side, &v, 0); read_again(side); }
        told(error, what ? "Moved" : "Copied"); read_again(side ^ 1u);
        break;
    case 2: save_to_file(side, &v); break;
    case 3:
        if (!confirm("Delete this save?", "Delete")) return;
        told(save_change(side, &v, 0), "Deleted; \"Show deleted saves\" can bring it back"); read_again(side); break;
    case 4: told(save_change(side, &v, 1), "The save is back"); read_again(side); break;
    }
}
static void copy_all(void) {
    save_t all[15]; unsigned room, good = 0; int error = 0;
    if (!same_card(side) || !same_card(side ^ 1u)) return;
    const unsigned n = saves_list((const uint8_t (*)[128])slots[side].dir, all, 0, &room);
    static char line[64];
    for (unsigned i = 0; i < n; ++i) {
        unsigned k = str_put(line, 0, sizeof line, "Copying save "); k = str_number(line, k, sizeof line, i + 1); k = str_put(line, k, sizeof line, " of "); str_number(line, k, sizeof line, n);
        doing = line; error = save_copy(side, &all[i], 0);
        if (error && error != -100) break;
        good += !error;
    }
    read_again(side ^ 1u);
    if (error && error != -100) { told(error, ""); return; }
    str_put(line, str_number(line, 0, sizeof line, good), sizeof line, good == 1 ? " save copied" : " saves copied");
    if (good < n) str_put(line, str_len(line), sizeof line, ", no room for the others");
    say(line);
}
static void card_menu(void) {
    slot_t *s = &slots[side]; const char *items[MENU_MAX]; int todo[MENU_MAX]; unsigned n = 0;
    if (s->state == READY && slots[side ^ 1u].state == READY && s->count) { items[n] = side ? "Copy all saves to slot 1" : "Copy all saves to slot 2"; todo[n++] = 0; }
    if (card.ready && s->state != NOTHING) {
        items[n] = "Put a file from the SD card on it"; todo[n++] = 2;
        items[n] = "Save the whole card as a file"; todo[n++] = 1;
    }
    if (s->mmce) { items[n] = "Change the virtual card"; todo[n++] = 4; }
    items[n] = show_deleted ? "Hide deleted saves" : "Show deleted saves"; todo[n++] = 3;
    if (s->state != NOTHING) { items[n] = "Format"; todo[n++] = 5; }
    const int choice = menu(side ? "Memory card in slot 2" : "Memory card in slot 1", items, n, 0);
    if (choice < 0) return;
    switch (todo[choice]) {
    case 0: copy_all(); break;
    case 1: card_to_file(side); break;
    case 2: from_file(side); break;
    case 3: show_deleted ^= 1; for (unsigned i = 0; i < 2; ++i) if (slots[i].state == READY) { slots[i].step = 0; list_saves(&slots[i]); } break;
    case 4: virtual_card(side); break;
    case 5: format(side); break;
    }
}
void cards_input(uint16_t p) {
    slot_t *s = &slots[side];
    if (p & (LEFT | L2)) side = 0;
    if (p & (RIGHT | R2)) side = 1;
    if (p & UP) cursor_move(&s->at, -1, s->count, rows(), 1);
    if (p & DOWN) cursor_move(&s->at, 1, s->count, rows(), 1);
    if (p & SQUARE) { read_again(side); return; }
    if (p & TRIANGLE) { card_menu(); return; }
    if (p & CROSS) {
        if (s->state == READY && s->at.at < s->count && s->known > s->at.at) save_menu();
        else if (s->state == BLANK) format(side);
    }
}
void cards_draw(void) {
    fill(PAGE_X + HALF - 1, PAGE_Y, 2, PAGE_END - PAGE_Y, theme->line);
    fill(PAGE_X, TOP - 3, PAGE_W, 1, theme->line);
    for (unsigned i = 0; i < 2; ++i) {
        slot_t *s = &slots[i]; const int active = i == side; char line[48];
        const list_box_t b = {LIST_X + (int)i * (HALF - 1), TOP, HALF - 7, rows(), ROW_H, SMALL, 0, 0}, words = {b.x + 26, b.y, b.w - 26, b.rows, ROW_H, SMALL, 0, 0};
        const uint32_t ink = active ? theme->accent : theme->dim;
        if (active) fill(PAGE_X + 2 + (int)i * (HALF - 1), PAGE_Y + 1, HALF - 3, TOP - 4 - PAGE_Y, mix(theme->back, theme->line, 70));
        const int x = text(SMALL, b.x + 4, HEAD, i ? "Slot 2" : "Slot 1", ink);
        if (s->name[0]) text_n(SMALL, x + 10, HEAD, s->name, (unsigned)text_fit(SMALL, s->name, 100), theme->dim);
        if (s->state == READY) {                             /* 15 blocks */
            str_put(line, str_number(line, 0, sizeof line, s->free), sizeof line, " free");
            text(SMALL, b.x + b.w - 6 - text_width(SMALL, line), HEAD, line, ink);
            for (unsigned k = 0; k < 15; ++k) fill(b.x + 4 + (int)k * 15, HEAD + 11, 13, 4, mc_dir_is_free(s->dir[k + 1]) || s->dir[k + 1][0] >> 4 == 10 ? mix(theme->back, theme->line, 90) : theme->accent);
        }
        const char *const none = s->state == NOTHING ? "No memory card" : s->state == READING ? "Reading" : s->state == BLANK ? "Not formatted" : s->count ? 0 : "No saves";
        if (none) { centered(SMALL, b.x, b.w, b.y + 50, none, theme->dim); continue; }
        cursor_t shown = s->at;
        if (active) list_focus(&b, &s->at, s->count); else shown.at = ~0u;
        for (unsigned k = s->at.first; k < s->count && k < s->at.first + b.rows; ++k) {
            const save_t *v = &s->save[k]; const int y = b.y + 1 + (int)(k - s->at.first) * ROW_H;
            str_number(line, 0, sizeof line, v->blocks);
            list_text(&words, &shown, k, k < s->known ? v->title : v->code, 0, line, v->deleted ? theme->dim : theme->text);
            if (k < s->known && v->frames) {
                const unsigned pace = v->frames == 3 ? 11 : 16;
                icon_draw(i * 45u + k * 3u + video_frame / pace % v->frames, b.x + 6, y, 26, 16, v->deleted ? 56 : 128);
            }
        }
        list_scrollbar(&b, &s->at, s->count);
        if (active && s->at.at < s->count) {
            const save_t *v = &s->save[s->at.at];
            str_put(line, str_number(line, 0, sizeof line, v->blocks), sizeof line, v->blocks == 1 ? " block" : " blocks");
            ui_info(v->code, line);
        }
    }
}
