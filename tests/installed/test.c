/* Installed DLC: which have files, by the headers of their packages. The sizes
   are those of real ones: World of Final Fantasy, the smallest of Megadimension
   Neptunia VII with files, Saints Row, Sonic Origins. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "dlc_installed.h"

static int failed;
static void expect(int ok, const char *what) { if (!ok) { failed++; printf("FAIL %s\n", what); } }
static void be(unsigned char *b, unsigned long long v, int n) { while (n--) { b[n] = (unsigned char)v; v >>= 8; } }
static void le(unsigned char *b, unsigned long long v, int n) { for (int i = 0; i < n; i++) { b[i] = (unsigned char)v; v >>= 8; } }

static void put(const char *root, const char *title, const char *label, int ps5, unsigned long long size, int type, const char *id, size_t cut)
{
    static unsigned char b[0x4000];
    char p[300], cid[40];
    memset(b, 0, sizeof(b));
    unsigned char *c = ps5 ? b + 0x2000 : b;
    memcpy(c, "\x7f" "CNT", 4);
    be(c + 0x74, (unsigned)type, 4);
    snprintf(cid, sizeof(cid), "UP0000-%s_00-%s", title, label);
    memcpy(c + 0x40, id ? id : cid, 36);
    if (ps5) {
        memcpy(b, "\x7f" "FIH", 4);
        le(b + 0x58, 0x2000, 8);
        le(b + 0x90, size, 4);
    } else be(b + 0x418, size, 8);
    mkdir(root, 0777);
    snprintf(p, sizeof(p), "%s/%s", root, title); mkdir(p, 0777);
    snprintf(p, sizeof(p), "%s/%s/%s", root, title, label); mkdir(p, 0777);
    snprintf(p, sizeof(p), "%s/%s/%s/ac.pkg", root, title, label);
    FILE *f = fopen(p, "wb");
    if (!f) { perror(p); exit(1); }
    fwrite(b, 1, cut ? cut : sizeof(b), f);
    fclose(f);
}

int main(void)
{
    static dlc_installed_t d[DLC_MAX];
    static app_entry_t app;
    put("one", "CUSA00001", "UPGRADE000000000", 0, 524288, 0x1b, NULL, 0);
    put("two", "CUSA00001", "SMALLEST00000000", 0, 655360, 0x1b, NULL, 0);
    put("two", "CUSA00001", "THEATER000000000", 0, 10526064640ull, 0x1b, NULL, 0);
    put("two", "CUSA00001", "UPGRADE000000000", 0, 655360, 0x1b, NULL, 0);     /* the first one counts */
    put("one", "CUSA00001", "AGAMENOTADLC0000", 0, 655360, 0x1a, NULL, 0);
    put("one", "CUSA00001", "CUTSHORT00000000", 0, 655360, 0x1b, NULL, 300);
    put("one", "CUSA00001", "SHORT", 0, 655360, 0x1b, NULL, 0);
    put("one", "CUSA00001", "BADID00000000000", 0, 524288, 0x1b, "../../../../../../../../etc/passwd..", 0);
    int n = dlc_installed("CUSA00001", d, DLC_MAX);
    expect(n == 4, "four PS4 DLC");
    for (int i = 0; i < n; i++) {
        const int up = !strcmp(d[i].label, "UPGRADE000000000"), bad = !strcmp(d[i].label, "BADID00000000000");
        expect(d[i].empty == (up || bad), d[i].label);
        if (bad) expect(!d[i].name[0], "a content id that is none");
        else expect(!strncmp(d[i].name, "UP0000-CUSA00001_00-", 20) && !strcmp(d[i].name + 36, "-ac"), "its name");
        if (!strcmp(d[i].label, "THEATER000000000")) {
            expect(d[i].room == 10526064640ull, "its size");
            expect(!dlc_installed_mounted(&d[i], &app), "not mounted");
            snprintf(app.dlc[app.dlc_count++], DLC_NAME_MAX, "UP0082-CUSA99999_00-THEATER000000000-ac");
            expect(dlc_installed_mounted(&d[i], &app), "mounted");
        }
    }
    expect(dlc_installed("CUSA00001", d, 2) == 2, "no more than there is room for");
    put("one", "PPSA00001", "EXPANSION0000000", 1, 3, 0x21, NULL, 0);
    put("one", "PPSA00001", "MUSIC00000000000", 1, 226, 0x21, NULL, 0);
    put("one", "PPSA00001", "NOCONTAINER00000", 1, 226, 0x21, NULL, 0x1800);
    n = dlc_installed("PPSA00001", d, DLC_MAX);
    expect(n == 2, "two PS5 DLC");
    for (int i = 0; i < n; i++) expect(d[i].empty == !strcmp(d[i].label, "EXPANSION0000000"), d[i].label);
    expect(dlc_installed("PPSA99999", d, DLC_MAX) == 0, "none installed");
    printf(failed ? "%d failed\n" : "all good\n", failed);
    return failed != 0;
}
