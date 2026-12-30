/* The search for games, the list in its file, playlists, settings. */
#include "card.h"
#include "library.h"
#include "state.h"
#include "str.h"
static mcfs_t fs;
static unsigned more;                   /* times the first search showed what it has so far */
static int search(void) {
    int got; unsigned steps = 0, last = library()->count;
    more = 0; search_begin();
    while ((got = search_step(&fs)) == SEARCH_RUNS || got == SEARCH_MORE) {
        assert(++steps < 5000);
        if (got == SEARCH_MORE) { ++more; assert(library()->count > last); last = library()->count; }
    }
    return got;
}
static const game_t *find(const char *path) { for (unsigned i = 0; i < library()->count; ++i) if (!strcmp(game_path(&library()->games[i]), path)) return &library()->games[i]; return 0; }
static void text_of(const char *path, char *to) { const item_t *t = item(path); assert(t); memcpy(to, t->data, t->size); to[t->size] = 0; }
int main(void) {
    char text[4096], made[PATH_MAX]; game_t g; unsigned at, end;
    /* names */
    assert(disc_number("Game (Disc 2).mmcd", &at, &end) == 2 && at == 4 && end == 13);
    assert(disc_number("Game (USA) (Disc 1) (Rev 1).mmcd", &at, &end) == 1);
    assert(!disc_number("Game.mmcd", 0, 0) && !disc_number("Game (Disc).mmcd", 0, 0));
    assert(game_from_name("A/B/Game (Europe) (En,Fr).mmcd", &g) && g.kind == 0 && g.title == 4 && g.title_length == 4 && g.region == 'E');
    assert(game_from_name("Game (USA).m3u", &g) && g.kind == GAME_PLAYLIST && g.region == 'U');
    assert(game_from_name("prog.EXE", &g) && g.kind == GAME_PROGRAM);
    assert(!game_from_name("Game.cue", &g) && !game_from_name(".mmcd", &g));
    /* an empty card */
    assert(search() == SEARCH_SAME && library()->count == 0);
    /* discs in every order, with and without a playlist, a folder of its own, things to leave out */
    static const char *const tree[] = {"PS1/", "PS1/Zeta (USA).mmcd", "PS1/alpha (Europe).mmcd", "PS1/Long (USA) (Disc 1).mmcd", "PS1/Long (USA) (Disc 3).mmcd", "PS1/Long (USA) (Disc 2).mmcd",
        "PS1/Back/", "PS1/Back/Back (Japan) (Disc 3).mmcd", "PS1/Back/Back (Japan) (Disc 2).mmcd", "PS1/Back/Back (Japan) (Disc 1).mmcd",
        "PS1/With/", "PS1/With/With (Disc 2).mmcd", "PS1/With/With.m3u", "PS1/With/With (Disc 1).mmcd", "PS1/With/readme.txt",
        "PS1/Alone (Disc 2).mmcd", ".hidden/", ".hidden/No.mmcd", "MemoryCards/", "MemoryCards/No.mmcd", "MMCE-LAUNCHER/", "MMCE-LAUNCHER/Disc queue.m3u", "tool.exe"};
    for (unsigned i = 0; i < sizeof tree / sizeof *tree; ++i) put(tree[i]);
    assert(search() == SEARCH_NEW && more > 1);
    assert(library()->count == 7);
    static const char *const order[] = {"PS1/Alone (Disc 2).mmcd", "PS1/alpha (Europe).mmcd", "PS1/Back/Back (Japan) (Disc 1).mmcd", "PS1/Long (USA) (Disc 1).mmcd", "tool.exe", "PS1/With/With.m3u", "PS1/Zeta (USA).mmcd"};
    for (unsigned i = 0; i < 7; ++i) assert(!strcmp(game_path(&library()->games[i]), order[i]));
    assert(find(order[2])->kind == GAME_DISCS && find(order[2])->discs == 3 && find(order[3])->discs == 3 && !find(order[0])->kind);
    assert(search() == SEARCH_SAME);
    /* the file */
    assert(!library_save(&fs)); library_clear(); assert(!library()->count);
    assert(!library_load(&fs) && library()->count == 7 && find(order[5])->kind == GAME_PLAYLIST);
    assert(search() == SEARCH_SAME);
    item("MMCE-LAUNCHER/LIBRARY.DAT")->data[40] ^= 1; assert(library_load(&fs) && !library()->count);
    assert(search() == SEARCH_NEW && more);
    /* a playlist; the next search takes it instead of the discs */
    assert(!playlist_make(&fs, find(order[2]), made) && !strcmp(made, "PS1/Back/Back (Japan).m3u"));
    text_of(made, text); assert(!strcmp(text, "Back (Japan) (Disc 1).mmcd\nBack (Japan) (Disc 2).mmcd\nBack (Japan) (Disc 3).mmcd\n"));
    assert(search() == SEARCH_NEW && !more && library()->count == 7 && find(made)->kind == GAME_PLAYLIST && !find(order[2]));
    /* the card goes while the search runs */
    search_begin(); for (unsigned i = 0; i < 12; ++i) assert(search_step(&fs) == SEARCH_RUNS);
    broken = 1; int got; while ((got = search_step(&fs)) == SEARCH_RUNS) {} assert(got == SEARCH_FAILED); broken = 0;
    assert(library()->count == 7);
    for (unsigned i = 0; i < 4; ++i) assert(!files[i].open && !dirs[i].open);
    /* settings, recents, favourites */
    state_defaults(); assert(state.covers && !state.theme);
    for (unsigned i = 0; i < 15; ++i) { char p[8] = "a.mmcd"; p[0] = (char)('a' + i); recent_add(p, 0); }
    assert(state.recent_count == RECENT_MAX && !strcmp(state.recent[0].path, "o.mmcd"));
    recent_add("m.mmcd", 1); assert(state.recent_count == RECENT_MAX && !strcmp(state.recent[0].path, "m.mmcd") && state.recent[0].starts == 2 && !strcmp(state.recent[1].path, "o.mmcd"));
    recent_remove(0); assert(!strcmp(state.recent[0].path, "o.mmcd"));
    favourite_toggle(5); favourite_toggle(6); favourite_toggle(5); assert(!is_favourite(5) && is_favourite(6));
    state.theme = 3; assert(!state_save(&fs)); state_defaults(); assert(!state_load(&fs) && state.theme == 3 && is_favourite(6) && state.recent_count == RECENT_MAX - 1);
    /* a file of the first version, without the background, and of the second, without the link speed: the rest of it stays */
    careful_toggle(6); state.careful = 1; state.light = 2; assert(!state_save(&fs));
    for (unsigned version = 1; version <= 2; ++version) {
        item_t *const f = item("MMCE-LAUNCHER/STATE.DAT");
        const unsigned old = version == 1 ? __builtin_offsetof(state_t, background) : __builtin_offsetof(state_t, careful);
        assert(f->size == sizeof state && f->data[3] == '3');
        f->data[3] = (uint8_t)('0' + version); f->size = old;
        const uint32_t sum = checksum(f->data + 8, old - 8); memcpy(f->data + 4, &sum, 4); state_defaults();
        assert(!state_load(&fs) && state.theme == 3 && is_favourite(6) && state.background && !state.picture[0]);
        assert(state.light == version && !state.careful && !is_careful(6));
        state.light = 2; careful_toggle(6);
        assert(!state_save(&fs) && item("MMCE-LAUNCHER/STATE.DAT")->size == sizeof state && !state_load(&fs) && is_favourite(6) && is_careful(6));
    }
    item("MMCE-LAUNCHER/STATE.DAT")->data[30] ^= 1; assert(state_load(&fs) && !state.theme && state.covers);
    puts("library: ok"); return 0;
}
