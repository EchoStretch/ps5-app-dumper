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

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app_scan.h"
#include "ps4_parts.h"
#include "ps4_pkg.h"
#include "utils.h"

#ifndef PS4_PARTS_ROOTS
#define PS4_PARTS_ROOTS "/user", "/mnt/ext1/user", "/mnt/ext0/user"
#endif

#define BLOCK            0x10000u       /* what the console keeps track of */
#define FILE_MAX         (32 << 20)     /* no bitmap or table comes near it */
#define BITMAP_HEADER    256
#define PLAYGO_CHUNK_DAT 0x1001
#define PLAYGO_HEADER    0x100
#define PLAYGO_ENTRY     16

typedef struct {
    char        mount[64];      /* "CUSA12345-app0", "" when it is not mounted */
    int         incomplete, dumped;
    pfs_holes_t holes;
    pfs_tally_t tally;
} half_t;

static half_t   g_half[2];      /* game, update */
static uint64_t g_bytes;

static uint16_t u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static uint8_t *load(const char *path, uint64_t at, size_t size)
{
    int fd = size && size < FILE_MAX ? open(path, O_RDONLY) : -1;
    uint8_t *b = fd < 0 ? NULL : malloc(size);
    if (b && pread(fd, b, size, (off_t)at) != (ssize_t)size) { free(b); b = NULL; }
    if (fd >= 0) close(fd);
    return b;
}

/* ----------------------------------------------------------------- */
/*  <package>.pbm: the blocks of the package that are here            */
/* ----------------------------------------------------------------- */
/* app_scan.c describes the file. An update has one of its own. */
typedef struct { uint8_t *file; uint64_t blocks; } bitmap_t;

static int is_here(const bitmap_t *m, uint64_t block)
{
    return m->file[BITMAP_HEADER + block / 8] >> (7 - block % 8) & 1;
}

static int bitmap_load(bitmap_t *m, const char *path)
{
    struct stat st;
    *m = (bitmap_t){0};
    if (stat(path, &st) || st.st_size < BITMAP_HEADER || !(m->file = load(path, 0, (size_t)st.st_size))) return -1;
    m->blocks = u32(m->file + 0x22);
    if (!memcmp(m->file, "pdbm", 4) && m->blocks && (m->blocks + 7) / 8 <= (uint64_t)st.st_size - BITMAP_HEADER) return 0;
    free(m->file);
    m->file = NULL;
    return -1;
}

/* The blocks of a range of the package: *first up to, not including, *end. -1
   when the package has no such range. */
static int blocks_of(const bitmap_t *m, uint64_t from, uint64_t size, uint64_t *first, uint64_t *end)
{
    const uint64_t total = m->blocks * BLOCK;
    if (from > total || size > total - from) return -1;
    *first = from / BLOCK;
    *end = (from + size + BLOCK - 1) / BLOCK;
    return 0;
}

static int all_here(const bitmap_t *m, uint64_t from, uint64_t size)
{
    uint64_t b, end;
    if (blocks_of(m, from, size, &b, &end)) return 0;
    while (b < end && is_here(m, b)) b++;
    return b == end;
}

/* ----------------------------------------------------------------- */
/*  playgo-chunk.dat: which part of the image is where in the package */
/* ----------------------------------------------------------------- */
/* "plgo", the number of parts at 0x0c. Two tables with 16 bytes for each part,
   offset and size: at 0xd8 where it is in the package, at 0xf8 where in the
   image that is mounted (there it is not compressed). Parts lie next to each
   other in the image. In the package they are whole blocks, so that most
   neighbours share the block one ends and the other starts in. */
typedef struct { uint64_t from, to; int gone; } part_t;

static int by_place(const void *a, const void *b)
{
    const part_t *x = a, *y = b;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    return x->to < y->to ? -1 : x->to > y->to;
}

/* 1: it never arrived, 0: it is here, -1: the download stopped half way.
   A block that is here may be so for the neighbour's sake. */
static int is_gone(const bitmap_t *m, const uint8_t *cover, uint64_t first, uint64_t end)
{
    int missing = 0, own = 0;
    for (uint64_t b = first; b < end; b++) {
        if (!is_here(m, b)) missing = 1;
        else if (cover[b] == 1) own = 1;
    }
    return missing ? own ? -1 : 1 : 0;
}

