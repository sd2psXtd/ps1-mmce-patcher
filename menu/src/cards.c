/* The page of the memory cards: what both slots hold, copy, move, delete, bring back, and saves and whole
 * cards as files on the MMCE card. Every sector written is read back; a save's first directory entry is
 * written last. Needs saves.c (directories), link.c (files), the games card and the menus of app.h. */
#include "cards.h"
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
enum {
    ROW_H = 18,
    SAVES_DIR_MAX = 200,
    FILE_NAME = 64,
    IMAGE = MC_SECTOR_COUNT * MC_SECTOR_SIZE,
    BLOCKS = 15,                                  /* for saves, after the directory's */
    DIR_SECTORS = 16,
    BLOCK_SECTORS = 64,
    ICONS_PER_SLOT = 45,                          /* 15 saves of up to 3 pictures */
    LOOK_EVERY = 90,                              /* pictures: is a card there, or still there? */
    SECTOR_TRIES = 3
};
enum { NO_ROOM = -100, NOT_WANTED = -101 };       /* besides the errors of the card */
enum { DO_COPY, DO_MOVE, DO_TO_FILE, DO_DELETE, DO_UNDELETE };
enum { DO_COPY_ALL, DO_CARD_TO_FILE, DO_FROM_FILE, DO_SHOW_DELETED, DO_VIRTUAL, DO_FORMAT };
typedef struct {
    int state;
    /* reading: the next sector of the directory, then icon by icon */
    unsigned step;
    uint8_t dir[16][128];
    save_t save[15];
    unsigned count, free, known;                  /* known: saves whose title and icon are there */
    char name[32];                                /* of the virtual card, if it is an MMCE card */
    int mmce;
    cursor_t cursor;
    uint32_t looked;
} slot_t;
static slot_t slots[2];
static unsigned side;                             /* the slot in use */
static int show_deleted;
/* a save or a card on its way; a file that is longer shows */
static uint8_t image[MC_SECTOR_SIZE + IMAGE + 4];

enum { HEAD = LIST_Y + 1, TOP = HEAD + 21, HALF = PAGE_W / 2 };
static unsigned rows(void) { return (unsigned)(PAGE_END - 1 - TOP) / ROW_H; }

static const char *card_error(int error) {
    switch (error) {
    case MC_VERIFY:
        return "The card did not keep what was written";
    case MC_CHECKSUM:
        return "The card's data is damaged";
    }
    return "The memory card does not answer";
}

/* The directory of a slot, as saves.c and mc_directory want it. */
static const uint8_t (*directory(unsigned slot))[128] { return (const uint8_t (*)[128])slots[slot].dir; }

static int sector_read(unsigned slot, unsigned sector, uint8_t *to) {
    int error = 0;
    for (unsigned tries = SECTOR_TRIES; tries; --tries) {
        if (!(error = mc_card_read(bus, slot, sector, to))) break;
    }
    return error;
}

static int sector_write(unsigned slot, unsigned sector, const uint8_t *from) {
    uint8_t back[128];
    int error = 0;
    for (unsigned tries = SECTOR_TRIES; tries; --tries) {
        error = mc_card_write_raw(bus, slot, sector, from);
        if (!error) error = mc_card_read(bus, slot, sector, back);
        if (error) continue;
        unsigned i = 0;
        while (i < 128 && back[i] == from[i]) ++i;
        if (i == 128) return 0;
        error = MC_VERIFY;
    }
    return error;
}

static void read_again(unsigned slot) {
    slot_t *s = &slots[slot];
    s->state = READING;
    s->step = s->count = s->known = 0;
    s->looked = video_frame;
}

static void list_saves(slot_t *s) {
    s->count = saves_list((const uint8_t (*)[128])s->dir, s->save, show_deleted, &s->free);
    s->known = 0;
    cursor_set(&s->cursor, s->cursor.row, s->count, rows());
}

void cards_enter(void) {
    for (unsigned i = 0; i < 2; ++i) {
        read_again(i);
        slots[i].mmce = 0;
        slots[i].name[0] = 0;
    }
}

static void forget(slot_t *s) {
    s->state = NOTHING;
    s->count = 0;
}

