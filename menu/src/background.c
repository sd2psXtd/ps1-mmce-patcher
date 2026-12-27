#include "background.h"
#include "details.h"
#include "library.h"
#include "state.h"
#include "str.h"
#include "ui.h"
#include "video.h"
#define FOLDER HOME "/BACKGROUNDS"
enum { PICTURES_MAX = 48, ROW = SCREEN_W, STEP_ROWS = 4, TRIES = 3 };
static char names[PICTURES_MAX][PICTURE_NAME]; static unsigned count;
/* Blob "MCV1" as covers have it (details.c), 512 x 240; spare[0]: checksum of all behind the head. */
typedef struct { char magic[4]; uint16_t width, height; uint32_t sum, spare; } head_t;
static enum { IDLE, OPEN, ROWS } step;
static uint8_t file = 0xff; static unsigned rows, tries; static uint32_t sum; static head_t head;
int background_bad; static int whole; static uint32_t shown_from;
static uint32_t buffer[STEP_ROWS * ROW / 4];

static void again(void) { whole = background_bad = 0; rows = 0; step = state.background == BACKGROUND_PICTURE ? OPEN : IDLE; }
static void close_file(mcfs_t *fs) { if (file != 0xff) { mcfs_file_t f = {file}; (void)mcfs_close(fs, &f); } file = 0xff; }
void background_stop(mcfs_t *fs) { close_file(fs); if (step != IDLE) again(); }
void background_forget(void) { file = 0xff; count = 0; step = IDLE; }
static int before(const char *a, const char *b) { while (*a && lower((uint8_t)*a) == lower((uint8_t)*b)) { ++a; ++b; } return lower((uint8_t)*a) < lower((uint8_t)*b); }
void background_find(mcfs_t *fs) {
    mcfs_dir_t d;
    count = 0; tries = 0; file = 0xff;
    if (!mcfs_opendir(fs, FOLDER, &d)) {
        while (count < PICTURES_MAX && !mcfs_readdir(fs, &d))
            if (d.type == MMCE_FS_TYPE_FILE && d.name[0] != '.' && str_len(d.name) < PICTURE_NAME && has_suffix(d.name, ".mcv")) str_put(names[count++], 0, PICTURE_NAME, d.name);
        (void)mcfs_closedir(fs, &d);
    }
    for (unsigned i = 1; i < count; ++i)                /* by name */
        for (unsigned k = i; k && before(names[k], names[k - 1]); --k) { char name[PICTURE_NAME]; copy(name, names[k], PICTURE_NAME); copy(names[k], names[k - 1], PICTURE_NAME); copy(names[k - 1], name, PICTURE_NAME); }
    again();
}
/* An answer got lost, or bytes changed on their way. */
static int failed(mcfs_t *fs) {
    (void)mmce_fs_abort(fs->bus, fs->slot);
    close_file(fs); again();
    if (++tries >= TRIES) { step = IDLE; background_bad = 1; }
    return 1;
}
static int get(mcfs_t *fs, void *to, unsigned bytes) { mcfs_file_t f = {file}; uint32_t got = 0; return !mcfs_read(fs, &f, to, bytes, &got) && got == bytes; }
int background_step(mcfs_t *fs) {
    if (step == IDLE) return 0;
    if (step == OPEN) {
        char path[PATH_MAX]; mcfs_file_t f;
        str_put(path, str_put(path, 0, sizeof path, FOLDER "/"), sizeof path, state.picture);
        const int error = mcfs_open(fs, path, MMCE_FS_OPEN_READ, &f);
        if (error < 0) return failed(fs);
        if (error) { step = IDLE; background_bad = 1; return 1; }
        file = f.handle;
        if (!get(fs, &head, sizeof head)) return failed(fs);
        if (head.magic[0] != 'M' || head.magic[1] != 'C' || head.magic[2] != 'V' || head.magic[3] != '1' || head.width != SCREEN_W || head.height != SCREEN_H) { close_file(fs); step = IDLE; background_bad = 1; return 1; }
        if (!get(fs, buffer, 512)) return failed(fs);
        backdrop_palette((const uint16_t *)buffer);
        sum = checksum(buffer, 512); step = ROWS;
        return 1;
    }
    if (!get(fs, buffer, sizeof buffer)) return failed(fs);
    backdrop_rows(rows, STEP_ROWS, (const uint8_t *)buffer);
    sum = checksum_on(sum, buffer, sizeof buffer);
    if ((rows += STEP_ROWS) < SCREEN_H) return 1;
    if (head.sum && head.sum != sum) return failed(fs);
    close_file(fs);
    step = IDLE; whole = 1; tries = 0; shown_from = video_frame;
    return 1;
}
static unsigned which(void) {
    unsigned i = 0;
    if (state.background != BACKGROUND_PICTURE) return state.background;
    while (i < count && !str_same(names[i], state.picture)) ++i;
    return BACKGROUND_PICTURE + i;                  /* count: it is not on the card */
}
void background_change(int by) {
    const unsigned all = BACKGROUND_PICTURE + count, now = which(), to = now >= all ? 0 : (now + all + (unsigned)by) % all;
    state.background = (uint8_t)(to < BACKGROUND_PICTURE ? to : BACKGROUND_PICTURE);
    if (to >= BACKGROUND_PICTURE) str_put(state.picture, 0, sizeof state.picture, names[to - BACKGROUND_PICTURE]);
    tries = 0; again();
}
const char *background_name(void) {
    static const char *const built_in[] = {"Plain", "Gradient", "Shapes", "Stars", "Cover of the game"};
    static char line[PICTURE_NAME]; const unsigned length = str_len(state.picture);
    if (state.background < BACKGROUND_PICTURE) return built_in[state.background];
    latin1(line, sizeof line, state.picture, length > 4 ? length - 4 : 0);
    return line;
}
const char *background_light(void) { static const char *const n[LIGHTS] = {"Dark", "Medium", "Bright", "Full"}; return n[state.light % LIGHTS]; }

