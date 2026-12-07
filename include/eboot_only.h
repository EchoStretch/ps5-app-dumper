/* EBOOT-only extraction interface for PS5 App Dumper.

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/
#ifndef EBOOT_ONLY_H
#define EBOOT_ONLY_H

#include <stddef.h>

/* Build a stable, traversal-safe output path for a PS5 title's EBOOT. */
int eboot_only_output_path(const char *dest, const char *title_id,
                           const char *version, char *out, size_t out_size);

/* A transform writes one source file to the supplied destination path. */
typedef int (*eboot_file_transform_fn)(const char *src, const char *dst, void *ctx);

/* Copy an already-plain ELF64 EBOOT or decrypt a SELF into a temporary file,
   verify the result is a little-endian ELF64, then atomically publish it at dst.
   The caller controls overwrite policy before calling this function. */
int eboot_only_dump_file(const char *src, const char *dst,
                         eboot_file_transform_fn copy_plain,
                         eboot_file_transform_fn decrypt_self,
                         void *ctx);

#endif
