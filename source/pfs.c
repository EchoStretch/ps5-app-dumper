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
/*  What is not on the console                                       */
/* ----------------------------------------------------------------- */
enum { HERE, GONE, TORN };

static int whereabouts(const pfs_holes_t *holes, uint64_t from, uint64_t size)
{
    if (!holes || !size) return HERE;
    const uint64_t to = from + size;
    if (to < from || to > holes->end) return TORN;
    for (int i = 0; i < holes->count; i++) {
        const pfs_hole_t *h = &holes->at[i];
        if (h->to <= from) continue;
        if (h->from >= to) break;
        return h->from <= from && to <= h->to ? GONE : TORN;
    }
    return HERE;
}

/* With game and update in one folder, the game's file may be there already. It
   would pass for the update's, which is not on the console. */
static void leave_out(const char *path)
{
    if (unlink(path) == 0) selflist_drop(path);
    sums_skip(path);
}

typedef struct {
    int                  fd;
    struct pfs_header_t  hdr;
    struct di_d32       *inodes;
    const pfs_holes_t   *holes;
} image_t;

static void image_close(image_t *im)
{
    free(im->inodes);
    if (!copy_stalled) close(im->fd);   /* a read may still be pending on it */
}

static int image_open(image_t *im, const char *path, const pfs_holes_t *holes)
{
    *im = (image_t){ .fd = open(path, O_RDONLY, 0), .holes = holes };
    if (im->fd < 0) return -1;

    const struct pfs_header_t *hdr = &im->hdr;
    if (whereabouts(holes, 0, sizeof(*hdr)) != HERE ||
        pread(im->fd, &im->hdr, sizeof(*hdr), 0) != (ssize_t)sizeof(*hdr) ||
        whereabouts(holes, hdr->blocksz, hdr->ndinodeblock * hdr->blocksz) != HERE ||
        !(im->inodes = calloc((size_t)hdr->ndinode, sizeof(*im->inodes)))) {
        image_close(im);
        return -1;
    }

    const size_t per_block = hdr->blocksz / sizeof(struct di_d32);
    for (uint64_t i = 0, ix = 0; i < hdr->ndinodeblock; ++i)
        for (size_t j = 0; j < per_block && ix < hdr->ndinode; ++j, ++ix) {
            const uint64_t off = (uint64_t)hdr->blocksz * (i + 1) + sizeof(struct di_d32) * j;
            if (pread(im->fd, &im->inodes[ix], sizeof(struct di_d32), (off_t)off) != (ssize_t)sizeof(struct di_d32)) {
                image_close(im);
                return -1;
            }
        }
    return 0;
}

/* ----------------------------------------------------------------- */
/*  Recursive parser with progress                                   */
/* ----------------------------------------------------------------- */
/* With a tally the files are only counted. */
static void parse_dir(const image_t *im, uint32_t ino, int level,
                      const char *parent_path,
                      pfs_progress_cb progress,
                      pfs_tally_t *tally)
{
    const struct di_d32 *node = &im->inodes[ino];
    int told = 0;

    for (uint32_t b = 0; b < node->blocks; ++b) {
        uint32_t db  = node->db[0] + b;
        uint64_t pos = (uint64_t)im->hdr.blocksz * db;
        uint64_t end = pos + node->size;
        const uint64_t last = (uint64_t)im->hdr.blocksz * ((uint64_t)node->db[0] + node->blocks);
        if (end > last) end = last;     /* what follows the folder's blocks is not its list */

        while (pos < end) {
            if (abort_requested() || copy_stalled) return;
            if (!tally && copy_target_gone && copy_target_gone(parent_path)) return;

            struct dirent_t ent;
            if (whereabouts(im->holes, pos, sizeof(ent)) != HERE) {
                if (tally) tally->bad = 1;
                return;
            }
            if (pread(im->fd, &ent, sizeof(ent), (off_t)pos) != (ssize_t)sizeof(ent))
                return;

            if (ent.type == 0) return;

            if (whereabouts(im->holes, pos, sizeof(ent) + (uint64_t)ent.namelen) != HERE) {
                if (tally) tally->bad = 1;
                return;
            }

            char *name = malloc((size_t)ent.namelen + 1);
            if (!name) return;
            name[ent.namelen] = '\0';
            if (level > 0) {
                if (pread(im->fd, name, ent.namelen, (off_t)(pos + sizeof(ent))) != (ssize_t)ent.namelen) {
                    free(name);
                    return;
                }
            } else {
                name[0] = '\0';
            }

            char *full_path = strcat_alloc(parent_path, name);
            free(name);
            if (!full_path) return;
            if (!tally) spelling_fix(full_path);

            if (ent.type == 2 && level > 0) {
                const uint64_t off  = (uint64_t)im->hdr.blocksz * im->inodes[ent.ino].db[0];
                const uint64_t size = im->inodes[ent.ino].size;
                const int where = whereabouts(im->holes, off, size);
                if (tally) {
                    if (where == HERE) tally->bytes += size;
                    else if (where == GONE) tally->left_out++;
                    else if (!tally->bad++) write_log(g_log_path, "Only a part of it is installed: %s", full_path);
                } else if (where == HERE) {
                    copy_chunk(im->fd, off, full_path, size, progress);
                } else {
                    /* once for a folder: a game can lack tens of thousands of files,
                       and the checksum list names them all */
                    if (!told++) write_log(g_log_path, "Not installed on this console, left out: %s and all else that is missing in that folder", full_path);
                    leave_out(full_path);
                }
            } else if (ent.type == 3) {
                if (!tally && !unpfs_loose) mkdir(full_path, 0777);
                parse_dir(im, ent.ino, level + 1, full_path, progress, tally);
            }

            free(full_path);
            pos += ent.entsize;
        }
    }
}

/* ----------------------------------------------------------------- */
/*  Public entry points – with progress                              */
/* ----------------------------------------------------------------- */
int pfs_measure(const char *pfs_path, const pfs_holes_t *holes, pfs_tally_t *tally)
{
    image_t im;
    memset(tally, 0, sizeof(*tally));
    if (image_open(&im, pfs_path, holes) != 0) return -1;
    parse_dir(&im, (uint32_t)im.hdr.superroot_ino, 0, "", NULL, tally);
    image_close(&im);
    return 0;
}

int unpfs_partial(const char *pfs_path, const char *out_dir, pfs_progress_cb progress, const pfs_holes_t *holes)
{
    image_t im;
    if (!pfs_path || !out_dir || image_open(&im, pfs_path, holes) != 0) return -1;

    /* === DRY RUN: calculate total size === */
    pfs_tally_t tally = {0};
    parse_dir(&im, (uint32_t)im.hdr.superroot_ino, 0, out_dir, NULL, &tally);
    if (tally.bad) { image_close(&im); return -1; }

    /* === SET GLOBAL PROGRESS STATE === */
    folder_size_current = tally.bytes;
    total_bytes_copied = 0;
    copy_start_time = time(NULL);
    current_copied[0] = '\0';

    const int failed_before = copy_failed_count;

    /* === CREATE ROOT DIR === */
    mkdir(out_dir, 0777);
    g_root = strlen(out_dir);

    /* === REAL EXTRACTION WITH PROGRESS === */
    parse_dir(&im, (uint32_t)im.hdr.superroot_ino, 0, out_dir, progress, NULL);
    image_close(&im);
    return copy_stalled || copy_failed_count > failed_before ? -1 : 0;
}

int unpfs(const char *pfs_path, const char *out_dir, pfs_progress_cb progress)
{
    return unpfs_partial(pfs_path, out_dir, progress, NULL);
}
