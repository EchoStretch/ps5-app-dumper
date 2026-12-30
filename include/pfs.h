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

#ifndef PFS_H
#define PFS_H

#include <stdint.h>
#include <stddef.h>

/* --------------------------------------------------------------------- */
/*  PFS structures (packed)                                              */
/* --------------------------------------------------------------------- */
struct pfs_header_t {
    uint64_t version;
    uint64_t magic;
    uint32_t id[2];
    char     fmode;
    char     clean;
    char     ronly;
    char     rsv;
    uint16_t mode;
    uint16_t unk1;
    uint32_t blocksz;
    uint32_t nbackup;
    uint64_t nblock;
    uint64_t ndinode;
    uint64_t ndblock;
    uint64_t ndinodeblock;
    uint64_t superroot_ino;
} __attribute__((packed));

struct di_d32 {
    uint16_t mode;
    uint16_t nlink;
    uint32_t flags;
    uint64_t size;
    uint64_t size_compressed;
    uint64_t unix_time[4];
    uint32_t time_nsec[4];
    uint32_t uid;
    uint32_t gid;
    uint64_t spare[2];
    uint32_t blocks;
    uint32_t db[12];
    uint32_t ib[5];
} __attribute__((packed));

struct dirent_t {
    uint32_t ino;
    uint32_t type;
    uint32_t namelen;
    uint32_t entsize;
    /* name follows */
} __attribute__((packed));

/* --------------------------------------------------------------------- */
/*  Progress callback – matches utils.c system                           */
/* --------------------------------------------------------------------- */
typedef void (*pfs_progress_cb)(uint64_t copied, uint64_t total, const char *current_file);

/* --------------------------------------------------------------------- */
/*  Public API – now with progress                                       */
/* --------------------------------------------------------------------- */
int unpfs(const char *pfs_path, const char *out_dir, pfs_progress_cb progress);

/* 1: unpfs() copies sce_sys and the executables only, the rest goes straight
   into a package (fpkg.h). */
extern int unpfs_loose;

/* The parts of an image that are not on the console, sorted, none next to
   another. Reading there can hang for good. */
typedef struct { uint64_t from, to; } pfs_hole_t;
typedef struct {
    pfs_hole_t *at;
    int         count;
    uint64_t    end;        /* how much of the image is known about */
} pfs_holes_t;

typedef struct {
    uint64_t bytes;         /* of the files that are here */
    int      left_out;      /* files that are not */
    int      bad;           /* a file is here in part, or a folder's list is not: the holes are not this image's */
} pfs_tally_t;

/* Looks through the image without reading a file. holes NULL: all of it is
   here. Returns 0, -1 when the image cannot be read. */
int pfs_measure(const char *pfs_path, const pfs_holes_t *holes, pfs_tally_t *tally);

/* unpfs() without the files that lie in a hole. */
int unpfs_partial(const char *pfs_path, const char *out_dir, pfs_progress_cb progress, const pfs_holes_t *holes);

#endif /* PFS_H */