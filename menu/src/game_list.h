/* Drawing the list pages: the rows, the cover of the chosen game beside them and the line about it. */
#ifndef GAME_LIST_H
#define GAME_LIST_H
int cover_here(const char *path);       /* the whole cover of this game is loaded */
void cover_draw(int x, int y, int w, int h);
void game_list_draw(void);
#endif
