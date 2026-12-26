#ifndef SAVES_H
#define SAVES_H
/* Memory card directories: what is on a card, where a save fits. No access to a card in here. */
#include "card/mc_directory.h"
#include <stdint.h>
typedef struct {
    unsigned block, blocks, chain[15];
    int deleted;
    unsigned frames;                    /* of the icon: 1..3; 0: none */
    char code[24], title[68];           /* BASLUS-00594..., ISO 8859-1 */
    uint8_t palette[32];
} save_t;
/* The saves in the order of their blocks. deleted: also those that can be brought back whole. free: blocks. */
unsigned saves_list(const uint8_t dir[16][128], save_t to[15], int deleted, unsigned *free);
void save_title(save_t *v, const uint8_t title_sector[128]);          /* title and number of pictures from the first sector */
int saves_same(const uint8_t *a, const uint8_t *b);                   /* two directory entries: the same name */
int saves_room(const uint8_t dir[16][128], unsigned count, unsigned to[15]);   /* blocks to write to; never used ones first */
int saves_fits(const uint8_t dir[16][128], const uint8_t *entry, unsigned blocks);   /* also counts the save it would replace */
void saves_entry(uint8_t entry[128], const uint8_t *head, const unsigned *to, unsigned count, unsigned i);
void saves_blank_sector(unsigned sector, uint8_t bytes[128]);         /* of a freshly formatted card */
void saves_file_name(char *to, unsigned room, const save_t *v);       /* without suffix */
#endif
