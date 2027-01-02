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

/* A PS4 game dumped straight into a package, without a copy of all its files.

   The console decrypts executables only once the game is closed, and the rest
   can only be read while it runs. So a folder of our own below the dump folder
   gets what is small or encrypted (sce_sys and the executables, as any dump
   would), a helper packs everything else from the running game, the executables
   are decrypted in the folder, and the helper adds them. The helper is Dump
   Forge's package writer (crates/ps4-fpkg-helper there), started like the
   decryption helper. A dump that was interrupted goes on from the folder. */
#ifndef FPKG_H
#define FPKG_H

#include <stddef.h>
#include <stdint.h>

#include "dump_store.h"
#include "gpudec.h"

#define FPKG_WORK_PREFIX "fpkg-"        /* "fpkg-CUSA01234" */

/* What a dump of this title is told with "PS4 output: fPKG": the folders are
   apart, and the helper signs. Turns the setting off for a PS5 title. */
void fpkg_settings(dumper_config_t *cfg, int is_ps4);

void fpkg_work_dir(const char *dest, const char *title_id, char *out, size_t out_size);

/* dump_presence() for either kind of dump, cfg as fpkg_settings() left it. */
dump_presence_t fpkg_presence(const char *dest, const char *title_id, int is_ps4, const dumper_config_t *cfg);

/* 1 when the package was begun and only lacks its executables. */
int fpkg_begun(const char *work);

/* What the title's packages take on the console, 0 when that is not known.
   Compressed the same way, ours takes about as much. */
uint64_t fpkg_installed_size(const char *title_id);

/* Packs the running game into work. patch_dir "" when there is no update; dump
   and patch are the folders below work. apart: the update gets a package of its
   own instead of going into the game's. 0, or -1 and why. */
int fpkg_begin(const char *work, const char *app_dir, const char *dump, const char *patch_dir, const char *patch, int apart,
               gpudec_step_t step, char *err, size_t err_size);

/* Adds the decrypted executables, checks the package and moves it to dest, with
   the DLC that wait for it. Its path goes to out. */
int fpkg_finish(const char *work, const char *dest, const char *title_id, const char *dump, const char *patch,
                gpudec_step_t step, char *out, size_t out_size, char *err, size_t err_size);

/* What fpkg_begin() leaves out of a PS5 game, when there is such a list. */
void fpkg_skip_path(const char *work, char *out, size_t out_size);

/* Where things go: the package alone is dest/[Title]-[CUSA01234].pkg. With DLC
   or an update of its own there is a folder of that name with the package in it
   and DLC/ and Updates/ beside it. */

/* The DLC folder of a game that is dumped already, or is going to be, below
   dest. With make it is there afterwards, and a package that was alone has
   moved into the game's folder. */
void fpkg_dlc_dir(const char *dest, const char *title_id, const char *title, int make, char *out, size_t out_size);
/* The one a package under way collects its DLC in, below its working folder. */
void fpkg_dlc_waiting(const char *work, char *out, size_t out_size);
/* Removes a DLC folder, and the game's, that nothing was put into. */
void fpkg_dlc_dir_drop(const char *dlc);

/* Whether DLC packages are named by their title from now on, or by their
   content id. Either is found again. */
void fpkg_dlc_titles(int on);

/* 1 when the package of this DLC (its folder below pfsmnt) is in dlc. */
int fpkg_dlc_there(const char *dlc, const char *name);

/* Packs a mounted DLC of a game into dlc. 0, or -1 and
   why; nothing is left in dlc then. */
int fpkg_dlc(const char *dest, const char *title_id, const char *name, const char *dlc,
             gpudec_step_t step, char *err, size_t err_size);

/* The same for an installed one without files, which is never mounted: made of
   what its own package tells in the clear. */
int fpkg_dlc_empty(const char *dest, const char *title_id, const char *name, const char *dlc,
                   gpudec_step_t step, char *err, size_t err_size);

/* Makes the packages of the DLC that hold no files and only unlock what the
   game has: those the console's account owns. Returns how many, -1 and why.
   Those with files that are not installed are named in the log, but a PS5 one too
   small to hold any gets a package as well, unless there is one in there: that
   may have been made of the installed DLC. */
int fpkg_owned(const char *dlc, const char *there, const char *title_id, gpudec_step_t step, char *err, size_t err_size);

/* For dumps into folders, which may be on a network share the package writer
   does not see: the packages above are made in a folder on the console, and
   fpkg_deliver() copies them to dlc, which is made when there is one. It
   returns how many arrived and removes that folder. */
void fpkg_stage(const char *title_id, char *out, size_t out_size);
int  fpkg_deliver(const char *title_id, const char *stage, const char *dlc);

/* Removes the working folder and nothing else. 0 when it is gone. */
int fpkg_discard(const char *dest, const char *title_id);

/* The working folders below dest, as dump_list_incomplete() lists dumps. */
int fpkg_list(const char *dest, dump_entry_t *out, int max);

#endif
