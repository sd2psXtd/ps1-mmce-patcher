/* The folder of the games card that the Folders page shows: what in it can be opened or started. */
#ifndef FOLDER_H
#define FOLDER_H
#include "library.h"
void folder_load(void);                 /* reads and sorts the folder of folder_path() */
unsigned folder_count(void);
int folder_is_directory(unsigned i);
const char *folder_name(unsigned i);
const char *folder_path(void);          /* "": the card's top level */
void folder_path_of(unsigned i, char *to, unsigned room);      /* the path of an entry */
void folder_enter(unsigned i);          /* into a directory of the list, and loads it */
/* 0: at the top already; left: the name of the folder that was left */
int folder_up(char left[PATH_MAX]);
/* the folder of a game (title: where its name begins); no load */
void folder_set(const char *path, unsigned title);
void folder_forget(void);               /* the list is not valid any more */
void folder_reset(void);                /* and the top level is next: another card */
#endif