/* Nothing to read: is the card still there, or is there one now? */
static void look(unsigned slot) {
    slot_t *s = &slots[slot];
    uint8_t sector[128];
    if (video_frame - s->looked < LOOK_EVERY) return;
    s->looked = video_frame;
    if (mc_card_read(bus, slot, 0, sector)) {
        if (s->state != NOTHING) forget(s);
        return;
    }
    if (s->state == NOTHING) read_again(slot);
}

/* After the first sector of the directory: what kind of card. */
static void identify(unsigned slot) {
    slot_t *s = &slots[slot];
    char name[64];
    s->mmce = !mmce_control_command(bus, slot, MMCE_PING);
    s->name[0] = 0;
    if (s->mmce && !mmce_get_card_name(bus, slot, name)) str_put(s->name, 0, sizeof s->name, name);
}

static void read_directory(unsigned slot) {
    slot_t *s = &slots[slot];
    const int error = s->step ? sector_read(slot, s->step, s->dir[s->step])
                              : mc_card_read(bus, slot, 0, s->dir[0]);
    if (error) {
        forget(s);
        s->looked = video_frame;
        return;
    }
    if (!s->step) {
        identify(slot);
        if (s->dir[0][0] != 'M' || s->dir[0][1] != 'C') {
            s->state = BLANK;
            s->count = s->known = 0;
            return;
        }
    }
    if (++s->step < DIR_SECTORS) return;
    s->state = READY;
    s->step = 0;
    list_saves(s);
}

/* The title sector of the next save, then its pictures. */
static void read_icon(unsigned slot) {
    slot_t *s = &slots[slot];
    save_t *save = &s->save[s->known];
    uint8_t sector[128];
    if (sector_read(slot, save->block * BLOCK_SECTORS + s->step, sector)) {
        save->frames = 0;
        ++s->known;
        s->step = 0;
        return;
    }
    const unsigned icon = slot * ICONS_PER_SLOT + s->known * 3u;
    if (!s->step) {
        save_title(save, sector);
        copy(save->palette, sector + 96, 32);
    } else {
        icon_load(icon + s->step - 1u, save->palette, sector);
    }
    if (s->step++ >= save->frames) {
        ++s->known;
        s->step = 0;
    }
}

/* One sector. 1: there is more to do. */
static int slot_step(unsigned slot) {
    const slot_t *s = &slots[slot];
    if (s->state == NOTHING || (s->state != READING && s->known == s->count)) {
        look(slot);
        return 0;
    }
    if (s->state == READING) {
        read_directory(slot);
    } else {
        read_icon(slot);
    }
    return 1;
}

int cards_step(void) {
    return slot_step(side) ? 1 : slot_step(side ^ 1u);
}

/* ---- things that take a while ---- */
static const char *doing;

static void working(unsigned part, unsigned whole) {
    int x, y;
    video_begin();
    draw_page();
    window(320, 38, &x, &y, doing);
    progress(x + 14, y + 8, 292, part, whole);
    text(SMALL, x + 14, y + 23, "Do not take a card out now.", theme->dim);
    video_end();
}

static int blocks_read(unsigned slot, const unsigned *chain, unsigned count, uint8_t *to, unsigned whole) {
    for (unsigned i = 0; i < count * BLOCK_SECTORS; ++i) {
        const unsigned sector = chain[i / BLOCK_SECTORS] * BLOCK_SECTORS + i % BLOCK_SECTORS;
        const int error = sector_read(slot, sector, to + i * 128u);
        if (error) return error;
        if (i % 16u == 0) working(i, whole);
    }
    return 0;
}

