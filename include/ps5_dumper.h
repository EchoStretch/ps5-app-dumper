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

#ifndef PS5_DUMPER_H
#define PS5_DUMPER_H

/* Copies one mounted DLC (a pfsmnt -ac folder) next to the app's dump,
   under its content id, and leaves an info file with it. Returns 0. */
/* What a DLC's mount lacks: the sce_sys of its installed package and its icon. */
void ps5_copy_appmeta(const char *title_id, const char *dst_game, const char *logpath);
void dump_dlc_metadata(const char *title_id, const char *dlc_name, const char *dst);

int dump_dlc_folder(const char *sandbox, const char *name, const char *title_id, const char *dest);

/* returned when files are missing on the console and it is not known which */
#define DUMP_PARTS_UNKNOWN (-4)
/* returned when the files that are here take more than dump_room */
#define DUMP_NO_ROOM (-5)
extern uint64_t dump_room;      /* bytes the game's files may take, 0: not asked */

int dump_ps5_ppsa_app(
    const char *sandbox,
    const char *app_folder,
    const char *usb_path,
    int do_decrypt,
    int do_elf2fself,
    int do_backport
);

#endif