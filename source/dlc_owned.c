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

/* An SQLite database read without SQLite, as Dump Forge's entitlements.rs
   does: the tables "entitlement_<account>", leaf rows that fit their page. */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "dlc_owned.h"

/* as Dump Forge's entitlements.rs: a PS5 DLC without files is 1.0 to 1.5 MB, most of it the icon */
#define EMPTY_MAX 0x170000

#define FIELDS 24       /* a row's first columns, more than it has */

typedef struct { int kind; const uint8_t *at; size_t len; } field_t;
typedef struct { char id[37]; int ps5, small; char *related; } owned_t;
typedef struct { const uint8_t *b; size_t size, page; } db_t;
typedef void (*row_fn)(const db_t *db, const field_t *f, int n, void *ctx);

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static owned_t *g_list;
static int      g_count, g_read;
static char   (*g_keyed)[37];           /* of any kind: Sony's has an entitlement key */
static int      g_keyed_count;
static time_t   g_mtime;
static off_t    g_size;

static uint64_t be(const uint8_t *b, size_t n)
{
    uint64_t v = 0;
    while (n--) v = v << 8 | *b++;
    return v;
}

/* The bytes it takes, 0 when it goes past end. */
static size_t varint(const uint8_t *b, const uint8_t *end, uint64_t *v)
{
    *v = 0;
    for (size_t i = 0; i < 9 && b + i < end; i++) {
        if (i == 8) { *v = *v << 8 | b[i]; return 9; }
        *v = *v << 7 | (b[i] & 0x7F);
        if (!(b[i] & 0x80)) return i + 1;
    }
    return 0;
}

static int is_text(const field_t *f) { return f->kind >= 13 && f->kind % 2; }
static int is_word(const field_t *f, const char *s) { return is_text(f) && f->len == strlen(s) && !memcmp(f->at, s, f->len); }
static uint64_t number(const field_t *f) { return f->kind == 9 ? 1 : f->kind >= 1 && f->kind <= 6 ? be(f->at, f->len) : 0; }

static void read_row(const db_t *db, const uint8_t *cell, const uint8_t *end, row_fn fn, void *ctx)
{
    static const uint8_t sizes[] = { 0, 1, 2, 3, 4, 6, 8, 8, 0, 0 };
    field_t f[FIELDS];
    uint64_t size, id, head;
    size_t n = varint(cell, end, &size);
    if (!n) return;
    cell += n;
    if (!(n = varint(cell, end, &id))) return;
    cell += n;
    /* more than fits a leaf goes on elsewhere */
    if (size > db->page - 35 || size > (size_t)(end - cell)) return;
    end = cell + size;
    if (!(n = varint(cell, end, &head)) || head > size) return;
    const uint8_t *t = cell + n, *data = cell + head, *const types = data;
    int count = 0;
    while (t < types && count < FIELDS) {
        uint64_t kind;
        if (!(n = varint(t, types, &kind)) || kind == 10 || kind == 11) return;
        t += n;
        const uint64_t len = kind < 10 ? sizes[kind] : (kind - 12) / 2;
        if (len > (size_t)(end - data)) return;
        f[count++] = (field_t){ (int)kind, data, (size_t)len };
        data += len;
    }
    fn(db, f, count, ctx);
}

/* Every row of the table below page n. left: pages it may still look at, as a
   damaged table can lead in circles. */
static void read_table(const db_t *db, uint64_t n, int depth, size_t *left, row_fn fn, void *ctx)
{
    if (!n || n > db->size / db->page || depth > 20 || !*left) return;
    --*left;
    const uint8_t *p = db->b + (n - 1) * db->page, *end = p + db->page, *h = p + (n == 1 ? 100 : 0);
    const int inner = h[0] == 0x05;
    if (!inner && h[0] != 0x0D) return;
    const uint8_t *list = h + (inner ? 12 : 8);
    for (uint64_t i = 0, cells = be(h + 3, 2); i < cells && list + i * 2 + 2 <= end; i++) {
        const uint8_t *cell = p + be(list + i * 2, 2);
        if (cell + 4 > end) continue;
        if (inner) read_table(db, be(cell, 4), depth + 1, left, fn, ctx);
        else       read_row(db, cell, end, fn, ctx);
    }
    if (inner) read_table(db, be(h + 8, 4), depth + 1, left, fn, ctx);
}

