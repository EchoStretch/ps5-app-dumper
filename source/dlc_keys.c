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

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "dlc_keys.h"
#include "dlc_owned.h"
#include "utils.h"

extern const unsigned char dlckeys_elf[];
extern const size_t        dlckeys_elf_len;

#define ANSWER_MAX 30       /* seconds; it takes one */

typedef struct { char label[18], key[34]; int listed, fake; } dlc_key_t;    /* as sscanf() fills them */

static dlc_key_t g_keys[DLC_KEYS_MAX];
static int       g_count;

static dlc_key_t *find(const char *label, int make)
{
    for (int i = 0; i < g_count; i++) if (!strcmp(g_keys[i].label, label)) return &g_keys[i];
    if (!make || g_count == DLC_KEYS_MAX || strlen(label) != 16) return NULL;
    dlc_key_t *k = &g_keys[g_count++];
    memset(k, 0, sizeof(*k));
    snprintf(k->label, sizeof(k->label), "%s", label);
    return k;
}

/* 32 hex digits. */
static int is_key(const char *s)
{
    for (int i = 0; i < 32; i++) if (!isxdigit((unsigned char)s[i])) return 0;
    return !s[32];
}

static int is_zero(const char *s) { return strspn(s, "0") == 32; }

void dlc_keys_reset(void) { g_count = 0; }

int dlc_keys_line(const char *line)
{
    char label[18], key[34];
    int type, status;
    if (sscanf(line, "KEY %17s %d %d %33s", label, &type, &status, key) != 4) return -1;
    dlc_key_t *k = find(label, 1);
    if (!k) return -1;
    k->listed = 1;
    if (is_key(key)) snprintf(k->key, sizeof(k->key), "%s", key);
    return 0;
}

/* The DLC of this title that have a licence which is not Sony's: 1024 bytes
   each, the content id at 32. */
static void find_fakes(const char *title_id)
{
    struct dirent *e;
    DIR *d = opendir(DLC_KEYS_LICENCES);
    if (!d) return;
    while ((e = readdir(d))) {
        const size_t n = strlen(e->d_name);
        char p[600], b[1024];
        if (strncmp(e->d_name, "fake", 4) || n < 8 || strcmp(e->d_name + n - 4, ".rif") || !strstr(e->d_name, title_id)) continue;
        snprintf(p, sizeof(p), DLC_KEYS_LICENCES "/%s", e->d_name);
        FILE *f = fopen(p, "rb");
        if (!f) continue;
        while (fread(b, 1, sizeof(b), f) == sizeof(b)) {
            char label[17];
            if (memcmp(b + 39, title_id, 9)) continue;
            snprintf(label, sizeof(label), "%.16s", b + 52);
            dlc_key_t *k = find(label, 0);
            if (k) k->fake = 1;
        }
        fclose(f);
    }
    closedir(d);
}

/* more: the second line for the helper, or NULL. point gets what it mounted. */
static int ask(const char *title_id, const char *more_args, char *point, size_t point_size, char *err, size_t err_size)
{
    char line[256];
    size_t have = 0;
    int rc = -1;

    err[0] = '\0';
    mkdirs(GPUDEC_WORK);
    FILE *f = fopen(DLC_KEYS_ARGS, "w");
    if (!f) { snprintf(err, err_size, "the helper's file cannot be written, errno %d", errno); return -1; }
    fprintf(f, "%s\n", title_id);
    if (more_args) fprintf(f, "%s\n", more_args);
    if (fclose(f)) { snprintf(err, err_size, "the helper's file cannot be written, errno %d", errno); return -1; }
    int s = elfldr_start(dlckeys_elf, dlckeys_elf_len, err, err_size);
    for (int more = s >= 0; more; ) {
        struct pollfd pf = { .fd = s, .events = POLLIN };
        char c[512];
        int n = poll(&pf, 1, ANSWER_MAX * 1000);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { snprintf(err, err_size, "no answer"); break; }
        ssize_t got = read(s, c, sizeof(c));
        if (got <= 0) break;
        for (ssize_t i = 0; i < got; i++) {
            if (c[i] != '\n') { if (have < sizeof(line) - 1) line[have++] = c[i]; continue; }
            while (have && line[have - 1] == '\r') have--;
            line[have] = '\0';
            have = 0;
            if (!strncmp(line, "ERR ", 4)) { snprintf(err, err_size, "%s", line + 4); more = 0; }
            else if (!strncmp(line, "OK ", 3)) { rc = 0; more = 0; }
            else if (point && !strncmp(line, "MOUNTED ", 8)) snprintf(point, point_size, "%s", line + 8);
            else dlc_keys_line(line);
        }
    }
    if (s >= 0) close(s);
    unlink(DLC_KEYS_ARGS);
    if (rc && !err[0]) snprintf(err, err_size, "the helper ended early");
    return rc;
}

int dlc_keys_read(const char *title_id, dlc_keys_t *out, char *err, size_t err_size)
{
    memset(out, 0, sizeof(*out));
    dlc_keys_reset();
    if (ask(title_id, NULL, NULL, 0, err, err_size) != 0) { dlc_keys_reset(); return -1; }
    find_fakes(title_id);
    for (int i = 0; i < g_count; i++) {
        dlc_key_t *k = &g_keys[i];
        out->listed++;
        if (k->fake) { out->fake++; k->key[0] = '\0'; }
        else if (k->key[0]) { if (is_zero(k->key)) out->zero++; else out->real++; }
    }
    return 0;
}

int dlc_mount(const char *title_id, const char *label, char *point, size_t point_size, char *err, size_t err_size)
{
    char args[40];
    point[0] = '\0';
    snprintf(args, sizeof(args), "mount %.16s", label);
    if (ask(title_id, args, point, point_size, err, err_size) != 0) return -1;
    if (point[0] == '/') return 0;
    snprintf(err, err_size, "the console does not say where it is");
    return -1;
}

int dlc_unmount(const char *title_id, const char *point, char *err, size_t err_size)
{
    char args[40];
    snprintf(args, sizeof(args), "unmount %.15s", point);
    return ask(title_id, args, NULL, 0, err, err_size);
}

int dlc_keys_missing(const char *title_id)
{
    int n = 0;
    for (int i = 0; i < g_count; i++)
        n += g_keys[i].listed && !g_keys[i].key[0] && dlc_owned_keyed(title_id, g_keys[i].label);
    return n;
}

void dlc_keys_load(const char *path)
{
    char line[256], label[18], key[34];
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%17s %33s", label, key) != 2 || !is_key(key)) continue;
        dlc_key_t *k = find(label, 1);
        /* a real one goes before zeros, whichever was told first */
        if (k && (!k->key[0] || (is_zero(k->key) && !is_zero(key)))) snprintf(k->key, sizeof(k->key), "%s", key);
    }
    fclose(f);
}

int dlc_keys_save(const char *path)
{
    char part[1100];
    int any = 0;
    for (int i = 0; i < g_count; i++) any |= g_keys[i].key[0];
    if (!any) return 0;
    /* an older file stays until the new one is whole */
    snprintf(part, sizeof(part), "%s.part", path);
    FILE *f = fopen(part, "w");
    if (!f) return -1;
    for (int i = 0; i < g_count; i++)
        if (g_keys[i].key[0]) fprintf(f, "%s %s\n", g_keys[i].label, g_keys[i].key);
    const int bad = ferror(f);
    if (fclose(f) || bad || rename(part, path) != 0) { unlink(part); return -1; }
    return 1;
}

const char *dlc_keys_of(const char *label)
{
    const dlc_key_t *k = find(label, 0);
    return k && k->key[0] ? k->key : NULL;
}
