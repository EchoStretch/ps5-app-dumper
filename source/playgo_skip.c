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
static char   **g_files;                /* single files that are left out, below g_game */
static int      g_file_count;
static uint64_t *g_hashes;              /* the names of the files that are left out, sorted */
static int      g_hash_count;

void playgo_skip_reset(void)
{
    g_active = g_count = 0;
    g_bytes = g_langs = 0;
    memset(g_missing, 0, sizeof(g_missing));
    for (int i = 0; i < g_file_count; i++) free(g_files[i]);
    free(g_files);
    g_files = NULL;
    g_file_count = 0;
    free(g_hashes);
    g_hashes = NULL;
    g_hash_count = 0;
}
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

static uint64_t rotl(uint64_t v, int n) { return v << n | v >> (64 - n); }

/* How playgo-hash-table.dat names a file: its path below the game, in capitals.
   Checked with the 2077 files of Hogwarts Legacy, FF VII Rebirth and
   Cyberpunk 2077, all of them were found. */
static uint64_t path_hash(const char *path)
{
    const uint64_t seed = 0x92ca8aab26a24f51ULL, round = 0x8000000080008081ULL;
    uint64_t a = seed, b = rotl(seed, 11), c = rotl(seed, 23), word = 0;
    size_t left = strlen(path);
    for (;; left -= 8) {
        const int n = left > 8 ? 8 : (int)left;
        word = 0;
        for (int i = 0; i < n; i++) word |= (uint64_t)(uint8_t)toupper((unsigned char)*path++) << (8 * i);
        if (left <= 8) break;
        a ^= word;
        const uint64_t x = rotl(rotl(c ^ b, 5) ^ a, 53), y = rotl(rotl(c ^ a, 17) ^ b, 11);
        c = rotl(rotl(b ^ a, 1) ^ c, 59);
        a = (~y & c) ^ x ^ round;
        b = (~c & x) ^ y;
        c ^= ~x & y;
    }
    const uint64_t d = word ^ a ^ 0x09bbb761a41bc44dULL;
    const uint64_t x = rotl(c ^ b, 5) ^ d, y = rotl(c ^ d, 17) ^ b, z = rotl(b ^ d, 1) ^ c;
    return (~rotl(y, 11) & rotl(z, 59)) ^ rotl(x, 53) ^ round;
}

static int find_hash(const uint64_t *t, int n, uint64_t h)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;
        if (t[mid] < h) lo = mid + 1; else hi = mid;
    }
    return lo < n && t[lo] == h ? lo : -1;
}

typedef struct {
    const uint64_t *hash;       /* one per file of the package, sorted */
    const uint8_t  *chunk;      /* and its chunk, 16 bits each */
    uint8_t        *seen;
    size_t          base;
    int             count, unknown, bad;
} map_t;

/* Looks up every file of the game. */
static void walk_map(const char *dir, map_t *m, int depth)
{
    DIR *d = depth < 24 ? opendir(dir) : NULL;
    struct dirent *e;
    if (!d) { m->bad = 1; return; }
    while (!m->bad && (e = readdir(d))) {
        char p[1024];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p) || stat(p, &st)) { m->bad = 1; break; }
        if (S_ISDIR(st.st_mode)) { walk_map(p, m, depth + 1); continue; }
        const int i = find_hash(m->hash, m->count, path_hash(p + m->base));
        if (i < 0) {
            if (m->unknown++ < 5) write_log(g_log_path, "Not in the package's file list: %s", p + m->base);
            continue;
        }
        if (m->seen[i]) { m->bad = 1; break; }
        m->seen[i] = 1;
        if (g_missing[u16(m->chunk + 2 * i)]) { g_count++; g_bytes += (uint64_t)st.st_size; }
    }
    closedir(d);
}

/* playgo-hash-table.dat: at 0x08 where the list starts, at 0x0c its size, then
   the hash of every file's name, in the order of playgo-ficm.dat. With it the
   chunk of every file is known, whatever it is called. Believed only when all
   files of the missing chunks are found, and no file is one it does not list.
   Returns 0 when it cannot be used. */
