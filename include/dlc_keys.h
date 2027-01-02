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

/* The entitlement keys of a game's DLC, of a PS4 one the same way as of a PS5 one. A game can ask the console for a
   DLC's key and not take the DLC without the right one, and Sony's is only in
   the console's licence: a package made here needs it, and after a factory
   reset it is gone. So they are kept in a text file, a line of
   "<label> <32 hex digits>" for each, as Dump Forge reads them.

   The console says them only to the running game, so a helper asks in its
   place (tools/dlckeys). The licence of a package that is not Sony's hides
   Sony's own, even after that package is deleted: the key it tells is the one
   somebody built in, which is not kept as the real one. */
#ifndef DLC_KEYS_H
#define DLC_KEYS_H

#include <stddef.h>

#include "gpudec.h"

#define DLC_KEYS_ARGS GPUDEC_WORK "/dlc-keys-args"
#define DLC_KEYS_MAX  256

/* where the licences of packages that are not Sony's are, "fake<...>.rif" */
#ifndef DLC_KEYS_LICENCES
#define DLC_KEYS_LICENCES "/user/license"
#endif

/* Where asking is proven. It changes kernel memory, if only our own process's,
   so elsewhere a dump does not do it unasked. */
static inline int dlc_keys_proven(unsigned fw) { return fw == 0x1410; }

typedef struct {
    int listed;     /* DLC the game sees */
    int real;       /* keys of Sony's */
    int zero;       /* told as all zeros: a DLC without one, or a licence the console lacks */
    int unread;     /* not asked for: the setting, or the firmware */
    int fake;       /* hidden behind a licence that is not Sony's */
} dlc_keys_t;

/* Asks the console for the DLC keys of a running title, which those
   below then go by. 0, or -1 and why. */
int dlc_keys_read(const char *title_id, dlc_keys_t *out, char *err, size_t err_size);

/* How many of the DLC the title sees have a key, by the account's list, that is
   not known, with what dlc_keys_load() had. */
int dlc_keys_missing(const char *title_id);

/* Takes the keys a file has for DLC whose key is not known otherwise. */
void dlc_keys_load(const char *path);

/* Writes all that are known. 1 when there is a file with keys now, 0 when there
   are none to write, -1 when it could not be written. */
int dlc_keys_save(const char *path);

/* The key of a DLC of the last title read, 32 hex digits, all zeros when the
   console told that, or NULL when it is not known. */
const char *dlc_keys_of(const char *label);

/* Mounts an installed DLC for the running title, which has not done so itself,
   and puts it away again: point is where the game would find it. The console
   takes 64 at a time (0x80d90006). 0, or -1 and why. */
int dlc_mount(const char *title_id, const char *label, char *point, size_t point_size, char *err, size_t err_size);
int dlc_unmount(const char *title_id, const char *point, char *err, size_t err_size);

/* Forgets them. */
void dlc_keys_reset(void);

/* One line of the helper's: 0 when it was a DLC's. */
int dlc_keys_line(const char *line);

#endif
