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

#include <sys/types.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "pfs.h"
#include "utils.h"
#include "selflist.h"
#include "sha256.h"
#include "spelling.h"
#include "sums.h"

#define BUFFER_SIZE   0x100000   /* 1 MB: from here on in blocks, read ahead */

/* ----------------------------------------------------------------- */
/*  Helper: safe string concatenation                                */
/* ----------------------------------------------------------------- */
static char *strcat_alloc(const char *a, const char *b)
{
    if (!a) a = "";
    if (!b) b = "";
    size_t len_a = strlen(a);
    size_t len_b = strlen(b);
    char *out = malloc(len_a + len_b + 2);
    if (!out) return NULL;
    memcpy(out, a, len_a);
    if (len_a && len_b) out[len_a] = '/';
    memcpy(out + len_a + (len_a && len_b ? 1 : 0), b, len_b);
    out[len_a + (len_a && len_b ? 1 : 0) + len_b] = '\0';
    return out;
}

/* ----------------------------------------------------------------- */
/*  Copy one file out of the image                                   */
/* ----------------------------------------------------------------- */
/* One block at a time: for files below BUFFER_SIZE, and for a mount that does
   not take asynchronous reads. */
static int copy_plain(int pfs_fd, uint64_t src_off, int out_fd, uint64_t size, SHA256_CTX *sum)
{
    if (!size) return 0;
    char *buf = malloc(size < BUFFER_SIZE ? (size_t)size : BUFFER_SIZE);
    uint64_t copied = 0;
    while (buf && copied < size && !abort_requested()) {
        size_t n = size - copied < BUFFER_SIZE ? (size_t)(size - copied) : BUFFER_SIZE;
        if (pread(pfs_fd, buf, n, (off_t)(src_off + copied)) != (ssize_t)n) break;
        if (pwrite(out_fd, buf, n, (off_t)copied) != (ssize_t)n) break;
        if (sum) sha256_update(sum, (uint8_t *)buf, n);
        copied += n;
        __atomic_fetch_add(&total_bytes_copied, n, __ATOMIC_RELAXED);
    }
    free(buf);
    return copied == size ? 0 : -1;
}

int unpfs_loose = 0;

/* path is below the dump folder, whose length is g_root */
static size_t g_root;

static int is_loose(int pfs_fd, uint64_t src_off, const char *path, uint64_t size)
{
    unsigned char first[4];
    const char *rel = path + g_root;
    while (*rel == '/') rel++;
    if (!strncasecmp(rel, "sce_sys/", 8)) return 1;
    if (size < sizeof(first)) return 0;
    /* one that cannot be read is copied, where that is noticed */
    return pread(pfs_fd, first, sizeof(first), (off_t)src_off) != sizeof(first) || is_self_magic(first, sizeof(first));
}

static int copy_chunk(int pfs_fd, uint64_t src_off, const char *dst_path,
                      uint64_t size, pfs_progress_cb progress)
{
    if (unpfs_loose) {
        char dir[1024];
        if (!is_loose(pfs_fd, src_off, dst_path, size)) {
            __atomic_fetch_add(&total_bytes_copied, size, __ATOMIC_RELAXED);
            return 0;
        }
        snprintf(dir, sizeof(dir), "%.*s", (int)(strrchr(dst_path, '/') - dst_path), dst_path);
        mkdirs(dir);
    }
    errno = 0;
    int out_fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (out_fd < 0) {
        copy_failed(dst_path, (long long)size, errno);
        sums_fail(dst_path);
        return -1;
    }

    SHA256_CTX ctx, *sum = sums_on() ? &ctx : NULL;
    unsigned char first[4] = {0};
    size_t head = size < sizeof(first) ? (size_t)size : sizeof(first);
    ssize_t got = head ? pread(pfs_fd, first, head, (off_t)src_off) : 0;

    if (got > 0) selflist_note(dst_path, first, (size_t)got);
    if (sum) sha256_init(sum);
    if (progress) progress(total_bytes_copied, folder_size_current, dst_path);

    static int no_aio;      /* this console's image mount refused it once */
    int ret = -1;
    if (size >= BUFFER_SIZE && !no_aio) {
        const size_t before = total_bytes_copied;
        ret = fs_copy_range(pfs_fd, (off_t)src_off, out_fd, (size_t)size, sum);
        if (ret != 0 && !copy_stalled && total_bytes_copied == before &&
            (errno == EOPNOTSUPP || errno == ENOSYS || errno == EINVAL)) {
            write_log(g_log_path, "PFS image: no asynchronous reads (errno %d), copying block by block", errno);
            no_aio = 1;
            if (sum) sha256_init(sum);
        }
    }
    if (size < BUFFER_SIZE || no_aio)
        ret = copy_plain(pfs_fd, src_off, out_fd, size, sum);

    int err = ret != 0 ? errno : 0;
    /* closing a file with a transfer pending can hang as well */
    if (!(ret != 0 && copy_stalled) && close(out_fd) != 0 && ret == 0) { ret = -1; err = errno; }

    if (ret != 0) {
        sums_fail(dst_path);
        if (!abort_requested()) copy_failed(dst_path, (long long)size, err);
    }
    else if (sum) {
        uint8_t hash[32];
        sha256_final(sum, hash);
        sums_add(dst_path, hash, first, got > 0 ? (size_t)got : 0);
    }
    return ret;
}