/* The save at image: its directory entry, then its blocks. */
static int save_put(unsigned slot, unsigned count, unsigned from, unsigned whole) {
    slot_t *s = &slots[slot];
    unsigned to[BLOCKS];
    if (!saves_room(directory(slot), count, to)) return NO_ROOM;
    for (unsigned i = 0; i < count * BLOCK_SECTORS; ++i) {
        const unsigned sector = to[i / BLOCK_SECTORS] * BLOCK_SECTORS + i % BLOCK_SECTORS;
        const int error = sector_write(slot, sector, image + 128u + i * 128u);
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

/* Deleted, or brought back. */
static int save_change(unsigned slot, const save_t *save, int back) {
    slot_t *s = &slots[slot];
    uint8_t entries[BLOCKS][128];
    for (unsigned i = 0; i < save->blocks; ++i) {
        copy(entries[i], s->dir[save->chain[i]], 128);
        const int error = back ? mc_dir_undelete_state(entries[i]) : mc_dir_delete_state(entries[i]);
        if (error) return MC_CHECKSUM;
    }
    for (unsigned i = save->blocks; i-- > 0;) {
        const int error = sector_write(slot, save->chain[i], entries[i]);
        if (error) return error;
        copy(s->dir[save->chain[i]], entries[i], 128);
    }
    return 0;
}

/* Is the directory still the one in memory? Someone may have changed the card. */
static int same_card(unsigned slot) {
    uint8_t sector[128];
    for (unsigned k = 0; k < DIR_SECTORS; ++k) {
        if (sector_read(slot, k, sector)) {
            say("The memory card does not answer");
            read_again(slot);
            return 0;
        }
        for (unsigned i = 0; i < 128; ++i) {
            if (sector[i] == slots[slot].dir[k][i]) continue;
            say("The card has changed: please look again");
            read_again(slot);
            return 0;
        }
    }
    return 1;
}

static void told(int error, const char *good) {
    if (error == NO_ROOM) {
        say("Not enough room on the card");
    } else if (error) {
        say(card_error(error));
    } else {
        say(good);
    }
}

/* A save of the same name that the new one takes the place of; *old: which. 0: the user wants to keep it. */
static int may_replace(unsigned slot, const uint8_t *entry, int ask, save_t *old) {
    save_t all[BLOCKS];
    unsigned room;
    const unsigned n = saves_list(directory(slot), all, 0, &room);
    old->blocks = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (!saves_same(slots[slot].dir[all[i].block], entry)) continue;
        *old = all[i];
        return !ask || confirm("This save is already there", "Replace it");
    }
    return 1;
}

/* Returns 0 if it went well; NO_ROOM, NOT_WANTED or an error of the card. */
static int save_copy(unsigned from, const save_t *save, int ask) {
    const unsigned to = from ^ 1u, whole = save->blocks * 128u;
    const uint8_t *const entry = slots[from].dir[save->block];
    save_t old;
    int error;
    if (!saves_fits(directory(to), entry, save->blocks)) return NO_ROOM;
    if (!may_replace(to, entry, ask, &old)) return NOT_WANTED;
    copy(image, entry, 128);
    if ((error = blocks_read(from, save->chain, save->blocks, image + 128, whole))) return error;
    if (old.blocks && (error = save_change(to, &old, 0))) return error;
    return save_put(to, save->blocks, save->blocks * BLOCK_SECTORS, whole);
}

/* ---- files ---- */
#define SAVES_FOLDER HOME "/SAVES"
#define CARDS_FOLDER HOME "/CARDS"
typedef struct {
    const char *folder, *prefix;        /* prefix: the folder with its slash */
    const char *saved;
} kind_t;
static const kind_t save_files = {SAVES_FOLDER, SAVES_FOLDER "/", "Saved in MMCE-LAUNCHER/SAVES"};
static const kind_t card_files = {CARDS_FOLDER, CARDS_FOLDER "/", "Saved in MMCE-LAUNCHER/CARDS"};

/* A path that is not taken: NAME.suffix, NAME (2).suffix and so on. */
static int free_name(char path[PATH_MAX], const char *folder, const char *name, const char *suffix) {
    for (unsigned k = 1; k < 100; ++k) {
        mcfs_stat_t stat;
        unsigned n = str_put(path, 0, PATH_MAX, folder);
        n = str_put(path, n, PATH_MAX, name);
        if (k > 1) {
            n = str_put(path, n, PATH_MAX, " (");
            n = str_number(path, n, PATH_MAX, k);
            n = str_put(path, n, PATH_MAX, ")");
        }
        str_put(path, n, PATH_MAX, suffix);
        const int error = mcfs_stat(&card, path, &stat);
        if (error == MMCE_FS_RESULT_NOT_FOUND) return 0;
        if (error) return error;
    }
    return MMCE_FS_RESULT_EXISTS;
}

static void to_file(const kind_t *kind, const char *name, const char *suffix, const uint8_t *data,
                    uint32_t bytes) {
    char path[PATH_MAX];
    say_now("Writing the file");
    (void)mcfs_mkdir(&card, HOME);
    (void)mcfs_mkdir(&card, kind->folder);
    int error = free_name(path, kind->prefix, name, suffix);
    if (!error) error = file_write(&card, path, data, bytes);
    say(error ? error_text(error) : kind->saved);
}

static void save_to_file(unsigned slot, const save_t *save) {
    char name[80];
    doing = "Reading the save";
    copy(image, slots[slot].dir[save->block], 128);
    const int error = blocks_read(slot, save->chain, save->blocks, image + 128, save->blocks * BLOCK_SECTORS);
    if (error) {
        told(error, "");
        return;
    }
    saves_file_name(name, sizeof name, save);
    to_file(&save_files, name, ".mcs", image, 128u + save->blocks * MC_BLOCK_SIZE);
}

static void card_to_file(unsigned slot) {
    doing = "Reading the card";
    for (unsigned i = 0; i < MC_SECTOR_COUNT; ++i) {
        const int error = sector_read(slot, i, image + 128 + i * 128);
        if (error) {
            told(error, "");
            return;
        }
        if (i % 32u == 0) working(i, MC_SECTOR_COUNT);
    }
    const char *name = slots[slot].name[0] ? slots[slot].name : "Memory card";
    to_file(&card_files, name, ".mcd", image + 128, IMAGE);
}

/* The files of saves and of whole cards, for the menu. */
static char file_names[SAVES_DIR_MAX][FILE_NAME];
static const char *file_items[SAVES_DIR_MAX];
static uint8_t file_is_card[SAVES_DIR_MAX];

static int fits_kind(const mcfs_dir_t *dir, int whole_card) {
    if (dir->type != MMCE_FS_TYPE_FILE || str_len(dir->name) >= FILE_NAME || dir->name[0] == '.') return 0;
    if (whole_card) return has_suffix(dir->name, ".mcd") || has_suffix(dir->name, ".mcr");
    return has_suffix(dir->name, ".mcs");
}

static unsigned find_files(void) {
    unsigned n = 0;
    mcfs_dir_t dir;
    for (unsigned k = 0; k < 2; ++k) {
        if (mcfs_opendir(&card, k ? CARDS_FOLDER : SAVES_FOLDER, &dir)) continue;
        while (n < SAVES_DIR_MAX && !mcfs_readdir(&card, &dir)) {
            if (!fits_kind(&dir, k != 0)) continue;
            str_put(file_names[n], 0, FILE_NAME, dir.name);
            file_items[n] = file_names[n];
            file_is_card[n++] = (uint8_t)k;
        }
        (void)mcfs_closedir(&card, &dir);
    }
    return n;
}

/* The image of a whole card onto the card, from the last sector to the first. */
static void restore_card(unsigned slot, uint32_t got) {
    int error = 0;
    if (got != IMAGE || image[128] != 'M' || image[129] != 'C') {
        say("This is not an image of a memory card");
        return;
    }
    doing = "Writing the card";
    for (unsigned k = 0; k < MC_SECTOR_COUNT && !error; ++k) {
        if (k % 8u == 0) working(k, MC_SECTOR_COUNT);
        const unsigned sector = MC_SECTOR_COUNT - 1u - k;
        error = sector_write(slot, sector, image + 128 + sector * 128u);
    }
    told(error, "The card is written");
    read_again(slot);
}

/* A file of one save: its directory entry, then its blocks. */
static void restore_save(unsigned slot, uint32_t got) {
    const unsigned blocks = (unsigned)(got - 128u) / MC_BLOCK_SIZE;
    if (got < 128 + MC_BLOCK_SIZE || (got - 128u) % MC_BLOCK_SIZE || blocks > BLOCKS ||
        image[0] != MC_DIR_ACTIVE_START || image[128] != 'S' || image[129] != 'C') {
        say("This is not a save");
        return;
    }
    if (slots[slot].state != READY || !same_card(slot)) return;
    doing = "Writing the save";
    save_t old;
    int error = 0;
    if (!saves_fits(directory(slot), image, blocks)) {
        error = NO_ROOM;
    } else if (!may_replace(slot, image, 1, &old)) {
        return;
    } else if (old.blocks) {
        error = save_change(slot, &old, 0);
    }
    if (!error) error = save_put(slot, blocks, 0, blocks * BLOCK_SECTORS);
    told(error, "The save is on the memory card");
    read_again(slot);
}

static void from_file(unsigned slot) {
    uint32_t got = 0;
    say_now("Looking for files");
    const unsigned n = find_files();
    say_nothing();
    if (!n) {
        say("No files in MMCE-LAUNCHER/SAVES or CARDS");
        return;
    }
    const int i = menu("Put on the memory card", file_items, n, 0);
    if (i < 0) return;
    const int whole = file_is_card[i];
    if (whole && !confirm("Everything on the memory card is lost", "Overwrite the card")) return;
    char path[PATH_MAX];
    const unsigned prefix = str_put(path, 0, sizeof path, whole ? card_files.prefix : save_files.prefix);
    str_put(path, prefix, sizeof path, file_names[i]);
    say_now("Reading the file");
    uint8_t *const to = whole ? image + 128 : image;
    const int error = file_read(&card, path, to, whole ? IMAGE + 1u : sizeof image, &got);
    if (error) {
        say(error_text(error));
        return;
    }
    if (whole) {
        restore_card(slot, got);
    } else {
        restore_save(slot, got);
    }
}

static void format(unsigned slot) {
    uint8_t sector[128];
    int error = 0;
    if (!confirm("Format: everything on the card is lost", "Format the card")) return;
    doing = "Formatting";
    for (unsigned i = BLOCK_SECTORS; i-- > 0 && !error;) {
        working(BLOCK_SECTORS - i, BLOCK_SECTORS);
        saves_blank_sector(i, sector);
        error = sector_write(slot, i, sector);
    }
    told(error, "The card is formatted");
    read_again(slot);
}

static void virtual_card(unsigned slot) {
    static const char *const items[] = {"Next card", "Previous card", "Next channel", "Previous channel"};
    static const uint8_t commands[] = {
        MMCE_NEXT_CARD, MMCE_PREVIOUS_CARD, MMCE_NEXT_CHANNEL, MMCE_PREVIOUS_CHANNEL};
    static int last;
    const int i = menu("The MMCE card's virtual cards", items, 4, (unsigned)last);
    if (i < 0) return;
    last = i;
    const int error = mmce_control_command(bus, slot, commands[i]);
    for (unsigned k = 0; k < 60; ++k) {                  /* the card takes a second */
        video_begin();
        draw_page();
        video_end();
    }
    say(error ? "The card did not switch" : "Switched");
    read_again(slot);
}

/* ---- menus ---- */
static const char *to_other(unsigned from, int move) {
    if (move) return from ? "Move to slot 1" : "Move to slot 2";
    return from ? "Copy to slot 1" : "Copy to slot 2";
}

static void copy_to_other(const save_t *save, int move) {
    doing = move ? "Moving" : "Copying";
    int error = save_copy(side, save, 1);
    if (error == NOT_WANTED) return;
    if (!error && move) {
        error = save_change(side, save, 0);
        read_again(side);
    }
    told(error, move ? "Moved" : "Copied");
    read_again(side ^ 1u);
}

static void delete_save(const save_t *save) {
    if (!confirm("Delete this save?", "Delete")) return;
    told(save_change(side, save, 0), "Deleted; \"Show deleted saves\" can bring it back");
    read_again(side);
}

static void save_menu(void) {
    const slot_t *s = &slots[side];
    const char *items[6];
    int todo[6];
    unsigned n = 0;
    const save_t save = s->save[s->cursor.row];
    const int other = slots[side ^ 1u].state == READY;
    if (save.deleted) {
        items[n] = "Bring it back";
        todo[n++] = DO_UNDELETE;
    } else {
        if (other) {
            items[n] = to_other(side, 0);
            todo[n++] = DO_COPY;
            items[n] = to_other(side, 1);
            todo[n++] = DO_MOVE;
        }
        if (card.ready) {
            items[n] = "Save as a file on the SD card";
            todo[n++] = DO_TO_FILE;
        }
        items[n] = "Delete";
        todo[n++] = DO_DELETE;
    }
    const int choice = menu(save.title, items, n, 0);
    if (choice < 0) return;
    const int what = todo[choice];
    const int both = what == DO_COPY || what == DO_MOVE;
    if (!same_card(side) || (both && !same_card(side ^ 1u))) return;
    switch (what) {
    case DO_COPY:
    case DO_MOVE:
        copy_to_other(&save, what == DO_MOVE);
        break;
    case DO_TO_FILE:
        save_to_file(side, &save);
        break;
    case DO_DELETE:
        delete_save(&save);
        break;
    case DO_UNDELETE:
        told(save_change(side, &save, 1), "The save is back");
        read_again(side);
        break;
    }
}

static void copy_all(void) {
    save_t all[BLOCKS];
    unsigned room, good = 0;
    int error = 0;
    if (!same_card(side) || !same_card(side ^ 1u)) return;
    const unsigned n = saves_list(directory(side), all, 0, &room);
    static char line[64];
    for (unsigned i = 0; i < n; ++i) {
        unsigned k = str_put(line, 0, sizeof line, "Copying save ");
        k = str_number(line, k, sizeof line, i + 1);
        k = str_put(line, k, sizeof line, " of ");
        str_number(line, k, sizeof line, n);
        doing = line;
        error = save_copy(side, &all[i], 0);
        if (error && error != NO_ROOM) break;
        good += !error;
    }
    read_again(side ^ 1u);
    if (error && error != NO_ROOM) {
        told(error, "");
        return;
    }
    const char *const copied = good == 1 ? " save copied" : " saves copied";
    str_put(line, str_number(line, 0, sizeof line, good), sizeof line, copied);
    if (good < n) str_put(line, str_len(line), sizeof line, ", no room for the others");
    say(line);
}

static void toggle_deleted(void) {
    show_deleted ^= 1;
    for (unsigned i = 0; i < 2; ++i) {
        if (slots[i].state != READY) continue;
        slots[i].step = 0;
        list_saves(&slots[i]);
    }
}

static void card_menu(void) {
    const slot_t *s = &slots[side];
    const char *items[MENU_MAX];
    int todo[MENU_MAX];
    unsigned n = 0;
    if (s->state == READY && slots[side ^ 1u].state == READY && s->count) {
        items[n] = side ? "Copy all saves to slot 1" : "Copy all saves to slot 2";
        todo[n++] = DO_COPY_ALL;
    }
    if (card.ready && s->state != NOTHING) {
        items[n] = "Put a file from the SD card on it";
        todo[n++] = DO_FROM_FILE;
        items[n] = "Save the whole card as a file";
        todo[n++] = DO_CARD_TO_FILE;
    }
    if (s->mmce) {
        items[n] = "Change the virtual card";
        todo[n++] = DO_VIRTUAL;
    }
    items[n] = show_deleted ? "Hide deleted saves" : "Show deleted saves";
    todo[n++] = DO_SHOW_DELETED;
    if (s->state != NOTHING) {
        items[n] = "Format";
        todo[n++] = DO_FORMAT;
    }
    const int choice = menu(side ? "Memory card in slot 2" : "Memory card in slot 1", items, n, 0);
    if (choice < 0) return;
    switch (todo[choice]) {
    case DO_COPY_ALL:
        copy_all();
        break;
    case DO_CARD_TO_FILE:
        card_to_file(side);
        break;
    case DO_FROM_FILE:
        from_file(side);
        break;
    case DO_SHOW_DELETED:
        toggle_deleted();
        break;
    case DO_VIRTUAL:
        virtual_card(side);
        break;
    case DO_FORMAT:
        format(side);
        break;
    }
}

void cards_input(uint16_t press) {
    slot_t *s = &slots[side];
    if (press & (LEFT | L2)) side = 0;
    if (press & (RIGHT | R2)) side = 1;
    if (press & UP) cursor_move(&s->cursor, -1, s->count, rows(), 1);
    if (press & DOWN) cursor_move(&s->cursor, 1, s->count, rows(), 1);
    if (press & SQUARE) {
        read_again(side);
        return;
    }
    if (press & TRIANGLE) {
        card_menu();
        return;
    }
    if (press & CROSS) {
        if (s->state == READY && s->cursor.row < s->count && s->known > s->cursor.row) {
            save_menu();
        } else if (s->state == BLANK) {
            format(side);
        }
    }
}

/* The name of a slot, the free blocks and a mark for each of the 15. */
static void draw_head(const slot_t *s, const list_box_t *b, unsigned i, uint32_t ink) {
    char line[48];
    const int x = text(SMALL, b->x + 4, HEAD, i ? "Slot 2" : "Slot 1", ink);
    if (s->name[0]) text_n(SMALL, x + 10, HEAD, s->name, (unsigned)text_fit(SMALL, s->name, 100), theme->dim);
    if (s->state != READY) return;
    str_put(line, str_number(line, 0, sizeof line, s->free), sizeof line, " free");
    text(SMALL, b->x + b->w - 6 - text_width(SMALL, line), HEAD, line, ink);
    for (unsigned k = 0; k < BLOCKS; ++k) {
        const int unused = mc_dir_is_free(s->dir[k + 1]) || s->dir[k + 1][0] >> 4 == 10;
        const uint32_t color = unused ? mix(theme->back, theme->line, 90) : theme->accent;
        fill(b->x + 4 + (int)k * 15, HEAD + 11, 13, 4, color);
    }
}

/* What is said instead of a list of saves; 0: there is one. */
static const char *no_saves(const slot_t *s) {
    switch (s->state) {
    case NOTHING:
        return "No memory card";
    case READING:
        return "Reading";
    case BLANK:
        return "Not formatted";
    }
    return s->count ? 0 : "No saves";
}

static void draw_saves(slot_t *s, const list_box_t *b, unsigned i) {
    const list_box_t words = {b->x + 26, b->y, b->w - 26, b->rows, ROW_H, SMALL, 0, 0};
    char line[48];
    cursor_t shown = s->cursor;
    if (i == side) {
        list_focus(b, &s->cursor, s->count);
    } else {
        shown.row = ~0u;                  /* no row of the other slot is chosen */
    }
    for (unsigned k = s->cursor.first; k < s->count && k < s->cursor.first + b->rows; ++k) {
        const save_t *save = &s->save[k];
        const int y = b->y + 1 + (int)(k - s->cursor.first) * ROW_H;
        const uint32_t color = save->deleted ? theme->dim : theme->text;
        str_number(line, 0, sizeof line, save->blocks);
        list_text(&words, &shown, k, k < s->known ? save->title : save->code, 0, line, color);
        if (k < s->known && save->frames) {
            const unsigned pace = save->frames == 3 ? 11 : 16;
            const unsigned icon = i * ICONS_PER_SLOT + k * 3u + video_frame / pace % save->frames;
            icon_draw(icon, b->x + 6, y, 26, 16, save->deleted ? 56 : 128);
        }
    }
    list_scrollbar(b, &s->cursor, s->count);
}

static void draw_info(const slot_t *s) {
    char line[48];
    if (s->cursor.row >= s->count) return;
    const save_t *save = &s->save[s->cursor.row];
    const char *const unit = save->blocks == 1 ? " block" : " blocks";
    str_put(line, str_number(line, 0, sizeof line, save->blocks), sizeof line, unit);
    ui_info(save->code, line);
}

static void draw_slot(unsigned i) {
    slot_t *s = &slots[i];
    const int active = i == side;
    const list_box_t b = {LIST_X + (int)i * (HALF - 1), TOP, HALF - 7, rows(), ROW_H, SMALL, 0, 0};
    const uint32_t ink = active ? theme->accent : theme->dim;
    if (active) {
        const uint32_t color = mix(theme->back, theme->line, 70);
        fill(PAGE_X + 2 + (int)i * (HALF - 1), PAGE_Y + 1, HALF - 3, TOP - 4 - PAGE_Y, color);
    }
    draw_head(s, &b, i, ink);
    const char *const none = no_saves(s);
    if (none) {
        centered(SMALL, b.x, b.w, b.y + 50, none, theme->dim);
        return;
    }
    draw_saves(s, &b, i);
    if (active) draw_info(s);
}

void cards_draw(void) {
    fill(PAGE_X + HALF - 1, PAGE_Y, 2, PAGE_END - PAGE_Y, theme->line);
    fill(PAGE_X, TOP - 3, PAGE_W, 1, theme->line);
    for (unsigned i = 0; i < 2; ++i) draw_slot(i);
}