static int find_gone(const bitmap_t *m, const uint8_t *outer, part_t *parts, int count)
{
    uint8_t *cover = calloc(m->blocks, 1);      /* how many parts want a block, 2 for more than one */
    uint64_t first, end;
    int rc = cover ? 0 : -1;
    for (int i = 0; rc == 0 && i < count; i++) {
        rc = blocks_of(m, u64(outer + i * PLAYGO_ENTRY), u64(outer + i * PLAYGO_ENTRY + 8), &first, &end);
        for (uint64_t b = first; rc == 0 && b < end; b++) if (cover[b] < 2) cover[b]++;
    }
    for (uint64_t b = 0; rc == 0 && b < m->blocks; b++) if (!cover[b] && !is_here(m, b)) rc = -1;
    for (int i = 0; rc == 0 && i < count; i++) {
        blocks_of(m, u64(outer + i * PLAYGO_ENTRY), u64(outer + i * PLAYGO_ENTRY + 8), &first, &end);
        parts[i].gone = is_gone(m, cover, first, end);
        if (parts[i].gone < 0) {
            write_log(g_log_path, "Part %d of the package is here only half", i);
            rc = -1;
        }
    }
    free(cover);
    return rc;
}

/* The parts have to cover the image without a gap, else they are not understood. */
static int join(part_t *parts, int count, pfs_holes_t *h)
{
    qsort(parts, (size_t)count, sizeof(*parts), by_place);
    if (!(h->at = calloc((size_t)count, sizeof(*h->at)))) return -1;
    for (int i = 0; i < count; i++) {
        const part_t *p = &parts[i];
        if (p->from != h->end || p->to < p->from) return -1;
        h->end = p->to;
        if (!p->gone || p->from == p->to) continue;
        if (h->count && h->at[h->count - 1].to == p->from) h->at[h->count - 1].to = p->to;
        else h->at[h->count++] = (pfs_hole_t){ p->from, p->to };
    }
    return 0;
}

static int read_tables(const bitmap_t *m, const uint8_t *b, size_t size, pfs_holes_t *h)
{
    if (size < PLAYGO_HEADER || memcmp(b, "plgo", 4)) return -1;
    const int      count = u16(b + 0x0c);
    const uint32_t bytes = (uint32_t)count * PLAYGO_ENTRY, outer = u32(b + 0xd8), inner = u32(b + 0xf8);
    if (!count || u32(b + 0xdc) != bytes || u32(b + 0xfc) != bytes ||
        bytes > size || outer > size - bytes || inner > size - bytes) return -1;

    part_t *parts = calloc((size_t)count, sizeof(*parts));
    if (!parts) return -1;
    for (int i = 0; i < count; i++) {
        parts[i].from = u64(b + inner + i * PLAYGO_ENTRY);
        parts[i].to = parts[i].from + u64(b + inner + i * PLAYGO_ENTRY + 8);
    }
    const int rc = find_gone(m, b + outer, parts, count) || join(parts, count, h) ? -1 : 0;
    free(parts);
    return rc;
}

static int find_holes(const char *pkg, const bitmap_t *m, pfs_holes_t *h)
{
    uint32_t at = 0, size = 0;
    if (!all_here(m, 0, BLOCK) || ps4_pkg_find(pkg, PLAYGO_CHUNK_DAT, &at, &size) != 0 || !all_here(m, at, size)) return -1;
    uint8_t *b = load(pkg, at, size);
    const int rc = b ? read_tables(m, b, size, h) : -1;
    free(b);
    return rc;
}

/* ----------------------------------------------------------------- */
/*  A title's game and update                                         */
/* ----------------------------------------------------------------- */
static void drop_holes(half_t *half)
{
    free(half->holes.at);
    half->holes = (pfs_holes_t){0};
}

/* Finds <package>.pbm: next to its package, else one alone. Should one be left
   on another drive, it must not decide (not seen so far). */
