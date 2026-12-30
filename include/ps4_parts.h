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

/* What of a PS4 game and its update never arrived on the console: PlayGo
   chunks it does not want, other languages mostly. The mounted image lists
   their files all the same, and reading one can hang for good, so they have to
   be known before anything is read. */
#pragma once

#include <stdint.h>

#include "pfs.h"

/* app_dir, patch_dir: the folders below pfsmnt, patch_dir "" when no update is
   mounted. split: as in config.ini, the halves the dump will have. Returns 0,
   or -1 when files of those are missing and it cannot be told which. Forgets
   the title before. */
int  ps4_parts_load(const char *app_dir, const char *patch_dir, int split);

/* 1 when the game or its update is not all here, also when only the other one
   is dumped, and when it cannot be told which files are missing */
int  ps4_parts_incomplete(void);

/* What is left out of the game (0) or the update (1), NULL when nothing is. */
const pfs_holes_t *ps4_parts_holes(int update);
/* 1 for a path of the mounted game or update when some of its files are left out */
int  ps4_parts_has_holes(const char *mounted);

/* Of all files that will be dumped, 0 when that could not be found out. */
uint64_t ps4_parts_bytes(void);
int      ps4_parts_left_out(void);
