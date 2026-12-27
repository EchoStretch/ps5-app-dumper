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

/* Files the game's folder lists but the console never downloaded: those of
   PlayGo chunks it does not want, other languages mostly. Reading one can hang
   for good, and the shutdown after it as well (seen on 14.10), so they have to
   be known before the copy starts. */
#pragma once

#include <stdint.h>

/* sce_sys: the folder with the package's playgo-chunk.dat and playgo-ficm.dat.
   Returns how many files of game will be left out, or -1 when some are not
   here and it cannot be told which. Forgets the game before. */
int      playgo_skip_load(const char *title_id, const char *sce_sys, const char *game);
void     playgo_skip_reset(void);
int      playgo_skip(const char *path);     /* 1: leave this one out */
uint64_t playgo_skip_bytes(void);
int      playgo_skip_count(void);
