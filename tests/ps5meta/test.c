/* A PS5 game copied for a package: only sce_sys and the executables, and of
   sce_sys the plain files of appmeta, not the package's encrypted ones. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "playgo_skip.h"
#include "ps5_dumper.h"
#include "ps5_pkg.h"
#include "utils.h"

#define G "mnt/PPSA00001-app0"
#define D "out/PPSA00001-app0"

static int failed;

static void put(const char *path, const char *text)
{
    char dir[600];
    snprintf(dir, sizeof(dir), "%s", path);
    *strrchr(dir, '/') = '\0';
    mkdirs(dir);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

static void want(const char *path, const char *text)
{
    char got[64] = "";
    FILE *f = fopen(path, "rb");
    if (f) { got[fread(got, 1, sizeof(got) - 1, f)] = '\0'; fclose(f); }
    const int ok = text ? f && !strcmp(got, text) : !f;
    if (!ok) { failed = 1; printf("FAIL %s: \"%s\", expected %s\n", path, f ? got : "(none)", text ? text : "(none)"); }
}

int g_enable_logging = 1; char g_log_path[512] = "log.txt";
int write_log(const char *p, const char *f, ...) { return 0; }
void printf_notification(const char *f, ...) {}
void printf_notification_quiet(const char *f, ...) {}
const char *get_app_data_path(void) { return ""; }
int dir_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
int file_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISREG(s.st_mode); }
void mkdirs(const char *p)
{
    char t[1100];
    snprintf(t, sizeof(t), "%s", p);
    for (char *s = t + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(t, 0777); *s = '/'; }
    mkdir(t, 0777);
}
int gpudec_available(void) { return 1; }
int gpudec_partial(void) { return 0; }
int playgo_skip_load(const char *a, const char *b, const char *c) { return 0; }
int playgo_skip_count(void) { return 0; }
uint64_t playgo_skip_bytes(void) { return 0; }
int playgo_skip(const char *path) { return 0; }
int decrypt_all(const char *a, const char *b, int c, int d, int e) { return -1; }
int isfpkg_ps4(const char *p) { return -1; }
int unpkg_ps4(const char *p, const char *t) { return -1; }
int unpkg_ps5(const char *pkg, const char *dst)
{
    put(D "/sce_sys/nptitle.dat", "encrypted");
    put(D "/sce_sys/trophy2/npbind.dat", "encrypted");
    put(D "/sce_sys/uds/npbind.dat", "encrypted");
    put(D "/sce_sys/param.json", "{}");
    return 0;
}

int main(void)
{
    put("user/app/PPSA00001/app.pkg", "x");
    put(G "/eboot.bin", "\x54\x14\xf5\xee self");
    put(G "/data/big.dat", "game data");
    put(G "/sce_sys/keystone", "key");
    put("user/appmeta/PPSA00001/icon0.png", "icon");
    put("system_data/priv/appmeta/PPSA00001/nptitle.dat", "NPTD");
    put("system_data/priv/appmeta/PPSA00001/trophy2/npbind.dat", "bind");
    put("system_data/priv/appmeta/PPSA00001/uds/npbind.dat", "bind");

    copy_loose_t loose = { NULL, G };
    for (int whole = 0; whole < 2; whole++) {
        copy_loose = whole ? NULL : &loose;
        if (dump_ps5_ppsa_app("mnt", "PPSA00001-app0", "out", 1, 0, 0) != 0) { puts("FAIL the dump"); return 1; }
        want(D "/sce_sys/nptitle.dat", "NPTD");
        want(D "/sce_sys/trophy2/npbind.dat", "bind");
        want(D "/sce_sys/uds/npbind.dat", "bind");
        want(D "/sce_sys/icon0.png", "icon");
        want(D "/sce_sys/keystone", "key");
        want(D "/eboot.bin", "\x54\x14\xf5\xee self");
        want(D "/data/big.dat", whole ? "game data" : NULL);
        if (!whole && copy_loose != &loose) { failed = 1; puts("FAIL copy_loose was not put back"); }
    }
    puts(failed ? "FAILED" : "all good");
    return failed;
}
