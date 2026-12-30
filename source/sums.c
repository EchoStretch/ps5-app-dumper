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

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "selflist.h"
#include "sha256.h"
#include "sums.h"
#include "utils.h"

enum { AS_COPIED, EXECUTABLE, FAILED, NOT_HERE };
typedef struct { char *path; int seq; uint8_t state, hash[32]; } sum_t;

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static sum_t *g_sums;
static int g_count, g_room, g_lost, g_on;

int sums_on(void) { return g_on; }

void sums_reset(int on)
{
    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < g_count; i++) free(g_sums[i].path);
    free(g_sums);
    g_sums = NULL;
    g_count = g_room = g_lost = 0;
    g_on = on;
    pthread_mutex_unlock(&g_mtx);
}

/* "a//b" and "a/b" are one file */
static void squeeze(char *p)
{
    char *o = p;
    for (; *p; p++) if (!(*p == '/' && p[1] == '/')) *o++ = *p;
    *o = '\0';
}

static void put(const char *path, int state, const uint8_t *hash)
{
    if (!g_on) return;
    pthread_mutex_lock(&g_mtx);
    if (g_count == g_room) {
        int room = g_room ? g_room * 2 : 1024;
        sum_t *more = realloc(g_sums, (size_t)room * sizeof(*more));
        if (more) { g_sums = more; g_room = room; }
    }
    char *copy = g_count < g_room ? strdup(path) : NULL;
    if (copy) {
        squeeze(copy);
        sum_t *s = &g_sums[g_count];
        s->path = copy;
        s->seq = g_count++;
        s->state = (uint8_t)state;
        if (hash) memcpy(s->hash, hash, 32); else memset(s->hash, 0, 32);
    } else g_lost++;
    pthread_mutex_unlock(&g_mtx);
}

void sums_add(const char *path, const uint8_t hash[32], const void *first, size_t size)
{
    int exe = is_self_magic(first, size) || (size >= 4 && !memcmp(first, "\x7f" "ELF", 4));
    put(path, exe ? EXECUTABLE : AS_COPIED, hash);
}

void sums_add_buffer(const char *path, const void *data, size_t size)
{
    if (!g_on) return;
    SHA256_CTX c;
    uint8_t h[32];
    sha256_init(&c);
    sha256_update(&c, data, size);
    sha256_final(&c, h);
    sums_add(path, h, data, size);
}

void sums_fail(const char *path) { put(path, FAILED, NULL); }
void sums_skip(const char *path) { put(path, NOT_HERE, NULL); }

void sums_forget(const char *folder)
{
    char root[PATH_MAX];
    int kept = 0;
    snprintf(root, sizeof(root), "%s/", folder);
    squeeze(root);
    for (int i = 0; i < g_count; i++) {
        if (!strncmp(g_sums[i].path, root, strlen(root))) free(g_sums[i].path);
        else g_sums[kept++] = g_sums[i];
    }
    g_count = kept;
}

int sums_load(const char *folder)
{
    char line[PATH_MAX + 80], path[PATH_MAX];
    int rc = 0, end = 0, n = 0, listed, failed;
    snprintf(path, sizeof(path), "%s" SUMS_SUFFIX, folder);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    while (rc == 0 && fgets(line, sizeof(line), f)) {
        uint8_t h[32];
        int i = 0;
        line[strcspn(line, "\r\n")] = '\0';
        if (sscanf(line, "# end %d %d", &listed, &failed) == 2) { end = listed == n && !failed; continue; }
        if (!strncmp(line, "# FAILED ", 9)) { rc = -1; continue; }
        if (!strncmp(line, "# NOT INSTALLED ", 16)) {
            snprintf(path, sizeof(path), "%s/%s", folder, line + 16);
            sums_skip(path);
            continue;
        }
        if (line[0] == '#') continue;
        for (unsigned x; i < 32 && sscanf(line + 2 * i, "%2x", &x) == 1; i++) h[i] = (uint8_t)x;
        if (i < 32 || strncmp(line + 64, "  ", 2) || !line[66]) { rc = -1; continue; }
        snprintf(path, sizeof(path), "%s/%s", folder, line + 66);
        put(path, AS_COPIED, h);
        n++;
    }
    fclose(f);
    return rc == 0 && end ? 0 : -1;
}

