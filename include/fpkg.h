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
   and patch are the folders below work. 0, or -1 and why. */
int fpkg_begin(const char *work, const char *app_dir, const char *dump, const char *patch_dir, const char *patch,
               gpudec_step_t step, char *err, size_t err_size);

/* Adds the decrypted executables, checks the package and moves it to dest. Its
   path goes to out. */
int fpkg_finish(const char *work, const char *dest, const char *dump, const char *patch,
                gpudec_step_t step, char *out, size_t out_size, char *err, size_t err_size);

/* Removes the working folder and nothing else. 0 when it is gone. */
int fpkg_discard(const char *dest, const char *title_id);

/* The working folders below dest, as dump_list_incomplete() lists dumps. */
int fpkg_list(const char *dest, dump_entry_t *out, int max);

#endif