static int load_map(const char *sce_sys, const char *game, const uint8_t *chunk, uint32_t files, int lost)
{
    size_t size = 0;
    uint8_t *b = load(sce_sys, "playgo-hash-table.dat", &size);
    int ok = b && size >= 0x38 && files && !memcmp(b + 0x18, "\x7f" "FLT", 4) && u32(b + 8) <= size &&
             u32(b + 12) <= size - u32(b + 8) && u32(b + 12) / 8 == files;
    uint64_t *hash = ok ? malloc((size_t)files * 8) : NULL;
    uint8_t  *seen = calloc(files ? files : 1, 1);
    if (!hash || !seen) ok = 0;
    if (ok) memcpy(hash, b + u32(b + 8), (size_t)files * 8);
    free(b);
    for (uint32_t i = 1; ok && i < files; i++) if (hash[i] <= hash[i - 1]) ok = 0;
    if (ok) {
        map_t m = { .hash = hash, .chunk = chunk, .seen = seen, .base = strlen(game) + 1, .count = (int)files };
        walk_map(game, &m, 0);
        ok = !m.bad && !m.unknown && g_count == lost;
        write_log(g_log_path, "The package lists %u files, %d of them in chunks that are not here; found %d of those, "
                              "%d files are not in its list%s", files, lost, g_count, m.unknown, ok ? "" : " - not used");
    }
    if (ok) {
        for (uint32_t i = 0; i < files; i++) if (g_missing[u16(chunk + 2 * i)]) hash[g_hash_count++] = hash[i];
        g_hashes = hash;
    } else {
        free(hash);
        g_count = 0;
        g_bytes = 0;
    }
    free(seen);
    return ok;
}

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

/* Files named after a language, like "lang_de_voice.archive": the ones that
   differ only in the language are one kind. */
#define KINDS_MAX 12
#define NAMED_MAX 4096

typedef struct { char *path; uint64_t size, langs; int kind, owner; } named_t;
typedef struct {
    named_t *f;
    char    *kind[KINDS_MAX];
    int      count, kinds, too_many;
    size_t   base;
} named_list_t;

/* The languages a part of a file name can stand for. Without a country it may
   be either of two. */
static uint64_t languages_of(const char *name, size_t n)
{
    static const uint8_t twins[][2] = { {2, 22}, {3, 20}, {7, 17}, {1, 18} };
    if (n == 2 && !strncasecmp(name, "zh", 2)) return 3ULL << (63 - 11);
    const int l = language_of(name, n);
    if (l < 0) return 0;
    uint64_t langs = 1ULL << (63 - l);
    for (size_t i = 0; n == 2 && i < sizeof(twins) / sizeof(*twins); i++)
        if (l == twins[i][0]) langs |= 1ULL << (63 - twins[i][1]);
    return langs;
}

static void find_named(const char *dir, named_list_t *t, uint64_t wanted, int depth)
{
    DIR *d = depth < 24 ? opendir(dir) : NULL;
    struct dirent *e;
    while (d && !t->too_many && (e = readdir(d))) {
        char p[1024], kind[1100];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        const int len = snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if (len >= (int)sizeof(p)) continue;
        uint64_t langs = 0;
        size_t at = 0, n = 0;
        for (const char *c = e->d_name; *c && chunk_of(p) < 0; ) {
            const size_t part = strcspn(c, "_. ");
            const uint64_t l = languages_of(c, part);
            if (l) { langs = l; at = (size_t)(c - e->d_name); n = part; }
            c += part + (c[part] != '\0');
        }
        if (e->d_type != DT_DIR && !(langs & wanted)) continue;
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) { find_named(p, t, wanted, depth + 1); continue; }
        if (!(langs & wanted)) continue;

        const size_t name = (size_t)len - strlen(e->d_name);
        snprintf(kind, sizeof(kind), "%.*s*%s", (int)(name + at), p, p + name + at + n);
        int k = 0;
        while (k < t->kinds && strcmp(t->kind[k], kind)) k++;
        if ((k == t->kinds && k == KINDS_MAX) || t->count == NAMED_MAX) { t->too_many = 1; break; }
        if (k == t->kinds && !(t->kind[t->kinds++] = strdup(kind))) { t->kinds--; t->too_many = 1; break; }
        named_t *f = &t->f[t->count];
        *f = (named_t){ .path = strdup(p + t->base), .size = (uint64_t)st.st_size, .langs = langs, .kind = k };
        if (!f->path) { t->too_many = 1; break; }
        t->count++;
    }
    if (d) closedir(d);
}

/* Which kinds belong to the missing chunks: the one choice that gives every
   one of them as many files as it has, of a size that can be. With none or
   more than one such choice nothing is known. */
