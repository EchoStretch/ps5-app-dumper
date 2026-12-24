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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "app_scan.h"
#include "playgo_skip.h"
#include "utils.h"

#define CHUNKS_MAX 1024

static uint8_t  g_missing[CHUNKS_MAX];
static uint64_t g_mask[CHUNKS_MAX];     /* languages of a chunk, the first one is the top bit */
static int      g_active, g_count;
static uint64_t g_bytes, g_langs;       /* languages whose folders are left out */
static char     g_game[1024];

void     playgo_skip_reset(void) { g_active = g_count = 0; g_bytes = g_langs = 0; memset(g_missing, 0, sizeof(g_missing)); }
uint64_t playgo_skip_bytes(void) { return g_bytes; }
int      playgo_skip_count(void) { return g_count; }

static uint8_t *load(const char *dir, const char *name, size_t *size)
{
    char p[1100];
    struct stat st;
    snprintf(p, sizeof(p), "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    uint8_t *b = NULL;
    if (f && !fstat(fileno(f), &st) && st.st_size > 0 && st.st_size < (32 << 20) && (b = malloc((size_t)st.st_size))) {
        *size = (size_t)st.st_size;
        if (fread(b, 1, *size, f) != *size) { free(b); b = NULL; }
    }
    if (f) fclose(f);
    return b;
}

static uint16_t u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* playgo-chunk.dat: "plgx", the number of chunks at 0x0a, and from 0xc0 on
   offset and size of its tables. [0] 32 bytes per chunk: how many extents it
   has at +4, its languages at +0x10, where their numbers start in table [1] at +0x18. [3] offset and
   size of every extent in app.pkg, in whole 64 KiB blocks like app.pbm.
   Adds up what every chunk takes in app.pkg in stored. Returns the number of
   chunks, -1 when it is not such a file. */
static int find_missing(const char *title_id, const uint8_t *b, size_t size, uint64_t *stored)
{
    if (size < 0x100 || memcmp(b, "plgx", 4)) return -1;
    const int n = u16(b + 0x0a);
    uint32_t off[4], len[4];
    for (int i = 0; i < 4; i++) {
        off[i] = u32(b + 0xc0 + 8 * i);
        len[i] = u32(b + 0xc4 + 8 * i);
        if (off[i] > size || len[i] > size - off[i]) return -1;
    }
    if (n < 1 || n > CHUNKS_MAX || len[0] / 32 < (uint32_t)n) return -1;
    for (int i = 0; i < n; i++) {
        const uint8_t *c = b + off[0] + 32 * i;
        const uint32_t extents = u32(c + 4), list = u32(c + 0x18);
        g_mask[i] = u64(c + 0x10);
        if (list > len[1] || extents > (len[1] - list) / 4) return -1;
        for (uint32_t k = 0; k < extents; k++) {
            const uint32_t e = u32(b + off[1] + list + 4 * k);
            if (e >= len[3] / 16) return -1;
            const uint8_t *x = b + off[3] + 16 * e;
            int gone = title_blocks_missing(title_id, u64(x), u64(x + 8));
            if (gone < 0) return -1;
            if (gone) g_missing[i] = 1;
            stored[i] += u64(x + 8);
        }
    }
    return n;
}

/* The number in "pakchunk12-ps5.pak", the Unreal Engine's name for the files
   of chunk 12, else -1. */
static int chunk_of(const char *path)
{
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    if (strncasecmp(name, "pakchunk", 8) || !isdigit((unsigned char)name[8])) return -1;
    long n = strtol(name + 8, NULL, 10);
    return n < CHUNKS_MAX ? (int)n : -1;
}

/* Sony's number of the language a folder is named after, else -1. */
static int language_of(const char *name, size_t n)
{
    static const char *const names[] = {
        "ja,jp,jpn,ja-jp,japanese", "en,us,en-us,english", "fr,fr-fr,fra,french", "es,es-es,spa,spanish",
        "de,de-de,deu,ger,german", "it,it-it,ita,italian", "nl,nl-nl,nld,dutch", "pt,pt-pt,portuguese",
        "ru,ru-ru,rus,russian", "ko,kr,kor,ko-kr,korean", "tw,zh-tw,zh-hant,cht", "cn,zh-cn,zh-hans,chs",
        "fi,fi-fi,fin", "sv,sv-se,swe", "da,da-dk,dan", "no,nb,no-no,nor", "pl,pl-pl,pol,polish",
        "br,pt-br,ptb", "gb,uk,en-gb", "tr,tr-tr,tur,turkish", "mx,es-mx,es-419,esm", "ar,ar-ae,ara,arabic",
        "fr-ca,frc", "cs,cz,cs-cz,cze", "hu,hu-hu,hun", "el,gr,el-gr,gre", "ro,ro-ro,rum", "th,th-th,tha,thai",
        "vi,vn,vi-vn,vie", "id,id-id,ind"
    };
    for (int i = 0; n && i < (int)(sizeof(names) / sizeof(*names)); i++)
        for (const char *p = names[i]; *p; ) {
            const size_t len = strcspn(p, ",");
            if (len == n && !strncasecmp(p, name, n)) return i;
            p += len + (p[len] == ',');
        }
    return -1;
}

typedef struct {
    int      names[CHUNKS_MAX], in_lang[64];
    uint64_t bytes[CHUNKS_MAX], lang_bytes[64];
} found_t;

/* Files count for the chunk in their name, the others for the innermost
   folder that is named after a language. */
static void count_names(const char *dir, found_t *t, int lang, int depth)
{
    DIR *d = depth < 24 ? opendir(dir) : NULL;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char p[1024];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p)) continue;
        const int c = chunk_of(p);
        if (e->d_type != DT_DIR && c < 0 && lang < 0) continue;
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            const int l = language_of(e->d_name, strlen(e->d_name));
            count_names(p, t, l < 0 ? lang : l, depth + 1);
        }
        else if (c >= 0) {
            t->names[c]++;
            t->bytes[c] += (uint64_t)st.st_size;
            if (g_missing[c]) { g_count++; g_bytes += (uint64_t)st.st_size; }
        } else if (lang >= 0) {
            t->in_lang[lang]++;
            t->lang_bytes[lang] += (uint64_t)st.st_size;
        }
    }
    if (d) closedir(d);
}

