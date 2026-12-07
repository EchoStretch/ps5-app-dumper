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

#include <stdint.h>

/* Copies one mounted DLC (a pfsmnt -ac folder) next to the app's dump,
   under its content id, and leaves an info file with it. Returns 0. */
int dump_dlc_folder(const char *sandbox, const char *name, const char *title_id, const char *dest);

int dump_ps5_ppsa_app(
    const char *sandbox,
    const char *app_folder,
    const char *usb_path,
    int do_decrypt,
    int do_elf2fself,
    int do_backport
);

/* Size and dump only the mounted app's eboot.bin; SELF inputs are decrypted
   and the published output must be a little-endian ELF64. */
int ps5_eboot_source_size(const char *sandbox, const char *app_folder, uint64_t *size);
int dump_ps5_ppsa_eboot_file(const char *sandbox, const char *app_folder, const char *dst_path);

#endif