static int named_rule(const char *game, int chunks, const int *has, const uint64_t *stored,
                      const int *names, const uint64_t *bytes)
{
    named_list_t t = { .base = strlen(game) + 1 };
    uint64_t wanted = 0;
    int choice = 0, choices = 0;
    for (int i = 0; i < chunks; i++) if (g_missing[i] && names[i] < has[i]) wanted |= g_mask[i];
    if (!wanted || !(t.f = calloc(NAMED_MAX, sizeof(*t.f)))) return 0;
    find_named(game, &t, wanted, 0);

    for (int k = 0; k < t.count; k++) {
        int owners = 0;
        t.f[k].owner = -1;
        for (int i = 0; i < chunks; i++) {
            if (!has[i] || !(g_mask[i] & t.f[k].langs)) continue;
            if (g_missing[i]) { t.f[k].owner = i; owners++; }
            else if (!(g_mask[i] & (g_mask[i] - 1))) owners++;      /* here, and of this language alone */
        }
        if (owners > 1 && t.f[k].owner >= 0) t.f[k].owner = -2;
    }
    int *n = malloc(CHUNKS_MAX * sizeof(*n));
    uint64_t *size = malloc(CHUNKS_MAX * sizeof(*size));
    for (int c = 1; n && size && !t.too_many && c < 1 << t.kinds; c++) {
        int ok = 1, used = 0;
        memcpy(n, names, CHUNKS_MAX * sizeof(*n));
        memcpy(size, bytes, CHUNKS_MAX * sizeof(*size));
        for (int k = 0; k < t.count; k++) {
            if (!(c >> t.f[k].kind & 1) || t.f[k].owner == -1) continue;
            if (t.f[k].owner == -2) { ok = 0; break; }
            n[t.f[k].owner]++;
            size[t.f[k].owner] += t.f[k].size;
            used |= 1 << t.f[k].kind;
        }
        for (int i = 0; ok && i < chunks; i++)
            if (g_missing[i] && (n[i] != has[i] || (has[i] && stored[i] > size[i] + size[i] / 64 + (4 << 20)))) ok = 0;
        if (ok && used == c) { choice = c; choices++; }
    }
    free(n);
    free(size);

    int known = choices == 1 && (g_files = calloc((size_t)t.count, sizeof(*g_files)));
    for (int k = 0; k < t.count; k++) {
        if (known && (choice >> t.f[k].kind & 1) && t.f[k].owner >= 0) {
            g_files[g_file_count++] = t.f[k].path;
            g_count++;
            g_bytes += t.f[k].size;
        } else free(t.f[k].path);
    }
    for (int k = 0; k < t.kinds; k++) free(t.kind[k]);
    free(t.f);
    return known;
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
       the chunk of every file, in the order of a hash of their names. */
    int *has = calloc(CHUNKS_MAX, sizeof(int));
    if (!f || !has || !t || fs < 16 || u32(f + 8) > fs || u32(f + 12) > fs - u32(f + 8)) known = 0;
    for (uint32_t i = 0; known && i < u32(f + 12) / 2; i++) {
        const int n = u16(f + u32(f + 8) + 2 * i);
        if (n >= chunks) known = 0;
        else { has[n]++; lost += g_missing[n]; }
    }
    if (known && lost && !load_map(sce_sys, game, f + u32(f + 8), u32(f + 12) / 2, lost)) {
        /* Without that list: the names are believed when they account for every file of the chunks
           that are missing, and those are large enough for what the chunk takes
           in the package (compressed there). A chunk that is here may hold more
           than its name says: movies, or the "optional" paks of others. */
        count_names(game, t, -1, 0);
        const int      by_name = g_count;
        const uint64_t by_name_bytes = g_bytes;
        int      *names = malloc(sizeof(t->names));
        uint64_t *bytes = malloc(sizeof(t->bytes));
        if (names) memcpy(names, t->names, sizeof(t->names));
        if (bytes) memcpy(bytes, t->bytes, sizeof(t->bytes));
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
        if (g_count != lost) known = 0;
        if (!known && names && bytes) {     /* or single files are named after the languages */
            g_count = by_name;
            g_bytes = by_name_bytes;
            g_langs = 0;
            known = named_rule(game, chunks, has, stored, names, bytes) && g_count == lost;
            for (int i = 0; i < CHUNKS_MAX; i++) if (names[i] > has[i]) known = 0;
        }
        free(names);
        free(bytes);
    }
    if (lost && g_missing[0]) known = 0;    /* what the game cannot start without */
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
    if (g_hashes) return find_hash(g_hashes, g_hash_count, path_hash(path + base)) >= 0;
    const int c = chunk_of(path);
    if (c >= 0) return g_missing[c];
    for (int i = 0; i < g_file_count; i++) if (!strcmp(g_files[i], path + base)) return 1;
    int lang = -1;
    for (const char *p = path + base, *end; g_langs && (end = strchr(p, '/')); p = end + 1) {
        const int l = language_of(p, (size_t)(end - p));
        if (l >= 0) lang = l;
    }
    return lang >= 0 && (g_langs >> (63 - lang) & 1);
}
