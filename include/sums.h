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

/* The SHA-256 of every file a dump writes, worked out while it is copied and
   saved as "<folder>.sha256" next to each dump folder, for a computer to check
   its copy against (tools/verify-dumps). The hash is of what was read from the
   game, so a drive that wrote something else shows. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "dump_store.h"

#define SUMS_SUFFIX DUMP_SUMS_SUFFIX

void sums_reset(int on);        /* forget everything; collect from here on, or not */
int  sums_on(void);
/* first: the file's first bytes. Executables are changed after the copy, so
   those are hashed again, from the drive, when the list is written. */
void sums_add(const char *path, const uint8_t hash[32], const void *first, size_t size);
void sums_add_buffer(const char *path, const void *data, size_t size);
void sums_fail(const char *path);
void sums_forget(const char *folder);   /* all below it */
void sums_skip(const char *path);       /* not on the console, so not in the dump */
/* Takes over the list of a dump that is continued. -1 when there is none that
   is whole, or files are missing from the dump by it. */
int  sums_load(const char *folder);
/* Writes the lists of all folders below dest. Returns the files listed, -1
   when a list could not be written. */
int  sums_write(const char *dest, void (*step)(const char *what, int done, int total));