int playgo_skip_load(const char *title_id, const char *sce_sys, const char *game)
{
    size_t cs = 0, fs = 0;
    int chunks = -1, missing = 0, lost = 0, known = 1;
    playgo_skip_reset();

    uint64_t *stored = calloc(CHUNKS_MAX, sizeof(*stored));
    found_t *t = calloc(1, sizeof(*t));
    uint8_t *c = load(sce_sys, "playgo-chunk.dat", &cs), *f = load(sce_sys, "playgo-ficm.dat", &fs);
    if (c && stored) chunks = find_missing(title_id, c, cs, stored);
    free(c);
    for (int i = 0; i < chunks; i++) missing += g_missing[i];
    if (chunks < 0 || !missing) {
        const int all = title_installed_percent(title_id);
        free(f);
        free(stored);
        free(t);
        playgo_skip_reset();
        return chunks < 0 && all >= 0 && all < 100 ? -1 : 0;
    }

    /* playgo-ficm.dat: at 0x08 where the list starts, at 0x0c its size, then
       the chunk of every file. The files are in the order of a hash of their
       names, so only how many each chunk has can be read here. */
    int *has = calloc(CHUNKS_MAX, sizeof(int));
    if (!f || !has || !t || fs < 16 || u32(f + 8) > fs || u32(f + 12) > fs - u32(f + 8)) known = 0;
    for (uint32_t i = 0; known && i < u32(f + 12) / 2; i++) {
        const int n = u16(f + u32(f + 8) + 2 * i);
        if (n >= chunks) known = 0;
        else { has[n]++; lost += g_missing[n]; }
    }
    if (known && lost) {
        /* The names are believed when they account for every file of the chunks
           that are missing, and those are large enough for what the chunk takes
           in the package (compressed there). A chunk that is here may hold more
           than its name says: movies, or the "optional" paks of others. */
        count_names(game, t, -1, 0);
        /* What a missing chunk lacks then may be the folders of its languages
           - when no other missing chunk could want the same folder. */
        int short_of[CHUNKS_MAX];
        for (int i = 0; i < CHUNKS_MAX; i++) short_of[i] = g_missing[i] && t->names[i] < has[i];
        for (int l = 0; l < 64; l++) {
            const uint64_t bit = 1ULL << (63 - l);
            int owner = -1, owners = 0;
            for (int i = 0; t->in_lang[l] && i < chunks; i++)
                if (short_of[i] && (g_mask[i] & bit)) { owner = i; owners++; }
            if (owners != 1) continue;
            t->names[owner] += t->in_lang[l];
            t->bytes[owner] += t->lang_bytes[l];
            g_count += t->in_lang[l];
            g_bytes += t->lang_bytes[l];
            g_langs |= bit;
        }
        for (int i = 0; i < CHUNKS_MAX; i++) {
            if (t->names[i] > has[i] || (g_missing[i] && t->names[i] != has[i])) known = 0;
            if (g_missing[i] && has[i] && stored[i] > t->bytes[i] + t->bytes[i] / 64 + (4 << 20)) known = 0;
        }
        if (g_missing[0] || g_count != lost) known = 0;
    }
    free(f);
    free(has);
    free(stored);
    free(t);
    if (!known) { playgo_skip_reset(); return -1; }

    for (int i = 0; i < chunks; i++)
        if (g_missing[i]) write_log(g_log_path, "Chunk %d of the game was never installed on this console", i);
    snprintf(g_game, sizeof(g_game), "%s/", game);
    g_active = lost > 0;
    return g_count;
}

int playgo_skip(const char *path)
{
    const size_t base = strlen(g_game);
    if (!g_active || strncmp(path, g_game, base)) return 0;
    const int c = chunk_of(path);
    if (c >= 0) return g_missing[c];
    int lang = -1;
    for (const char *p = path + base, *end; g_langs && (end = strchr(p, '/')); p = end + 1) {
        const int l = language_of(p, (size_t)(end - p));
        if (l >= 0) lang = l;
    }
    return lang >= 0 && (g_langs >> (63 - lang) & 1);
}
