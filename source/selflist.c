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

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "selflist.h"

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static char **g_paths;
static int g_count, g_room, g_lost;

int is_self_magic(const void *first, size_t size)
{
    return size >= 4 && (!memcmp(first, "\x4f\x15\x3d\x1d", 4) || !memcmp(first, "\x54\x14\xf5\xee", 4));
}

void selflist_reset(void)
{
    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < g_count; i++) free(g_paths[i]);
    g_count = g_lost = 0;
    pthread_mutex_unlock(&g_mtx);
}

void selflist_note(const char *path, const void *first, size_t size)
{
    if (!is_self_magic(first, size)) return;
    pthread_mutex_lock(&g_mtx);
    int i = 0;
    while (i < g_count && strcmp(g_paths[i], path)) i++;    /* written twice, listed once */
    if (i == g_count) {
        if (g_count == g_room) {
            char **more = realloc(g_paths, (size_t)(g_room + 64) * sizeof(*more));
            if (more) { g_paths = more; g_room += 64; }
        }
        char *copy = g_count < g_room ? strdup(path) : NULL;
        if (copy) g_paths[g_count++] = copy;
        else g_lost++;
    }
    pthread_mutex_unlock(&g_mtx);
}

void selflist_drop(const char *path)
{
    pthread_mutex_lock(&g_mtx);
    int i = 0;
    while (i < g_count && strcmp(g_paths[i], path)) i++;
    if (i < g_count) {
        free(g_paths[i]);
        g_count--;
        memmove(&g_paths[i], &g_paths[i + 1], (size_t)(g_count - i) * sizeof(*g_paths));
    }
    pthread_mutex_unlock(&g_mtx);
}

int selflist_count(void) { return g_count; }
int selflist_lost(void)  { return g_lost; }
const char *selflist_at(int i) { return g_paths[i]; }