enum { ID, JSON, ACTIVE, PACKAGE, COLUMNS };

/* Which field each column is, from the table's CREATE TABLE. */
static int find_columns(const field_t *sql, int at[COLUMNS])
{
    static const char *const names[COLUMNS] = { "Entitlement_id", "JSON", "Active_flag", "Package_type" };
    const char *s = (const char *)sql->at, *end = s + sql->len;
    int found = 0;
    for (int k = 0; k < COLUMNS; k++) at[k] = -1;
    while (s < end && *s != '(') s++;
    for (int i = 0; s < end; i++) {
        s++;
        while (s < end && strchr(" \t\r\n`\"[", *s)) s++;
        const char *from = s;
        while (s < end && !strchr(" \t\r\n`\"],()", *s)) s++;
        for (int k = 0; k < COLUMNS; k++)
            if (at[k] < 0 && (size_t)(s - from) == strlen(names[k]) && !memcmp(from, names[k], (size_t)(s - from))) { at[k] = i; found++; }
        while (s < end && *s != ',') s++;
    }
    return found == COLUMNS;
}

static int has_key(const field_t *json)
{
    static const char name[] = "\"entitlementKeyFlag\"";
    const char *s = (const char *)json->at, *const end = s + json->len;
    for (; s + sizeof(name) - 1 < end; s++) {
        if (memcmp(s, name, sizeof(name) - 1)) continue;
        const char *v = s + sizeof(name) - 1;
        while (v < end && strchr(" \t\r\n:", *v)) v++;
        if (end - v >= 4 && !memcmp(v, "true", 4)) return 1;
    }
    return 0;
}

/* The size of Sony's package, 0 when it is not told. */
static uint64_t package_size(const field_t *json)
{
    static const char name[] = "\"packageFileSize\"";
    const char *s = (const char *)json->at, *const end = s + json->len;
    uint64_t most = 0;
    for (; s + sizeof(name) - 1 < end; s++) {
        if (memcmp(s, name, sizeof(name) - 1)) continue;
        const char *v = s + sizeof(name) - 1;
        uint64_t size = 0;
        while (v < end && strchr(" \t\r\n:", *v)) v++;
        for (; v < end && *v >= '0' && *v <= '9' && size < 1ull << 50; v++) size = size * 10 + (uint64_t)(*v - '0');
        if (size > most) most = size;
    }
    return most;
}

static void note_keyed(const field_t *id)
{
    for (int i = 0; i < g_keyed_count; i++) if (!memcmp(g_keyed[i], id->at, 36)) return;
    char (*more)[37] = realloc(g_keyed, (size_t)(g_keyed_count + 1) * sizeof(*more));
    if (!more) return;
    g_keyed = more;
    memcpy(g_keyed[g_keyed_count], id->at, 36);
    g_keyed[g_keyed_count++][36] = '\0';
}

static void on_entitlement(const db_t *db, const field_t *f, int n, void *ctx)
{
    const int *at = ctx;
    (void)db;
    for (int k = 0; k < COLUMNS; k++) if (at[k] >= n) return;
    const field_t *id = &f[at[ID]], *json = &f[at[JSON]];
    const uint64_t size = is_word(&f[at[PACKAGE]], "PSAC") && is_text(json) ? package_size(json) : 0;
    const int small = size && size <= EMPTY_MAX, ps5 = small || is_word(&f[at[PACKAGE]], "PSAL");
    if (is_text(id) && id->len == 36 && is_text(json) && number(&f[at[ACTIVE]]) == 1 && has_key(json)) note_keyed(id);
    if ((!ps5 && !is_word(&f[at[PACKAGE]], "PS4AL")) || number(&f[at[ACTIVE]]) != 1) return;
    if (!is_text(id) || id->len != 36 || !is_text(json)) return;
    for (int i = 0; i < g_count; i++) if (!memcmp(g_list[i].id, id->at, 36)) return;

    owned_t *more = realloc(g_list, (size_t)(g_count + 1) * sizeof(*more));
    if (!more) return;
    g_list = more;
    owned_t *o = &g_list[g_count++];
    memcpy(o->id, id->at, 36);
    o->id[36] = '\0';
    o->ps5 = ps5;
    o->small = small;
    o->related = NULL;
    /* A PS4 DLC may carry the title id of another edition. On the PS5 other
       games are related too, whose DLC are not this one's. */
    char *text = ps5 ? NULL : malloc(json->len + 1);
    if (!text) return;
    memcpy(text, json->at, json->len);
    text[json->len] = '\0';
    const char *list = strstr(text, "\"relatedTitles\"");
    if (list) list = strchr(list, '[');
    if (list) o->related = strndup(list, strcspn(list, "]"));
    free(text);
}