static int by_path(const void *a, const void *b)
{
    const sum_t *x = a, *y = b;
    int c = strcmp(x->path, y->path);
    return c ? c : (x->seq > y->seq) - (x->seq < y->seq);
}

static int hash_file(const char *path, uint8_t hash[32])
{
    const size_t room = 1 << 20;
    int fd = open(path, O_RDONLY);
    uint8_t *buf = fd < 0 ? NULL : malloc(room);
    ssize_t n = -1;
    if (buf) {
        SHA256_CTX c;
        sha256_init(&c);
        while (!abort_requested() && (n = read(fd, buf, room)) > 0) sha256_update(&c, buf, (size_t)n);
        sha256_final(&c, hash);
    }
    free(buf);
    if (fd >= 0) close(fd);
    return n == 0 ? 0 : -1;
}

static int close_list(FILE *f, const char *tmp, const char *name, int listed, int failed)
{
    fprintf(f, "# end %d %d\n", listed, failed);
    int bad = fflush(f) || fsync(fileno(f)) || ferror(f);
    if (fclose(f)) bad = 1;
    if (!bad) { unlink(name); bad = rename(tmp, name); }
    if (bad) {
        write_log(g_log_path, "Checksums: %s could not be written, errno %d", name, errno);
        unlink(tmp);
        return -1;
    }
    write_log(g_log_path, "Checksums: %d files listed in %s%s", listed, name, failed ? ", some could not be copied" : "");
    return 0;
}

int sums_write(const char *dest, void (*step)(const char *what, int done, int total))
{
    char root[PATH_MAX], folder[256] = "", tmp[PATH_MAX], name[PATH_MAX];
    int total = 0, exes = 0, done = 0, listed = 0, failed = 0, rc = 0;
    FILE *f = NULL;

    if (!g_on) return -1;
    if (g_lost) {       /* a list with holes would call good files unknown */
        write_log(g_log_path, "Checksums: out of memory, no list written");
        return -1;
    }
    snprintf(root, sizeof(root), "%s/", dest);
    squeeze(root);
    const size_t rl = strlen(root);

    qsort(g_sums, (size_t)g_count, sizeof(*g_sums), by_path);
    for (int i = 0; i < g_count; i++) exes += g_sums[i].state == EXECUTABLE;

    for (int i = 0; i < g_count && !abort_requested(); i++) {
        sum_t *s = &g_sums[i];
        if (s->state == EXECUTABLE) step("Writing the checksum list", done++, exes);
        if (i + 1 < g_count && !strcmp(s->path, g_sums[i + 1].path)) continue;     /* written again later */
        const char *rel = strncmp(s->path, root, rl) ? NULL : s->path + rl;
        const char *slash = rel ? strchr(rel, '/') : NULL;
        if (!slash || (size_t)(slash - rel) >= sizeof(folder)) continue;            /* not part of a dump folder */

        const size_t fl = (size_t)(slash - rel);
        if (strlen(folder) != fl || strncmp(folder, rel, fl)) {
            if (f && close_list(f, tmp, name, listed, failed)) rc = -1;
            listed = failed = 0;
            memcpy(folder, rel, fl);
            folder[fl] = '\0';
            snprintf(name, sizeof(name), "%s%s" SUMS_SUFFIX, root, folder);
            snprintf(tmp, sizeof(tmp), "%s.tmp", name);
            f = fopen(tmp, "w");
            if (!f) { write_log(g_log_path, "Checksums: cannot create %s, errno %d", tmp, errno); rc = -1; }
            else fprintf(f, "# ps5-app-dumper SHA-256 list 1\n");
        }
        if (!f) continue;
        if (s->state == EXECUTABLE && hash_file(s->path, s->hash)) {
            if (abort_requested()) break;
            write_log(g_log_path, "Checksums: %s could not be read back", s->path);
            s->state = FAILED;
        }
        if (s->state == NOT_HERE) { fprintf(f, "# NOT INSTALLED %s\n", slash + 1); continue; }
        if (s->state == FAILED) { fprintf(f, "# FAILED %s\n", slash + 1); failed++; continue; }
        for (int b = 0; b < 32; b++) fprintf(f, "%02x", s->hash[b]);
        fprintf(f, "  %s\n", slash + 1);
        listed++;
        total++;
    }
    if (f && abort_requested()) { fclose(f); unlink(tmp); return -1; }
    if (f && close_list(f, tmp, name, listed, failed)) rc = -1;
    return rc ? rc : total;
}
