/* Copyright (C) 2026 zefie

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

/* SMB shares as dump destinations.

   The PS5's kernel has no network file system, so a share cannot be mounted.
   Instead the linker sends the file calls of this payload (tools/smb.mk lists
   them) through smbfs.c: what lies below /mnt/smb, /mnt/smb0 ... /mnt/smb6 is
   done over SMB, everything else goes on to the system untouched. Nothing
   outside this payload sees these paths. */

#ifndef SMBFS_H
#define SMBFS_H

#include <stddef.h>
#include <stdint.h>

#define SMB_SHARES 8            /* /mnt/smb and /mnt/smb0 to /mnt/smb6 */

typedef struct {
    char address[160];          /* \\server\share\folder, as //server/share/folder */
    char user[72];              /* "name" or "DOMAIN\name", empty for a guest */
    char password[128];
} smb_share_cfg_t;

typedef struct {
    char     mount[16];
    char     address[160];
    char     user[72];
    int      has_password;
    int      used;              /* the slot holds a share */
    int      checked;           /* the first try to reach it is over */
    int      online;
    char     error[160];        /* why it is not */
    uint64_t total_bytes, free_bytes;
} smb_share_info_t;

/* Reads the shares and starts watching them. file is where they are kept;
   busy() says whether a lost connection is worth waiting for. */
void smbfs_init(const char *file, int (*busy)(void));
/* Waits up to this long for every share to have been tried once. */
void smbfs_settle(int seconds);

void smbfs_info(int slot, smb_share_info_t *out);
/* The password to use when a form left it out: only for the same address and
   user, so nobody can have it sent to a server of their choice. */
int  smbfs_kept_password(int slot, const smb_share_cfg_t *form, char *out, size_t out_size);
/* cfg = NULL empties the slot. -1 with a reason in err. */
int  smbfs_set(int slot, const smb_share_cfg_t *cfg, char *err, size_t err_size);
/* Connects, writes a small file, reads it back and deletes it. */
int  smbfs_test(const smb_share_cfg_t *cfg, char *err, size_t err_size);

/* 1 for a path on a share whose connection was lost and did not come back. */
int  smbfs_gone(const char *path);
/* -1 for a path that is not on a share, otherwise its slot */
int  smbfs_slot(const char *path);

void smb_routes_init(void);

#endif /* SMBFS_H */
