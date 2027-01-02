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

/* unpkg_ps5() on a package that is not Sony's: its CNT is where the header says,
   with flags the scan for Sony's does not know. PKG=<file> extracts that one. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ps5_pkg.h"
#include "utils.h"
#include "selflist.h"
#include "sums.h"

char g_log_path[512] = "log.txt";
int write_log(const char *p, const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); return 0; }
int abort_requested(void) { return 0; }
void copy_failed(const char *p, long long n, int e) { (void)n; (void)e; printf("FAIL %s\n", p); exit(1); }
void mkdirs(const char *p)
{
    char t[1100];
    snprintf(t, sizeof(t), "%s", p);
    for (char *s = t + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(t, 0777); *s = '/'; }
    mkdir(t, 0777);
}

static void be(unsigned char *b, unsigned v, int n) { while (n--) { b[n] = (unsigned char)v; v >>= 8; } }

static void package(const char *path, unsigned at, unsigned says)
{
    static unsigned char b[0x6000];
    static const char json[] = "{\"contentId\":\"x\"}";
    memset(b, 0, sizeof(b));
    memcpy(b, "\x7f" "FIH", 4);
    b[0x58] = (unsigned char)says; b[0x59] = (unsigned char)(says >> 8);
    unsigned char *c = b + at;
    memcpy(c, "\x7f" "CNT\x80", 5);
    be(c + 0x10, 2, 4);
    be(c + 0x14, 2, 2);
    be(c + 0x18, 0x800, 4);
    unsigned char *e = c + 0x800;
    be(e, 0x200, 4);       be(e + 16, 0x900, 4); be(e + 20, 12, 4);
    be(e + 32, 0x2000, 4); be(e + 36, 1, 4);     be(e + 48, 0xA00, 4); be(e + 52, sizeof(json) - 1, 4);
    memcpy(c + 0x900, "\0param.json", 12);
    memcpy(c + 0xA00, json, sizeof(json) - 1);
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(b, 1, sizeof(b), f) == sizeof(b));
    fclose(f);
}

int main(void)
{
    const char *real = getenv("PKG");
    if (real) return unpkg_ps5(real, "real");
    package("ac.pkg", 0x4000, 0x4000);
    assert(unpkg_ps5("ac.pkg", "out") == 0);
    char got[64] = "";
    FILE *f = fopen("out/sce_sys/param.json", "rb");
    assert(f && fread(got, 1, sizeof(got) - 1, f) && !strcmp(got, "{\"contentId\":\"x\"}"));
    fclose(f);
    package("bad.pkg", 0x4000, 0x3000);         /* nothing there: no guess */
    assert(unpkg_ps5("bad.pkg", "bad") == 2);
    package("far.pkg", 0x4000, 0xFFF0);         /* past the end */
    assert(unpkg_ps5("far.pkg", "bad") == 2);
    puts("unpkg5: ok");
    return 0;
}
