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

#ifndef GPUDEC_H
#define GPUDEC_H

#include <stddef.h>
#include <stdint.h>

/* Decryption for 14.xx, where the CPU may not read a game's code. A program of
   its own (tools/selfprobe/gpuall.c, embedded here) is handed to elfldr: it
   loads the executables while the game is open and has the GPU copy them out
   once the game is closed. It leaves them in GPUDEC_WORK, from where they are
   moved into the dump. What could not be moved stays there. */
#ifndef GPUDEC_WORK
#define GPUDEC_WORK "/data/ps5-app-dumper-work"
#endif

/* what the helper has to do, one "<mount>/<path>" a line; without it, everything */
#define GPUDEC_ONLY GPUDEC_WORK "/only"

/* The method was proven on 14.00 and 14.10. The others are open for testing: they are
   those selfpager.c has a pager table address for. A newer one needs that first,
   as writing through a wrong table takes the console down. The GPU's records
   (GPU_RECORDS in gpuself.c) are only read, and checked before the GPU is used. */
static inline int gpudec_proven(unsigned fw) { return fw == 0x1400 || fw == 0x1410; }
static inline int gpudec_firmware(unsigned fw)
{
    return gpudec_proven(fw) || fw == 0x1420 || fw == 0x1422 || fw == 0x1423 || fw == 0x1440 || fw == 0x1442;
}

/* Paging in the code of a PS5 game's eboot.bin takes 14.42 down; its modules, program id 45..., are fine. */
static inline int gpudec_leaves_out(unsigned fw) { return fw == 0x1442; }
static inline int gpudec_leave_out(unsigned fw, int ps5_self, uint64_t program)
{
    return gpudec_leaves_out(fw) && ps5_self && program >> 56 != 0x45;
}

/* 0x1410 for 14.10 */
int console_firmware(void);

/* 1 on a firmware the method may be used on */
int gpudec_available(void);

/* 1 on a firmware where some executables have to stay encrypted */
int gpudec_partial(void);

/* 1 when the console has to be restarted before it can be used again */
int gpudec_used(void);

typedef struct {
    int files;      /* encrypted executables the game has      */
    int good;       /* placed, SHA-256 matches the SELF's own  */
    int uncheckable; /* placed, but the SELF lacks a part the SHA-256 covers */
    int unverified; /* placed, SHA-256 differs for no known reason */
    int misplaced;  /* wrong when read back from the dump      */
    int encrypted;  /* SELFs left anywhere in the dump         */
    int left_out;   /* of files: not tried, see gpudec_leave_out() */
    int out_of_reach; /* of encrypted: those that were left out */
} gpudec_result_t;

static inline int gpudec_placed(const gpudec_result_t *r) { return r->good + r->uncheckable + r->unverified; }

/* 1 when another run could not add anything to the dump */
static inline int gpudec_all_it_can(const gpudec_result_t *r)
{
    return r->encrypted && r->encrypted == r->out_of_reach && !r->misplaced;
}

/* An original with debug data has its section table behind that, and the SELF
   leaves both out: the header names a table that lies past the last stored
   segment. The SHA-256 is that of the original, so it cannot match then, and
   says nothing about what was decrypted. The console needs neither. */
static inline int gpudec_cut_off(uint64_t shoff, uint16_t shnum, uint16_t shentsize, uint64_t size)
{
    return shnum && (shoff >= size || size - shoff < (uint64_t)shnum * shentsize);
}

/* Told what is going on, "Close the game now" included, and how far it is in
   files; total 0 where that cannot be said. */
typedef void (*gpudec_step_t)(const char *what, int done, int total);

/* Has elfldr run a program; what it prints arrives on the socket this returns.
   -1 and why when it could not be started. */
int elfldr_start(const unsigned char *elf, size_t len, char *err, size_t err_size);

/* For a dump that was copied whole but not decrypted whole, and for a new one of
   a game with files that are not on the console. Finds what is
   encrypted still or does not match the SHA-256 in the game's own file (or, where
   that cannot match, has other headers than it), and has
   the next gpudec_run() do only that. Returns how many files that are, 0 when
   the dump is fine, -1 with the reason in err when it cannot be continued. */
int gpudec_resume(const char *app_dir, const char *dump, const char *patch_dir, const char *patch_dump,
                  gpudec_step_t step, char *err, size_t err_size);

/* Decrypts the running game app_dir (PPSA12345-app0, CUSA12345-app0) into its
   finished dump, and a PS4 game's update patch_dir into patch_dump. Either
   dump may be empty: that half was not asked for. Both may be one folder.
   Returns 0 when the helper finished, else -1 with the reason in err; what was placed
   until then is in res either way. */
int gpudec_run(const char *app_dir, const char *dump, const char *patch_dir, const char *patch_dump, int fself,
               gpudec_step_t step, gpudec_result_t *res, char *err, size_t err_size);

#endif /* GPUDEC_H */
