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

/* One name for a file that game and update spell differently. See spelling.h. */

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/param.h>
#include <sys/stat.h>

#include "spelling.h"

/* The names a folder had before the update came: listed once, as an update
   can bring thousands of files. */
typedef struct names {
    struct names *next;
    char         *dir;
    char        **name;
    int           count;
} names_t;

static char     g_root[PATH_MAX];
static names_t *g_names;

static int by_name(const void *a, const void *b)
{
    const char *x = *(char *const *)a, *y = *(char *const *)b;
    int c = strcasecmp(x, y);
    return c ? c : strcmp(x, y);
}

static void forget(names_t *n)
{
    for (int i = 0; i < n->count; i++) free(n->name[i]);
    free(n->name);
    free(n->dir);
    free(n);
}

static names_t *list(const char *dir)
{
    names_t *n = calloc(1, sizeof(*n));
    int room = 0;
    if (!n || !(n->dir = strdup(dir))) { free(n); return NULL; }
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (n->count == room) {
            char **more = realloc(n->name, (size_t)(room + 256) * sizeof(*more));
            if (!more) break;
            n->name = more;
            room += 256;
        }
        if (!(n->name[n->count] = strdup(e->d_name))) break;
        n->count++;
    }
    if (d) closedir(d);
    if (n->count) qsort(n->name, (size_t)n->count, sizeof(*n->name), by_name);
    return n;
}

static names_t *names_of(const char *dir)
{
    names_t **p = &g_names, *n;
    while (*p && strcmp((*p)->dir, dir)) p = &(*p)->next;
    if ((n = *p)) *p = n->next;
    else if (!(n = list(dir))) return NULL;
    n->next = g_names;          /* the folder in work is found first */
    return g_names = n;
}

/* The name as it is spelled in the folder, itself if it is there like that,
   NULL when there is none. */
static const char *spelled(const names_t *n, const char *name)
{
    int lo = 0, hi = n->count;
    const char *other = NULL;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (strcasecmp(n->name[mid], name) < 0) lo = mid + 1;
        else hi = mid;
    }
    for (; lo < n->count && !strcasecmp(n->name[lo], name); lo++) {
        if (!strcmp(n->name[lo], name)) return n->name[lo];
        if (!other) other = n->name[lo];
    }
    return other;
}

/* 1 when all of it is there */
static int walk(char *path, size_t from, int remember)
{
    char *part = path + from;
    while (*part == '/') part++;
    while (*part) {
        size_t len = strcspn(part, "/");
        char next = part[len], dir[PATH_MAX];
        const size_t dl = (size_t)(part - path) - 1;
        if (part == path || dl >= sizeof(dir)) return 0;
        memcpy(dir, path, dl);
        dir[dl] = '\0';

        names_t *n = remember ? names_of(dir) : list(dir);
        part[len] = '\0';
        const char *there = n ? spelled(n, part) : NULL;
        if (there) memcpy(part, there, len);        /* the same length: only the case differs */
        part[len] = next;
        const int found = there != NULL;
        if (n && !remember) forget(n);
        if (!found) return 0;
        part += len;
        while (*part == '/') part++;
    }
    return 1;
}

void spelling_end(void)
{
    while (g_names) { names_t *n = g_names; g_names = n->next; forget(n); }
    g_root[0] = '\0';
}

void spelling_begin(const char *root)
{
    spelling_end();
    snprintf(g_root, sizeof(g_root), "%s", root);
}

void spelling_fix(char *path)
{
    const size_t n = strlen(g_root);
    if (n && !strncmp(path, g_root, n) && path[n] == '/') walk(path, n, 1);
}

int spelling_find(char *path, size_t root_len)
{
    struct stat st;
    return stat(path, &st) == 0 || walk(path, root_len, 0);
}