static void on_table(const db_t *db, const field_t *f, int n, void *ctx)
{
    int at[COLUMNS];
    size_t left = db->size / db->page;
    (void)ctx;
    if (n < 5 || !is_word(&f[0], "table") || !is_text(&f[1]) || f[1].len < 12 || memcmp(f[1].at, "entitlement_", 12)) return;
    if (is_text(&f[4]) && find_columns(&f[4], at)) read_table(db, number(&f[3]), 0, &left, on_entitlement, at);
}

static int read_all(void)
{
    struct stat st;
    if (stat(ENTITLEMENTS, &st) != 0) return -1;
    if (g_read && st.st_mtime == g_mtime && st.st_size == g_size) return 0;
    if (st.st_size < 512 || st.st_size > 256 << 20) return -1;
    FILE *f = fopen(ENTITLEMENTS, "rb");
    uint8_t *b = f ? malloc((size_t)st.st_size) : NULL;
    const size_t got = b ? fread(b, 1, (size_t)st.st_size, f) : 0;
    if (f) fclose(f);
    size_t page = got >= 512 ? be(b + 16, 2) : 0;
    if (page == 1) page = 65536;
    if (got != (size_t)st.st_size || memcmp(b, "SQLite format 3", 16) || page < 512 || page & (page - 1)) { free(b); return -1; }

    for (int i = 0; i < g_count; i++) free(g_list[i].related);
    g_count = g_keyed_count = 0;
    const db_t db = { b, got, page };
    size_t left = got / page;
    read_table(&db, 1, 0, &left, on_table, NULL);
    free(b);
    g_mtime = st.st_mtime;
    g_size = st.st_size;
    g_read = 1;
    return 0;
}

int dlc_owned(const char *title_id, char (*out)[20], int max)
{
    const int ps5 = !strncmp(title_id, "PPSA", 4);
    char whole[16], start[16];
    int n = -1;
    snprintf(whole, sizeof(whole), "\"%.9s\"", title_id);
    snprintf(start, sizeof(start), "\"%.9s_", title_id);
    pthread_mutex_lock(&g_mtx);
    if (read_all() == 0) {
        n = 0;
        for (int i = 0; i < g_count && n < max; i++) {
            const owned_t *o = &g_list[i];
            if (o->ps5 != ps5) continue;
            if (strncmp(o->id + 7, title_id, 9) &&
                !(o->related && (strstr(o->related, whole) || strstr(o->related, start)))) continue;
            snprintf(out[n++], sizeof(out[0]), "%s", o->id + 20);
        }
    }
    pthread_mutex_unlock(&g_mtx);
    return n;
}

int dlc_owned_keyed(const char *title_id, const char *label)
{
    int yes = 0;
    pthread_mutex_lock(&g_mtx);
    if (read_all() == 0)
        for (int i = 0; i < g_keyed_count && !yes; i++)
            yes = !strncmp(g_keyed[i] + 7, title_id, 9) && !strcmp(g_keyed[i] + 20, label);
    pthread_mutex_unlock(&g_mtx);
    return yes;
}

int dlc_owned_small(const char *title_id, char (*out)[37], int max)
{
    int n = 0;
    pthread_mutex_lock(&g_mtx);
    if (read_all() == 0)
        for (int i = 0; i < g_count && n < max; i++)
            if (g_list[i].small && !strncmp(g_list[i].id + 7, title_id, 9)) memcpy(out[n++], g_list[i].id, sizeof(out[0]));
    pthread_mutex_unlock(&g_mtx);
    return n;
}