/* ----------------------------------------------------------------- */
/*  Recursive parser with progress                                   */
/* ----------------------------------------------------------------- */
static void parse_dir(int pfs_fd, const struct pfs_header_t *hdr,
                      const struct di_d32 *inodes,
                      uint32_t ino, int level,
                      const char *parent_path,
                      int dry_run,
                      pfs_progress_cb progress,
                      uint64_t *total_size)
{
    const struct di_d32 *node = &inodes[ino];

    for (uint32_t b = 0; b < node->blocks; ++b) {
        uint32_t db  = node->db[0] + b;
        uint64_t pos = (uint64_t)hdr->blocksz * db;
        uint64_t end = pos + node->size;

        while (pos < end) {
            if (abort_requested() || copy_stalled) return;
            if (!dry_run && copy_target_gone && copy_target_gone(parent_path)) return;

            struct dirent_t ent;
            if (lseek(pfs_fd, pos, SEEK_SET) < 0 ||
                read(pfs_fd, &ent, sizeof(ent)) != sizeof(ent))
                return;

            if (ent.type == 0) return;

            char *name = malloc(ent.namelen + 1);
            if (!name) return;
            name[ent.namelen] = '\0';
            if (level > 0) {
                if (lseek(pfs_fd, pos + sizeof(ent), SEEK_SET) < 0 ||
                    read(pfs_fd, name, ent.namelen) != ent.namelen) {
                    free(name);
                    return;
                }
            } else {
                name[0] = '\0';
            }

            char *full_path = strcat_alloc(parent_path, name);
            free(name);
            if (!full_path) return;
            if (!dry_run) spelling_fix(full_path);

            if (ent.type == 2 && level > 0) {
                if (dry_run) {
                    *total_size += inodes[ent.ino].size;
                } else {
                    uint64_t off = (uint64_t)hdr->blocksz * inodes[ent.ino].db[0];
                    copy_chunk(pfs_fd, off, full_path, inodes[ent.ino].size, progress);
                }
            } else if (ent.type == 3) {
                if (!dry_run && !unpfs_loose) mkdir(full_path, 0777);
                parse_dir(pfs_fd, hdr, inodes, ent.ino, level + 1,
                          full_path, dry_run, progress, total_size);
            }

            free(full_path);
            pos += ent.entsize;
        }
    }
}

/* ----------------------------------------------------------------- */
/*  Public entry point – with progress                               */
/* ----------------------------------------------------------------- */
int unpfs(const char *pfs_path, const char *out_dir, pfs_progress_cb progress)
{
    if (!pfs_path || !out_dir) return -1;

    int ret = 0;
    int pfs_fd = open(pfs_path, O_RDONLY, 0);
    if (pfs_fd < 0) return -1;

    struct pfs_header_t *hdr = malloc(sizeof(*hdr));
    if (!hdr) { close(pfs_fd); return -1; }

    if (lseek(pfs_fd, 0, SEEK_SET) < 0 ||
        read(pfs_fd, hdr, sizeof(*hdr)) != sizeof(*hdr)) {
        free(hdr); close(pfs_fd); return -1;
    }

    size_t inode_count = (size_t)hdr->ndinode;
    struct di_d32 *inodes = calloc(inode_count, sizeof(struct di_d32));
    if (!inodes) { free(hdr); close(pfs_fd); return -1; }

    uint32_t ix = 0;
    for (uint32_t i = 0; i < hdr->ndinodeblock; ++i) {
        size_t per_block = hdr->blocksz / sizeof(struct di_d32);
        for (uint32_t j = 0; j < per_block && ix < inode_count; ++j) {
            uint64_t off = (uint64_t)hdr->blocksz * (i + 1) +
                           sizeof(struct di_d32) * j;
            if (lseek(pfs_fd, off, SEEK_SET) < 0 ||
                read(pfs_fd, &inodes[ix], sizeof(struct di_d32)) != sizeof(struct di_d32))
                goto cleanup;
            ++ix;
        }
    }

    /* === DRY RUN: calculate total size === */
    uint64_t total_size = 0;
    parse_dir(pfs_fd, hdr, inodes, (uint32_t)hdr->superroot_ino,
              0, out_dir, 1, NULL, &total_size);

    /* === SET GLOBAL PROGRESS STATE === */
    folder_size_current = total_size;
    total_bytes_copied = 0;
    copy_start_time = time(NULL);
    current_copied[0] = '\0';

    const int failed_before = copy_failed_count;

    /* === CREATE ROOT DIR === */
    mkdir(out_dir, 0777);
    g_root = strlen(out_dir);

    /* === REAL EXTRACTION WITH PROGRESS === */
    parse_dir(pfs_fd, hdr, inodes, (uint32_t)hdr->superroot_ino,
              0, out_dir, 0, progress, NULL);
    ret = copy_failed_count > failed_before ? -1 : 0;

cleanup:
    free(inodes);
    free(hdr);
    if (copy_stalled) return -1;    /* a read may still be pending on it */
    close(pfs_fd);
    return ret;
}