static int find_bitmap(const char *kind, const char *mount, char *path, size_t size)
{
    static const char *const roots[] = { PS4_PARTS_ROOTS };
    const size_t n = sizeof(roots) / sizeof(*roots);
    for (size_t i = 0; i < 2 * n; i++) {
        char pkg[256];
        struct stat st;
        snprintf(pkg, sizeof(pkg), "%s/%s/%.9s/%s.pkg", roots[i % n], kind, mount, kind);
        snprintf(path, size, "%s/%s/%.9s/%s.pbm", roots[i % n], kind, mount, kind);
        if (stat(path, &st) == 0 && (i >= n || stat(pkg, &st) == 0)) return 0;
    }
    return -1;
}

/* kind: "app" or "patch". A package without a bitmap, or with a full one, is
   taken for complete, whatever its tables look like. One whose bitmap cannot
   be read is not. */
static int half_load(half_t *half, const char *kind)
{
    char path[256], pkg[256];
    bitmap_t m;
    if (find_bitmap(kind, half->mount, path, sizeof(path)) != 0) return 0;

    half->incomplete = 1;
    if (bitmap_load(&m, path) != 0) {
        write_log(g_log_path, "Cannot be read: %s", path);
        return -1;
    }
    snprintf(pkg, sizeof(pkg), "%.*s.pkg", (int)strlen(path) - 4, path);
    half->incomplete = !all_here(&m, 0, m.blocks * BLOCK);
    const int rc = half->incomplete ? find_holes(pkg, &m, &half->holes) : 0;
    if (rc != 0) drop_holes(half);
    free(m.file);
    return rc;
}

static int half_measure(half_t *half)
{
    char image[320];
    snprintf(image, sizeof(image), "%s/%s-nest/pfs_image.dat", SANDBOX_PATH, half->mount);
    const int rc = pfs_measure(image, ps4_parts_holes((int)(half - g_half)), &half->tally);
    return rc != 0 || half->tally.bad ? -1 : 0;
}

int ps4_parts_load(const char *app_dir, const char *patch_dir, int split)
{
    static const char *const kinds[2] = { "app", "patch" };
    const char *const dirs[2] = { app_dir, patch_dir };
    int rc = 0, measured = 1;

    for (int i = 0; i < 2; i++) {
        half_t *half = &g_half[i];
        drop_holes(half);
        *half = (half_t){0};
        if (!dirs[i] || !dirs[i][0]) continue;
        snprintf(half->mount, sizeof(half->mount), "%s", dirs[i]);
        half->dumped = !split || (split >> i & 1);
        if (half_load(half, kinds[i]) != 0 && half->dumped) rc = -1;
    }
    g_bytes = 0;
    if (!ps4_parts_incomplete()) return 0;

    for (int i = 0; rc == 0 && i < 2; i++) {
        half_t *half = &g_half[i];
        if (!half->dumped || half_measure(half) == 0) continue;
        measured = 0;
        if (half->holes.count) rc = -1;
    }
    if (rc != 0) {      /* nothing is known then, not even of the other half */
        for (int i = 0; i < 2; i++) drop_holes(&g_half[i]);
        return -1;
    }
    if (measured) g_bytes = g_half[0].tally.bytes + g_half[1].tally.bytes;
    return 0;
}

int ps4_parts_incomplete(void) { return g_half[0].incomplete || g_half[1].incomplete; }

const pfs_holes_t *ps4_parts_holes(int update)
{
    const pfs_holes_t *h = &g_half[update != 0].holes;
    return h->count ? h : NULL;
}

int ps4_parts_has_holes(const char *mounted)
{
    for (int i = 0; i < 2; i++) {
        char root[320];
        const int n = snprintf(root, sizeof(root), "%s/%s/", SANDBOX_PATH, g_half[i].mount);
        if (ps4_parts_holes(i) && !strncmp(mounted, root, (size_t)n)) return 1;
    }
    return 0;
}

uint64_t ps4_parts_bytes(void) { return g_bytes; }

int ps4_parts_left_out(void)
{
    int n = 0;
    for (int i = 0; i < 2; i++) if (ps4_parts_holes(i)) n += g_half[i].tally.left_out;
    return n;
}
