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

/* The names of DLC packages in fpkg.c: found by content id or by title, and no
   DLC written over another one. */
#include "../../source/fpkg.c"

#include <assert.h>
#include <stdarg.h>

const unsigned char fpkg_elf[1] = {0};
const size_t fpkg_elf_len = 1;
char g_log_path[512] = "log.txt";
int write_log(const char *p, const char *f, ...) { (void)p; (void)f; return 0; }
void printf_notification_quiet(const char *f, ...) { (void)f; }
int abort_requested(void) { return 0; }
int dir_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
int file_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISREG(s.st_mode); }
void mkdirs(const char *p)
{
    char t[1100];
    snprintf(t, sizeof(t), "%s", p);
    for (char *s = t + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(t, 0777); *s = '/'; }
    mkdir(t, 0777);
}
int dump_remove_tree(const char *p) { char c[700]; snprintf(c, sizeof(c), "rm -rf '%s'", p); return system(c); }
dump_presence_t dump_presence(const char *a, const char *b, int c, int d) { (void)a; (void)b; (void)c; (void)d; return DUMP_ABSENT; }
int dump_list_incomplete(const char *a, dump_entry_t *b, int c) { (void)a; (void)b; (void)c; return 0; }
void dump_dlc_metadata(const char *a, const char *b, const char *c) { (void)a; (void)b; (void)c; }
void sums_forget(const char *p) { (void)p; }
const char *dlc_keys_of(const char *l) { (void)l; return NULL; }
int dlc_keys_save(const char *p) { (void)p; return 0; }
/* owned, not installed and too small to hold files */
int dlc_owned_small(const char *t, char (*out)[37], int max)
{
    (void)t; (void)max;
    strcpy(out[0], "UP0000-PPSA00001_00-ARMOR00000000001");
    strcpy(out[1], "UP0000-PPSA00001_00-ARMOR00000000009");
    return 2;
}

/* What the helper is told, from its file. */
static char g_told[2000];
int elfldr_start(const unsigned char *elf, size_t len, char *err, size_t n)
{
    (void)elf; (void)len;
    FILE *f = fopen(ARGS_FILE, "r");
    g_told[fread(g_told, 1, sizeof(g_told) - 1, f)] = '\0';
    fclose(f);
    snprintf(err, n, "only a test");
    return -1;
}

#define A "UP0000-PPSA00001_00-ARMOR00000000001"
#define B "UP0000-PPSA00001_00-ARMOR00000000002"
#define P "UP0000-CUSA00001_00-ENCORE0000000001"
#define T "[Armor]-[PPSA00001].pkg"

static void put(const char *path, const char *id, int fih, char mark)
{
    unsigned char b[0x300] = {0};
    const size_t at = fih ? 0x200 : 0;
    mkdirs("dlc"); mkdirs("stage"); mkdirs("work/DLC");
    if (fih) { memcpy(b, "\x7f" "FIH", 4); b[0x59] = 2; }
    memcpy(b + at, "\x7f" "CNT", 4);
    memcpy(b + at + 0x40, id, 36);
    b[0x2ff] = (unsigned char)mark;
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(b, 1, sizeof(b), f) == sizeof(b));
    fclose(f);
}

static void is(const char *path, const char *id, char mark)
{
    char has[37], c = 0;
    FILE *f = fopen(path, "rb");
    if (!f || dlc_package_id(path, has) || strcmp(has, id) || fseek(f, 0x2ff, SEEK_SET) || fread(&c, 1, 1, f) != 1 || c != mark) {
        printf("FAIL %s is not %s %c\n", path, id, mark);
        exit(1);
    }
    fclose(f);
}

static int count(const char *dir)
{
    int n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; (e = readdir(d)); ) n += e->d_name[0] != '.';
    closedir(d);
    return n;
}

int main(void)
{
    /* found under either name, and only the right one */
    put("dlc/" T, A, 1, '1');
    assert(fpkg_dlc_there("dlc", A "-ac") && !fpkg_dlc_there("dlc", B "-ac"));
    put("dlc/" B ".pkg", B, 1, '1');
    assert(fpkg_dlc_there("dlc", B "-ac"));
    put("dlc/[Encore]-[CUSA00001].pkg", P, 0, '1');
    assert(fpkg_dlc_there("dlc", P "-ac"));
    FILE *f = fopen("dlc/[broken]-[PPSA00001].pkg", "w");
    fputs("no package", f);
    fclose(f);
    assert(fpkg_dlc_there("dlc", A "-ac") && count("dlc") == 4);

    /* the same title, another DLC: that one stays, the new one goes by its id and replaces itself */
    put("stage/" T, B, 1, '2');
    assert(fpkg_deliver("PPSA00001", "stage", "dlc") == 1);
    is("dlc/" T, A, '1');
    is("dlc/" B ".pkg", B, '2');
    assert(count("dlc") == 4);

    /* the same DLC: replaced, under whichever name */
    dump_remove_tree("stage");
    put("stage/" T, A, 1, '3');
    assert(fpkg_deliver("PPSA00001", "stage", "dlc") == 1);
    is("dlc/" T, A, '3');
    dump_remove_tree("stage");
    put("stage/" A ".pkg", A, 1, '4');
    assert(fpkg_deliver("PPSA00001", "stage", "dlc") == 1);
    is("dlc/" A ".pkg", A, '4');
    assert(access("dlc/" T, F_OK) && count("dlc") == 4);

    /* a finished game's go the same way, its update as before */
    put("work/DLC/" T, A, 1, '5');
    mkdirs("out/[Game]-[PPSA00001]/DLC");
    put("out/[Game]-[PPSA00001]/DLC/" T, B, 1, '1');
    put("work/[Game]-[PPSA00001].pkg", A, 1, 'G');
    char made[1000] = "work/[Game]-[PPSA00001].pkg";
    assert(place("work", "out", "PPSA00001", made, sizeof(made)) == 0);
    is("out/[Game]-[PPSA00001]/DLC/" T, B, '1');
    is("out/[Game]-[PPSA00001]/DLC/" A ".pkg", A, '5');

    /* only the DLC commands are told about titles */
    char err[100];
    const char *own[] = { "keys", "k", "owned" }, *game[] = { "finish-ps5", "x" };
    for (int on = 0; on < 2; on++) {
        fpkg_dlc_titles(on);
        run(own, 3, NULL, NULL, 0, err, sizeof(err));
        assert(!strcmp(g_told, on ? "titles\nkeys\nk\nowned\n" : "keys\nk\nowned\n"));
        run(game, 2, NULL, NULL, 0, err, sizeof(err));
        assert(!strcmp(g_told, "finish-ps5\nx\n"));
    }
    /* one that is packed already is left alone: that may be the better one */
    fpkg_dlc_titles(0);
    f = fopen("list", "w");
    fclose(f);
    assert(fpkg_owned("stage", "dlc", "PPSA00001", NULL, err, sizeof(err)) == -1);
    assert(!strcmp(g_told, "owned\nstage\nlist\nPPSA00001\nARMOR00000000001\n"));
    puts("dlc names: ok");
    return 0;
}
