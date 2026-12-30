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

#endif /* PFS_H */