/* On a light theme a picture is made paler instead of darker: the text there is dark. */
static unsigned strength(void) { static const uint8_t dark[LIGHTS] = {36, 60, 88, 128}; return theme->light ? 128 : dark[state.light % LIGHTS]; }
static void veil(void) { if (theme->light) for (unsigned i = state.light % LIGHTS; i < 3; ++i) shade(0, 0, SCREEN_W, SCREEN_H, theme->back); }
static unsigned faded(unsigned light, uint32_t from) { const uint32_t age = video_frame - from; return age < 16 && !theme->light ? light * age / 16u : light; }

static const int8_t sine[17] = {0, 25, 49, 71, 90, 106, 117, 125, 127, 125, 117, 106, 90, 71, 49, 25, 0};
static int wave(unsigned a) { a &= 31u; return a <= 16 ? sine[a] : -sine[a - 16]; }
static void stroke(int x0, int y0, int x1, int y1, uint32_t c) { line(x0, y0, x1, y1, c); line(x0 + 1, y0, x1 + 1, y1, c); }
/* The pad's four symbols in outlines, moving slowly to the left */
static void shapes(void) {
    static const struct { int16_t x; uint8_t y, r, what; } all[] = {{30, 60, 26, 0}, {130, 170, 34, 1}, {190, 66, 18, 2}, {262, 134, 30, 3}, {346, 60, 34, 1}, {402, 180, 24, 0}, {470, 100, 28, 2}, {546, 190, 20, 3}};
    static const uint32_t colors[] = {0xf0a064, 0x5858f0, 0xe078e8, 0x90d040};
    for (unsigned i = 0; i < sizeof all / sizeof *all; ++i) {
        const int r = all[i].r, w = r * 8 / 5, y = all[i].y, x = (int)(((unsigned)all[i].x + 640u * 64u - video_frame / 6u) % 640u) - 64;
        const uint32_t c = mix(theme->back, colors[all[i].what], theme->light ? 90 : 44 + 24 * (state.light % LIGHTS));
        switch (all[i].what) {
        case 0: stroke(x - w, y - r, x + w, y + r, c); stroke(x - w, y + r, x + w, y - r, c); break;
        case 1: for (unsigned a = 0; a < 32; ++a) stroke(x + wave(a + 8) * w / 127, y + wave(a) * r / 127, x + wave(a + 9) * w / 127, y + wave(a + 1) * r / 127, c); break;
        case 2: stroke(x - w, y - r, x + w, y - r, c); stroke(x - w, y + r, x + w, y + r, c); stroke(x - w, y - r, x - w, y + r, c); stroke(x + w, y - r, x + w, y + r, c); break;
        default: stroke(x, y - r, x + w, y + r, c); stroke(x + w, y + r, x - w, y + r, c); stroke(x - w, y + r, x, y - r, c);
        }
    }
}
static void stars(void) {
    uint32_t seed = 12345;
    for (unsigned i = 0; i < 72; ++i) {
        seed = seed * 1103515245u + 12345u;
        const unsigned far = i % 3u, x = ((seed >> 16) + 0x100000u - video_frame / (1u + far)) % SCREEN_W, y = (seed >> 4) % SCREEN_H;
        fill((int)x, (int)y, 2, 1, mix(theme->back, theme->text, (theme->light ? 90 : 90 + 50 * (state.light % LIGHTS)) >> (far == 2)));
    }
}
void background_draw(void) {
    static struct { unsigned slot, width, height; uint32_t from; } cover;
    if (details.width && details.rows == details.height) { cover.slot = details.slot; cover.width = details.width; cover.height = details.height; cover.from = details.shown_from; }
    if (state.background == BACKGROUND_GRADIENT) { gradient(0, 0, SCREEN_W, SCREEN_H, theme->back, theme->back2); return; }
    fill(0, 0, SCREEN_W, SCREEN_H, theme->back);
    switch (state.background) {
    case BACKGROUND_SHAPES: shapes(); break;
    case BACKGROUND_STARS: stars(); break;
    case BACKGROUND_COVER: if (cover.width) { picture_draw(cover.slot, 0, -40, SCREEN_W, 320, cover.width, cover.height, faded(strength(), cover.from)); veil(); } break;
    case BACKGROUND_PICTURE: if (whole) { backdrop_draw(faded(strength(), shown_from)); veil(); } break;
    }
    if (state.background >= BACKGROUND_COVER && !theme->light && state.light % LIGHTS == LIGHTS - 1) shade(PAGE_X, PAGE_Y, PAGE_W, PAGE_H, theme->back);   /* as bright as it is: only around the lists */
}
