/* Copyright (C) 2025 EchoStretch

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

/* The files the running dump wrote that are encrypted executables. Every
   writer reports the first bytes of what it writes, so the check at the end
   opens these few and not every file of the game: looking a file up by name
   is slow in an exFAT folder that holds tens of thousands. */
#pragma once

#include <stddef.h>

void        selflist_reset(void);
void        selflist_note(const char *path, const void *first, size_t size);
void        selflist_drop(const char *path);     /* it was removed from the dump */
int         selflist_count(void);
const char *selflist_at(int i);     /* valid until the next reset */
int         selflist_lost(void);    /* files that could not be noted */
int         is_self_magic(const void *first, size_t size);
