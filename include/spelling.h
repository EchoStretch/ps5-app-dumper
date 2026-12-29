/* Copyright (C) 2026 zefie

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

/* The console does not tell upper from lower case in a game's files, so an
   update may call a file Il2Cpp.prx that the game calls il2Cpp.prx. Most
   drives a dump goes to do tell them apart, and in one folder the game's old
   file would stay next to the update's. */

#ifndef SPELLING_H
#define SPELLING_H

#include <stddef.h>

/* From here on what is in root already keeps its names. */
void spelling_begin(const char *root);
void spelling_end(void);
/* Gives a path below that root the names that are there. Does nothing
   outside of begin and end, and to names that are new. */
void spelling_fix(char *path);

/* 1 when the path exists, however it is spelled; it then has the names that
   are there. What is within the first root_len bytes is taken as it is. */
int  spelling_find(char *path, size_t root_len);

#endif /* SPELLING_H */
