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

/* dlc_keys.c and dlc_owned_keyed() against a made-up console. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "dlc_keys.h"
#include "dlc_owned.h"

const unsigned char dlckeys_elf[1] = {0};
const size_t dlckeys_elf_len = 1;
static const char *g_answer;
static char g_told[60];

void mkdirs(const char *p) { mkdir(p, 0755); }

int elfldr_start(const unsigned char *elf, size_t len, char *err, size_t n)
{
    char id[16] = "";
    int s[2];
    FILE *f = fopen(DLC_KEYS_ARGS, "r");
    (void)elf; (void)len;
    assert(f && fscanf(f, "%15s", id) == 1 && !strcmp(id, "PPSA00001"));
    if (fscanf(f, " %59[^\n]", g_told) != 1) g_told[0] = '\0';
    fclose(f);
    if (!g_answer) { snprintf(err, n, "elfldr does not answer"); return -1; }
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, s));
    assert(write(s[1], g_answer, strlen(g_answer)) == (ssize_t)strlen(g_answer));
    close(s[1]);
    return s[0];
}

#define K1 "00000000000000000000000000000004"
#define K2 "00112233445566778899aabbccddeeff"
#define K3 "ffffffffffffffffffffffffffffffff"
#define NO "00000000000000000000000000000000"

static void licence(const char *name, const char *const *ids, int n)
{
    char p[300], b[1024];
    snprintf(p, sizeof(p), DLC_KEYS_LICENCES "/%s", name);
    FILE *f = fopen(p, "wb");
    for (int i = 0; i < n; i++) {
        memset(b, 0, sizeof(b));
        memcpy(b + 32, ids[i], strlen(ids[i]));
        fwrite(b, 1, sizeof(b), f);
    }
    fclose(f);
}

static void same(const char *path, const char *want)
{
    char b[600] = "";
    FILE *f = fopen(path, "r");
    assert(f);
    b[fread(b, 1, sizeof(b) - 1, f)] = '\0';
    fclose(f);
    if (strcmp(b, want)) { printf("got:\n%swant:\n%s", b, want); assert(0); }
}

int main(void)
{
    dlc_keys_t k;
    char err[160];
    const char *out = OUT "/keys.txt";
    mkdirs(GPUDEC_WORK);
    mkdirs(DLC_KEYS_LICENCES);
    unlink(out);
    unlink(DLC_KEYS_LICENCES "/fakeUP0001-PPSA00001_00.rif");

    /* the account's list, of any kind and however it is spaced */
    assert(dlc_owned_keyed("PPSA00001", "REALKEY000000001"));
    assert(dlc_owned_keyed("PPSA00001", "HIDDENKEY0000001"));
    assert(!dlc_owned_keyed("PPSA00001", "NOKEY00000000001"));
    assert(!dlc_owned_keyed("PPSA00001", "RETURNED00000001"));
    assert(!dlc_owned_keyed("PPSA00002", "REALKEY000000001"));
    char own[8][20];
    assert(dlc_owned("PPSA00001", own, 8) == 3);        /* active and without files, or too small for any */
    char small[8][37];
    assert(dlc_owned_small("PPSA00001", small, 8) == 1 && !strcmp(small[0], "UP0001-PPSA00001_00-SMALL00000000001"));
    assert(dlc_owned_small("PPSA00002", small, 8) == 0);

    /* nothing known, nothing written */
    g_answer = "KEY NOKEY00000000001 2 4 -\nOK 1\n";
    assert(dlc_keys_read("PPSA00001", &k, err, sizeof(err)) == 0);
    assert(k.listed == 1 && !k.real && !k.zero && !k.fake && !dlc_keys_missing("PPSA00001"));
    assert(dlc_keys_save(out) == 0 && access(out, F_OK));

    /* a real one, one refused, one without */
    g_answer = "something else\r\nKEY REALKEY000000001 2 4 " K1 "\r\nKEY HIDDENKEY0000001 2 1 -\nKEY NOKEY00000000001 3 0 " NO "\nOK 3\n";
    assert(dlc_keys_read("PPSA00001", &k, err, sizeof(err)) == 0);
    assert(k.listed == 3 && k.real == 1 && k.zero == 1 && !k.fake && dlc_keys_missing("PPSA00001") == 1);
    assert(!strcmp(dlc_keys_of("REALKEY000000001"), K1) && !dlc_keys_of("HIDDENKEY0000001") && !strcmp(dlc_keys_of("NOKEY00000000001"), NO));
    assert(dlc_keys_save(out) == 1);
    same(out, "REALKEY000000001 " K1 "\nNOKEY00000000001 " NO "\n");

    /* zeros for one that has a key are an answer too, but a real one saved before goes first */
    g_answer = "KEY REALKEY000000001 2 4 " NO "\nKEY HIDDENKEY0000001 2 4 " NO "\nOK 2\n";
    assert(dlc_keys_read("PPSA00001", &k, err, sizeof(err)) == 0);
    assert(!k.real && k.zero == 2 && !dlc_keys_missing("PPSA00001") && !strcmp(dlc_keys_of("HIDDENKEY0000001"), NO));
    dlc_keys_load(out);
    assert(!strcmp(dlc_keys_of("REALKEY000000001"), K1) && !strcmp(dlc_keys_of("HIDDENKEY0000001"), NO));

    /* behind a licence that is not Sony's: not taken, and the old file's is kept */
    static const char *const ids[] = { "", "UP0001-PPSA00001_00-REALKEY000000001", "UP0001-PPSA00009_00-HIDDENKEY0000001" };
    licence("fakeUP0001-PPSA00001_00.rif", ids, 3);
    g_answer = "KEY REALKEY000000001 2 4 " K3 "\nKEY HIDDENKEY0000001 2 4 " K2 "\nOK 2\n";
    assert(dlc_keys_read("PPSA00001", &k, err, sizeof(err)) == 0);
    assert(k.real == 1 && k.fake == 1 && dlc_keys_missing("PPSA00001") == 1 && !dlc_keys_of("REALKEY000000001"));
    dlc_keys_load(out);
    assert(!dlc_keys_missing("PPSA00001"));      /* the saved one counts */
    assert(!strcmp(dlc_keys_of("REALKEY000000001"), K1) && !strcmp(dlc_keys_of("HIDDENKEY0000001"), K2));
    assert(dlc_keys_save(out) == 1);
    same(out, "REALKEY000000001 " K1 "\nHIDDENKEY0000001 " K2 "\nNOKEY00000000001 " NO "\n");

    /* one DLC mounted for the game, and put away */
    char point[20];
    g_answer = "MOUNTED /addcont1\nOK 1\n";
    assert(dlc_mount("PPSA00001", "REALKEY000000001", point, sizeof(point), err, sizeof(err)) == 0 && !strcmp(point, "/addcont1"));
    assert(!strcmp(g_told, "mount REALKEY000000001"));
    g_answer = "OK 1\n";
    assert(dlc_unmount("PPSA00001", "/addcont1", err, sizeof(err)) == 0 && !strcmp(g_told, "unmount /addcont1"));
    assert(dlc_mount("PPSA00001", "REALKEY000000001", point, sizeof(point), err, sizeof(err)) == -1 && !point[0]);
    g_answer = "ERR the DLC does not mount (0x80d90006)\n";       /* 64 are mounted */
    assert(dlc_mount("PPSA00001", "REALKEY000000001", point, sizeof(point), err, sizeof(err)) == -1 && strstr(err, "80d90006"));
    assert(dlc_keys_proven(0x1410) && !dlc_keys_proven(0x1400) && !dlc_keys_proven(0x1442) && !dlc_keys_proven(0x1360));

    /* failures say why and leave no keys of another title behind */
    g_answer = "ERR the game is not running (0x00000000)\n";
    assert(dlc_keys_read("PPSA00001", &k, err, sizeof(err)) == -1 && strstr(err, "not running") && !dlc_keys_of("REALKEY000000001"));
    g_answer = "KEY REALKEY000000001 2 4 " K1 "\n";
    assert(dlc_keys_read("PPSA00001", &k, err, sizeof(err)) == -1 && strstr(err, "ended early") && !dlc_keys_of("REALKEY000000001"));
    g_answer = NULL;
    assert(dlc_keys_read("PPSA00001", &k, err, sizeof(err)) == -1 && strstr(err, "elfldr"));
    assert(access(DLC_KEYS_ARGS, F_OK));

    /* nonsense in a file or from the helper */
    FILE *f = fopen(out, "w");
    fputs("short 12\nREALKEY000000001 zz\n\nTOOLONGTOOLONGTOOLONG " K1 "\n", f);
    fclose(f);
    dlc_keys_load(out);
    assert(!dlc_keys_of("REALKEY000000001") && dlc_keys_save(OUT "/none.txt") == 0);
    assert(dlc_keys_line("KEY x 1 2 " K1) == -1 && dlc_keys_line("KEY") == -1);
    for (int i = 0; i < 2 * DLC_KEYS_MAX; i++) {
        char line[80];
        snprintf(line, sizeof(line), "KEY FILL%012d 2 4 " K2, i);
        dlc_keys_line(line);
    }
    assert(dlc_keys_of("FILL000000000000") && !dlc_keys_of("FILL000000000300"));
    puts("dlc keys: ok");
    return 0;
}
