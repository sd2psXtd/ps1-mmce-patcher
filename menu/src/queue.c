/* The disc queue. Needs str.c. */
#include "queue.h"
#include "str.h"

static struct {
    char path[QUEUE_MAX][PATH_MAX];
    unsigned count;
} queue;

unsigned queue_count(void) { return queue.count; }
void queue_clear(void) { queue.count = 0; }

unsigned queue_position(const char *path) {
    for (unsigned i = 0; i < queue.count; ++i) {
        if (str_same(queue.path[i], path)) return i + 1;
    }
    return 0;
}

int queue_toggle(const char *path) {
    const unsigned position = queue_position(path);
    if (position) {
        for (unsigned i = position - 1; i + 1 < queue.count; ++i) {
            copy(queue.path[i], queue.path[i + 1], PATH_MAX);
        }
        --queue.count;
        return 0;
    }
    if (queue.count >= QUEUE_MAX) return 0;
    str_put(queue.path[queue.count++], 0, PATH_MAX, path);
    return 1;
}

unsigned queue_playlist(char *to, unsigned room) {
    unsigned n = 0;
    for (unsigned i = 0; i < queue.count; ++i) {
        n = str_put(to, n, room, "/");
        n = str_put(to, n, room, queue.path[i]);
        n = str_put(to, n, room, "\n");
    }
    return n;
}
