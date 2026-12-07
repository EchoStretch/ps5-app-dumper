#define _POSIX_C_SOURCE 200809L
/* EBOOT-only extraction helpers for PS5 App Dumper.

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "eboot_only.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static int valid_title_id(const char *title_id)
{
    if (!title_id || strlen(title_id) != 9 || memcmp(title_id, "PPSA", 4) != 0) return 0;
    for (size_t i = 4; i < 9; i++)
        if (title_id[i] < '0' || title_id[i] > '9') return 0;
    return 1;
}

static int valid_version(const char *version)
{
    if (!version) return 0;
    for (const unsigned char *p = (const unsigned char *)version; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= 'a' && *p <= 'z') || *p == '.' || *p == '_' || *p == '-'))
            return 0;
    return 1;
}

int eboot_only_output_path(const char *dest, const char *title_id,
                           const char *version, char *out, size_t out_size)
{
    if (!dest || !*dest || !valid_title_id(title_id) || !valid_version(version) ||
        !out || out_size == 0) return -1;

    int n = version[0]
          ? snprintf(out, out_size, "%s/%s-%s-eboot.bin", dest, title_id, version)
          : snprintf(out, out_size, "%s/%s-eboot.bin", dest, title_id);
    if (n < 0 || (size_t)n >= out_size) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static int elf64_file(const char *path, int *is_elf)
{
    unsigned char header[64];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;

    size_t have = 0;
    int read_error = 0;
    while (have < sizeof(header)) {
        ssize_t n = read(fd, header + have, sizeof(header) - have);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { read_error = 1; break; }
        if (n == 0) break;
        have += (size_t)n;
    }
    close(fd);
    if (read_error) return -1;

    if (have < 4 || header[0] != 0x7f || header[1] != 'E' ||
        header[2] != 'L' || header[3] != 'F') {
        *is_elf = 0;
        return 0;
    }
    if (have < sizeof(header) || header[4] != 2 || header[5] != 1 ||
        header[6] != 1 || header[20] != 1 || header[21] != 0 ||
        header[22] != 0 || header[23] != 0 || header[52] != 64 || header[53] != 0)
        return -1;

    *is_elf = 1;
    return 0;
}

int eboot_only_dump_file(const char *src, const char *dst,
                         eboot_file_transform_fn copy_plain,
                         eboot_file_transform_fn decrypt_self,
                         void *ctx)
{
    if (!src || !*src || !dst || !*dst) return -1;

    struct stat st;
    if (stat(src, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return -1;

    int source_is_elf = 0;
    if (elf64_file(src, &source_is_elf) != 0) return -1;
    if (source_is_elf && !copy_plain) return -1;
    if (!source_is_elf && !decrypt_self) return -1;

    char temporary[PATH_MAX];
    int len = snprintf(temporary, sizeof(temporary), "%s.tmp.XXXXXX", dst);
    if (len < 0 || (size_t)len >= sizeof(temporary)) return -1;

    int fd = mkstemp(temporary);
    if (fd < 0) return -1;
    close(fd);

    int rc = source_is_elf ? copy_plain(src, temporary, ctx)
                           : decrypt_self(src, temporary, ctx);
    if (rc != 0) {
        unlink(temporary);
        return -2;
    }

    int output_is_elf = 0;
    if (elf64_file(temporary, &output_is_elf) != 0 || !output_is_elf) {
        unlink(temporary);
        return -3;
    }

    fd = open(temporary, O_RDWR);
    if (fd < 0 || fsync(fd) != 0) {
        if (fd >= 0) close(fd);
        unlink(temporary);
        return -4;
    }
    close(fd);

    if (rename(temporary, dst) != 0) {
        unlink(temporary);
        return -5;
    }
    return 0;
}
