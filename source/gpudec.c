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

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

#include "spelling.h"
#include "app_launch.h"
#include "app_scan.h"
#include "dump_store.h"
#include "elf2fself.h"
#include "gpudec.h"
#include "selflist.h"
#include "sha256.h"
#include "sums.h"
#include "utils.h"

#ifndef GPUDEC_TEST
#include <sys/types.h>
#include <sys/sysctl.h>
#include <ps5/kernel.h>
#define ELFLDR_PORT 9021
#define QUIET_MAX   400     /* seconds without a word; it waits 300 for the game */

static int firmware(void) { return kernel_get_fw_version() >> 16; }

static long boot_time(void)
{
    struct timeval tv = {0};
    size_t n = sizeof(tv);
    return sysctlbyname("kern.boottime", &tv, &n, NULL, 0) ? 0 : (long)tv.tv_sec;
}
#endif

#define USED_FILE GPUDEC_WORK "/last-boot"

/* Starting the GPU libraries over and over broke the graphics of a 13.60
   console, which only a restart cured. 14.10 has taken several runs per boot
   so far, so they are counted for the log but not limited; a run that did not
   end cleanly is the last one until a restart. */
extern const unsigned char gpudec_elf[];
extern const size_t gpudec_elf_len;

static int g_runs, g_failed, g_listed;

int console_firmware(void) { return firmware(); }
int gpudec_available(void) { return gpudec_firmware(firmware()); }
int gpudec_partial(void) { return gpudec_leaves_out(firmware()); }

int gpudec_used(void)
{
    long then = 0, now = boot_time();
    int runs = 0, failed = 1;
    FILE *f;
    if ((f = fopen(USED_FILE, "r"))) {
        int n = fscanf(f, "%ld %d %d", &then, &runs, &failed);
        fclose(f);
        if (n < 3) { runs = 1; failed = 1; }
        /* setting the clock moves the boot time a little */
        if (n >= 1 && now && labs(now - then) < 60) {
            if (runs > g_runs) g_runs = runs;
            g_failed |= failed;
        }
    }
    return g_failed;
}

/* Written as failed before a run and as clean after it, so that one which
   takes the dumper along counts as failed. */
static void mark(int failed)
{
    FILE *f;
    g_failed = failed;
    mkdirs(GPUDEC_WORK);
    if ((f = fopen(USED_FILE, "w"))) { fprintf(f, "%ld %d %d\n", boot_time(), g_runs, failed); fclose(f); }
}

/* A fake-signed file has the same magic, but none of its segments is encrypted.
   A header that cannot be followed counts as encrypted. */
static int still_encrypted(const unsigned char *h, size_t n)
{
    if (!is_self_magic(h, n)) return 0;
    size_t segs = n >= 32 ? (size_t)(h[24] | h[25] << 8) : 0;
    if (!segs || 32 + segs * 32 > n) return 1;
    for (size_t i = 0; i < segs; i++)
        if (h[32 + i * 32] & 2) return 1;
    return 0;
}

/* Any name and any place counts, DLC included: tools that decrypt on access go
   by the content. Only what was encrypted when written is opened again. */
static int count_selfs(int expected, gpudec_step_t step, int (*is_left_out)(const void *, const char *), const void *ctx, int *out_of_reach)
{
    int n = 0;
    if (!selflist_count()) {        /* every game has at least one */
        write_log(g_log_path, "Could not check the dump: no encrypted file was noted while copying");
        return expected > 0 ? expected : 1;
    }
    for (int i = 0; i < selflist_count(); i++) {
        const char *p = selflist_at(i);
        step("Checking the dump", i, selflist_count());
        unsigned char m[4096] = {0};
        int f = open(p, O_RDONLY);
        ssize_t got = f < 0 ? -1 : read(f, m, sizeof(m));
        int err = errno;
        if (f >= 0) close(f);
        if (got < 4) write_log(g_log_path, "Could not check %s, errno %d", p, got < 0 ? err : 0);
        /* one that cannot be read back is not known to be decrypted */
        if (got >= 4 && !still_encrypted(m, (size_t)got)) continue;
        n++;
        *out_of_reach += is_left_out(ctx, p);
        write_log(g_log_path, "Still encrypted: %s", p);
    }
    if (selflist_lost()) write_log(g_log_path, "INCOMPLETE check: %d encrypted files were not noted", selflist_lost());
    return n + selflist_lost();
}

/* Written next to the target and renamed over it: a failure leaves the
   encrypted file as it was. */
static int place(const char *from, const char *to, unsigned long want)
{
    static char buf[0x40000];
    char tmp[PATH_MAX], magic[4] = {0};
    unsigned long done = 0;
    ssize_t n = -1;
    snprintf(tmp, sizeof(tmp), "%s.part", to);
    int in = open(from, O_RDONLY), out = in < 0 ? -1 : open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out >= 0)
        while ((n = read(in, buf, sizeof(buf))) > 0) {
            if (!done) memcpy(magic, buf, 4);
            if (write(out, buf, n) != n) { n = -1; break; }
            done += n;
        }
    int ok = n == 0 && done == want && !memcmp(magic, "\x7f" "ELF", 4) && !fsync(out);
    if (in >= 0) close(in);
    if (out >= 0 && close(out)) ok = 0;
    if (ok && !rename(tmp, to)) return 0;
    unlink(tmp);
    return -1;
}

/* The working copy only goes when the dump really holds the same. */
static int same(const char *a, const char *b)
{
    static char x[0x40000], y[0x40000];
    int fa = open(a, O_RDONLY), fb = open(b, O_RDONLY), ok = fa >= 0 && fb >= 0;
    while (ok) {
        ssize_t n = read(fa, x, sizeof(x)), m = 0, k;
        if (n < 0) ok = 0;
        while (ok && m < n) {
            if ((k = read(fb, y + m, n - m)) <= 0) ok = 0;
            else m += k;
        }
        if (ok && n == 0) { ok = read(fb, y, 1) == 0; break; }
        if (ok && memcmp(x, y, n)) ok = 0;
    }
    if (fa >= 0) close(fa);
    if (fb >= 0) close(fb);
    return ok;
}

/* Removes empty folders only: rmdir() leaves alone whatever holds a file. */
static void prune(const char *dir)
{
    struct dirent *e;
    DIR *d = opendir(dir);
    if (!d) return;
    while ((e = readdir(d))) {
        char p[PATH_MAX];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if (!lstat(p, &st) && S_ISDIR(st.st_mode)) prune(p);
    }
    closedir(d);
    rmdir(dir);
}

/* The encrypted copies of a run that never got to delete them itself. */
static void drop_stale_copies(void)
{
    struct dirent *e;
    DIR *d = opendir(GPUDEC_WORK "/encrypted");
    if (!d) return;
    while ((e = readdir(d))) {
        char p[PATH_MAX];
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof(p), GPUDEC_WORK "/encrypted/%s", e->d_name);
        dump_remove_tree(p);    /* takes nothing but folders named like a game's */
    }
    closedir(d);
}

/* The SHA-256 a SELF names for what it decrypts to. */
static int self_digest(int fd, uint8_t digest[32])
{
    uint8_t h[32], e[64];
    if (pread(fd, h, sizeof(h), 0) != sizeof(h) || !is_self_magic(h, sizeof(h))) return -1;
    off_t at = 32 + (off_t)(h[24] | h[25] << 8) * 32;
    if (pread(fd, e, sizeof(e), at) != sizeof(e) || memcmp(e, "\x7f" "ELF", 4)) return -1;
    at = (at + 64 + (off_t)(e[56] | e[57] << 8) * 56 + 15) & ~(off_t)15;
    return pread(fd, digest, 32, at + 0x20) == 32 ? 0 : -1;
}

/* Whether the decrypted file that starts with a[n] was made from this SELF and
   lacks what its SHA-256 covers: it has the same headers, and is cut off. */
static int same_but_cut(int self, const uint8_t *a, size_t n, uint64_t size)
{
    uint8_t h[32], b[4096];
    uint64_t shoff;
    uint16_t shentsize, phnum, shnum;
    if (n < 64) return 0;
    memcpy(&shoff, a + 40, 8);
    memcpy(&phnum, a + 56, 2);
    memcpy(&shentsize, a + 58, 2);
    memcpy(&shnum, a + 60, 2);
    size_t len = 64 + (size_t)phnum * 56;
    if (len > n || len > sizeof(b) || !gpudec_cut_off(shoff, shnum, shentsize, size)) return 0;
    if (pread(self, h, sizeof(h), 0) != sizeof(h)) return 0;
    return pread(self, b, len, 32 + (off_t)(h[24] | h[25] << 8) * 32) == (ssize_t)len && !memcmp(a, b, len);
}

typedef struct {
    const char *mount[2];       /* where a file of this dump folder comes from, the first that has it */
    gpudec_step_t step;
    FILE *list;
    int todo, good, uncheckable, differ;
    char *err;
    size_t err_size;
} resume_t;

/* 0 to go on. Only the source of a file that is in the dump is ever opened:
   one the console never installed can hang it. */
static int resume_file(resume_t *r, const char *path, const char *rel)
{
    static uint8_t a[4096], b[4096], buf[0x40000];
    char from[PATH_MAX];
    const char *mount = NULL, *there = rel;     /* rel as the game spells it */
    struct stat sa, sb;
    uint8_t want[32], got[32];
    int rc = -1, redo = 0, src = -1, fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : pread(fd, a, sizeof(a), 0);
    const size_t head = n < 0 ? 0 : (size_t)n;
    if (n < 0) { snprintf(r->err, r->err_size, "%s cannot be read, errno %d", rel, errno); goto out; }

    int locked = still_encrypted(a, (size_t)n);
    if (!locked && (n < 4 || memcmp(a, "\x7f" "ELF", 4))) { rc = 0; goto out; }
    for (int i = 0; i < 2 && src < 0; i++) {
        if (!r->mount[i] || !r->mount[i][0]) continue;
        mount = r->mount[i];
        const int root = snprintf(from, sizeof(from), SANDBOX_PATH "/%s", mount);
        snprintf(from + root, sizeof(from) - (size_t)root, "/%s", rel);
        if (r->mount[1] && !spelling_find(from, (size_t)root)) continue;
        src = open(from, O_RDONLY);
        there = from + root + 1;
    }
    if (src < 0) {
        if (!locked) { rc = 0; goto out; }
        snprintf(r->err, r->err_size, "the game has no %s", rel);
        goto out;
    }
    if (locked) {
        /* still what was copied, so it tells whether this is the same game */
        if (fstat(fd, &sa) || fstat(src, &sb) || sa.st_size != sb.st_size ||
            pread(src, b, (size_t)n, 0) != n || memcmp(a, b, (size_t)n)) {
            snprintf(r->err, r->err_size, "the game is another version than the dump");
            goto out;
        }
        redo = 1;
    } else if (self_digest(src, want) == 0) {
        SHA256_CTX c;
        sha256_init(&c);
        off_t at = 0;
        while ((n = pread(fd, buf, sizeof(buf), at)) > 0) { sha256_update(&c, buf, (size_t)n); at += n; }
        if (n < 0) { snprintf(r->err, r->err_size, "%s cannot be read, errno %d", rel, errno); goto out; }
        sha256_final(&c, got);
        redo = memcmp(want, got, 32) != 0;
        /* decrypting it again would only give the same */
        if (redo && same_but_cut(src, a, head, (uint64_t)at)) { redo = 0; r->uncheckable++; }
        else if (redo) { r->differ++; write_log(g_log_path, "Does not match the game, decrypting it again: %s", rel); }
        else r->good++;
    }
    if (redo) {
        r->todo++;
        fprintf(r->list, "%s/%s\n", mount, there);
        selflist_note(path, "\x4f\x15\x3d\x1d", 4);
        sums_add(path, want, "\x7f" "ELF", 4);      /* hashed anew once it is decrypted */
    }
    rc = 0;
out:
    if (src >= 0) close(src);
    if (fd >= 0) close(fd);
    return rc;
}

static int resume_walk(resume_t *r, const char *root, const char *dir)
{
    struct dirent *e;
    int rc = 0;
    DIR *d = opendir(dir);
    if (!d) { snprintf(r->err, r->err_size, "%s cannot be read, errno %d", dir, errno); return -1; }
    while (rc == 0 && (e = readdir(d))) {
        char p[PATH_MAX];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if (abort_requested()) { snprintf(r->err, r->err_size, "stopped"); rc = -1; }
        else if (lstat(p, &st)) { snprintf(r->err, r->err_size, "%s cannot be read, errno %d", p, errno); rc = -1; }
        else if (S_ISDIR(st.st_mode)) rc = resume_walk(r, root, p);
        else if (S_ISREG(st.st_mode)) {
            rc = resume_file(r, p, p + strlen(root) + 1);
            r->step("Looking for what is missing", r->todo, 0);
        }
    }
    closedir(d);
    return rc;
}

int gpudec_resume(const char *app_dir, const char *dump, const char *patch_dir, const char *patch_dump,
                  gpudec_step_t step, char *err, size_t err_size)
{
    const int one = dump[0] && !strcmp(dump, patch_dump);       /* the update is in the game's folder */
    resume_t r = { .step = step, .err = err, .err_size = err_size };
    int rc = 0;
    g_listed = 0;
    mkdirs(GPUDEC_WORK);
    if (!(r.list = fopen(GPUDEC_ONLY, "w"))) {
        snprintf(err, err_size, "no list can be written, errno %d", errno);
        return -1;
    }
    if (dump[0]) {
        r.mount[0] = one ? patch_dir : app_dir;
        r.mount[1] = one ? app_dir : NULL;
        rc = resume_walk(&r, dump, dump);
    }
    if (rc == 0 && patch_dump[0] && !one && dir_exists(patch_dump)) {
        r.mount[0] = patch_dir;
        r.mount[1] = NULL;
        rc = resume_walk(&r, patch_dump, patch_dump);
    }
    /* a few can differ for good, most of them only in another version */
    if (rc == 0 && r.differ > 2 && r.differ > r.good + r.uncheckable) {
        snprintf(err, err_size, "the game is another version than the dump");
        rc = -1;
    }
    int bad = ferror(r.list);
    if (fclose(r.list) || bad) {
        if (rc == 0) snprintf(err, err_size, "no list can be written, errno %d", errno);
        rc = -1;
    }
    if (rc || !r.todo) unlink(GPUDEC_ONLY);
    else g_listed = 1;
    write_log(g_log_path, "Resume: %d executables are fine, %d cannot be checked, %d to decrypt", r.good, r.uncheckable, r.todo);
    return rc ? -1 : r.todo;
}

int elfldr_start(const unsigned char *elf, size_t len, char *err, size_t err_size)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(ELFLDR_PORT) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof(a))) {
        snprintf(err, err_size, "elfldr does not answer on port %d", ELFLDR_PORT);
        if (s >= 0) close(s);
        return -1;
    }
    for (size_t o = 0; o < len; ) {
        ssize_t n = send(s, elf + o, len - o, MSG_NOSIGNAL);
        if (n <= 0) {
            snprintf(err, err_size, "it could not be started");
            close(s);
            return -1;
        }
        o += n;
    }
    shutdown(s, SHUT_WR);
    return s;
}

typedef struct {
    const char *app_dir;
    struct { const char *mount, *dump; } half[2];   /* game, update */
    char *updated;      /* game and update in one folder: per selflist entry, the update has it */
    int fself, right_game, ended;
    gpudec_step_t step;
    gpudec_result_t *res;
    char *err;
    size_t err_size;
    char **done;        /* the lines of finished files, for on_file */
    int done_count, done_room;
    char **left;        /* "<mount>/<path>" of what the helper left out */
    int left_count;
} run_t;

static int is_left_out(const void *ctx, const char *path)
{
    const run_t *r = ctx;
    for (int half = 0; half < 2; half++) {
        const char *mount = r->half[half].mount, *dump = r->half[half].dump, *rel = path + strlen(dump);
        const size_t len = strlen(mount);
        if (!len || !dump[0] || strncmp(path, dump, strlen(dump)) || *rel != '/') continue;
        while (*rel == '/') rel++;
        for (int i = 0; i < r->left_count; i++)
            if (!strncmp(r->left[i], mount, len) && r->left[i][len] == '/' && !strcmp(r->left[i] + len + 1, rel)) return 1;
    }
    return 0;
}

/* In one folder the update's file has replaced the game's. The game's must not
   be placed then: should the update's fail, it would pass for the right one. */
static void find_updated(run_t *r)
{
    const char *dump = r->half[0].dump, *patch = r->half[1].mount;
    const size_t len = strlen(dump);
    if (!len || !patch[0] || strcmp(dump, r->half[1].dump)) return;
    if (!(r->updated = calloc((size_t)selflist_count() + 1, 1))) return;
    for (int i = 0; i < selflist_count(); i++) {
        const char *p = selflist_at(i);
        char from[PATH_MAX];
        if (strncmp(p, dump, len) || p[len] != '/') continue;
        for (p += len; *p == '/'; p++) ;
        const int root = snprintf(from, sizeof(from), SANDBOX_PATH "/%s", patch);
        snprintf(from + root, sizeof(from) - (size_t)root, "/%s", p);
        r->updated[i] = spelling_find(from, (size_t)root);
    }
}

static int is_updated(const run_t *r, const char *rel)
{
    const size_t len = strlen(r->half[0].dump);
    for (int i = 0; r->updated && i < selflist_count(); i++) {
        const char *p = selflist_at(i);
        if (!r->updated[i]) continue;
        for (p += len; *p == '/'; p++) ;
        if (!strcasecmp(p, rel)) return 1;
    }
    return 0;
}

/* "GOOD prx/a.prx, 1234 bytes, saved", "PART ..." (cannot be checked) or "BAD  ..." */
static void on_file(run_t *r, char *l, int half)
{
    const char *mount = r->half[half].mount, *dump = r->half[half].dump;
    size_t len = strlen(mount);
    int good = l[0] == 'G';
    char *rel = l + 5, *saved = strrchr(rel, ','), *bytes;
    if (!len || strncmp(rel, mount, len) || rel[len] != '/') return;
    rel += len + 1;
    if (!saved || strcmp(saved, ", saved")) return;
    *saved = '\0';
    if (!(bytes = strrchr(rel, ','))) return;
    *bytes = '\0';
    unsigned long size = strtoul(bytes + 1, NULL, 10);
    if (!r->right_game || rel[0] == '/' || strstr(rel, "..")) return;

    char from[PATH_MAX], to[PATH_MAX], tmp[PATH_MAX + 8];
    snprintf(from, sizeof(from), GPUDEC_WORK "/%s/%s%s", mount, rel, good ? "" : ".unverified");
    if (!dump[0]) { unlink(from); return; }     /* this half is not dumped */
    if (!half && is_updated(r, rel)) { unlink(from); r->res->files--; return; }
    snprintf(to, sizeof(to), "%s/%s", dump, rel);
    spelling_fix(to);
    if (place(from, to, size)) {
        write_log(g_log_path, "Could not put %s into the dump, errno %d; it is still in %s", rel, errno, from);
        return;
    }
    if (same(from, to)) unlink(from);
    else {
        write_log(g_log_path, "%s reads back wrong from the dump, a good copy is in %s", rel, from);
        r->res->misplaced++;
        return;
    }
    if (good) r->res->good++;
    else if (l[0] == 'P') {
        r->res->uncheckable++;
        write_log(g_log_path, "Decrypted, but it cannot be checked: %s. The original had debug data that the game does not include and the console does not need", rel);
    } else {
        r->res->unverified++;
        write_log(g_log_path, "Not verified, its SHA-256 does not match: %s", rel);
    }
    if (r->fself) {
        snprintf(tmp, sizeof(tmp), "%s.tmp", to);
        if (!rename(to, tmp)) {
            if (elf2fself(tmp, to) == 0) unlink(tmp);
            else { rename(tmp, to); write_log(g_log_path, "FSELF of %s failed", rel); }
        }
    }
}

static void on_line(run_t *r, char *l)
{
    int a, b;
    char *p;
    if (!strncmp(l, "> ", 2)) l += 2;
#ifndef DEC_QUIET
    else if (!strncmp(l, "PROBE ", 6)) write_log(g_log_path, "%s", l += 6);
#endif
    else return;
    if ((p = strstr(l, "executables of ")) && !strncmp(l, "STEP A", 6)) {
        r->right_game = !strcmp(p + 15, r->app_dir);
        write_log(g_log_path, "Preparing to decrypt...");
    } else if (sscanf(l, "%d files, %d MB", &a, &b) == 2) {
        r->res->files = a + r->res->left_out;
        write_log(g_log_path, "%d executables to decrypt, %d MB", a, b);
    } else if (sscanf(l, "load %d of %d:", &a, &b) == 2) {
        /* on the drive before it is loaded: if the console goes down, this is the file */
        write_log(g_log_path, "Loading %s", l + 5);
        r->step("Preparing to decrypt - keep the game open", a - 1, b);
    } else if (!strncmp(l, "part ", 5)) {
        write_log(g_log_path, "Loading %s", l + 5);
    } else if (strstr(l, "CLOSE THE GAME NOW")) {
        char why[128] = "";
        write_log(g_log_path, "Closing game...");
        sleep(3);   /* the helper is only just done loading */
        if (app_running_id() > 0 && app_close_running(why, sizeof(why)) == 0) {
            /* the helper goes on when the game is gone, whoever closed it */
            r->step("Closing the game - if it stays open, close it yourself", 0, 0);
            printf_notification("Closing the game.\nStill open in 30 seconds? Close it yourself.\nThen stay on the home screen.");
        } else {
            write_log(g_log_path, "The game could not be closed: %s", why[0] ? why : "not reported as running");
            r->step("CLOSE THE GAME NOW (PS button, Options, Close Game)", 0, 0);
            printf_notification("Close the game now.\nPS button, Options, Close Game.\nThen stay on the home screen.");
        }
    } else if (!strncmp(l, "game closed", 11)) {
        write_log(g_log_path, "Game closed. Please be patient and don't touch anything for 20 seconds");
        r->step("Game closed - don't touch anything, please wait 20 seconds", 0, 0);
        printf_notification("Game closed.\nDon't touch anything.\nPlease wait 20 seconds...");
    } else if (!strncmp(l, "STEP C", 6)) {
        write_log(g_log_path, "Decrypting...");
        r->step("Decrypting - stay on the home screen", 0, r->res->files - r->res->left_out);
    } else if (!strncmp(l, "GOOD ", 5) || !strncmp(l, "PART ", 5) || !strncmp(l, "BAD  ", 5)) {
        const char *name = strchr(l + 5, '/'), *end = strrchr(l, ',');
        for (const char *c = end; c && c > l && *--c != ','; ) end = c - 1;     /* the comma before the size */
        name = name ? name + 1 : l + 5;
        write_log(g_log_path, "%s: %.*s%s", l[0] == 'G' ? "Good" : l[0] == 'P' ? "Decrypted, cannot be checked" : "Not verified",
                  end > name ? (int)(end - name) : (int)strlen(name), name, strstr(l, "NOT SAVED") ? " (could not be saved)" : "");
        /* placed when the helper is gone: no drive is written while the GPU works */
        if (r->done_count == r->done_room) {
            char **more = realloc(r->done, (size_t)(r->done_room + 128) * sizeof(*more));
            if (more) { r->done = more; r->done_room += 128; }
        }
        if (r->done_count < r->done_room && (r->done[r->done_count] = strdup(l))) r->done_count++;
        else write_log(g_log_path, "Out of memory, left in " GPUDEC_WORK ": %s", l);
        r->step("Decrypting - stay on the home screen", r->done_count, r->res->files - r->res->left_out);
    } else if (!strncmp(l, "STOP", 4)) {
        snprintf(r->err, r->err_size, "%s", l + 4 + (l[4] == ' '));
        write_log(g_log_path, "Decryption stopped: %s", r->err);
    } else if (!strncmp(l, "LEFT ", 5)) {
        if (r->right_game) {
            char **more = realloc(r->left, (size_t)(r->left_count + 1) * sizeof(*more));
            if (more) r->left = more;
            if (more && (r->left[r->left_count] = strdup(l + 5))) r->left_count++;
            r->res->left_out++;
        }
        write_log(g_log_path, "Left encrypted, loading it would crash the console on %x.%02x: %s", firmware() >> 8, firmware() & 0xff, l + 5);
    } else if (!strncmp(l, "NOTE ", 5)) {
        write_log(g_log_path, "%s", l + 5);
    } else if (!strncmp(l, "CLEANUP", 7)) {
        write_log(g_log_path, "Cleaning up failed: restart the PS5 before the next dump");
    } else if (!strncmp(l, "END ", 4)) {
        r->ended = 1;
    }
}

int gpudec_run(const char *app_dir, const char *dump, const char *patch_dir, const char *patch_dump, int fself,
               gpudec_step_t step, gpudec_result_t *res, char *err, size_t err_size)
{
    run_t r = { .app_dir = app_dir, .half = {{app_dir, dump}, {patch_dir, patch_dump}}, .fself = fself, .step = step,
                .res = res, .err = err, .err_size = err_size };
    char line[1024];
    size_t have = 0;
    memset(res, 0, sizeof(*res));
    err[0] = '\0';
    if (!g_listed) unlink(GPUDEC_ONLY);     /* one that an earlier run left behind */
    g_listed = 0;

    if (gpudec_used()) snprintf(err, err_size, "restart the PS5 first");
    else {
        step("Preparing to decrypt - keep the game open", 0, 0);
        drop_stale_copies();
        int s = elfldr_start(gpudec_elf, gpudec_elf_len, err, err_size);
        if (s >= 0) {
            g_runs++;
            write_log(g_log_path, "Decryption %d since the console was started", g_runs);
            if (!gpudec_proven(firmware()))
                write_log(g_log_path, "TEST: this decryption was only proven on 14.00 and 14.10, not on %x.%02x", firmware() >> 8, firmware() & 0xff);
            mark(1);
            find_updated(&r);   /* while the game is still mounted */
            for (;;) {
                struct pollfd pf = { .fd = s, .events = POLLIN };
                char c[512];
                int rc = poll(&pf, 1, QUIET_MAX * 1000);
                if (rc < 0 && errno == EINTR) continue;
                if (rc <= 0) { snprintf(err, err_size, "no answer"); break; }
                ssize_t n = read(s, c, sizeof(c));
                if (n <= 0) break;
                for (ssize_t i = 0; i < n; i++) {
                    if (c[i] == '\n') {
                        while (have && line[have - 1] == '\r') have--;
                        line[have] = '\0';
                        on_line(&r, line);
                        have = 0;
                    } else if (have < sizeof(line) - 1) line[have++] = c[i];
                }
            }
            close(s);
            if (r.ended) mark(0);
        }
    }
    if (r.ended && !r.right_game) snprintf(err, err_size, "another game was running, not %s", app_dir);
    if (!r.ended && !err[0]) snprintf(err, err_size, "it ended early");
    /* the update last: in one folder with the game its files are the ones that count */
    for (int half = 0; half < 2; half++) {
        if (half && dump[0] && !strcmp(dump, patch_dump)) spelling_begin(dump);
        for (int i = 0; i < r.done_count; i++) {
            char *l = strdup(r.done[i]);
            if (!half) step("Moving the decrypted files into the dump", i, r.done_count);
            if (l) on_file(&r, l, half);
            free(l);
        }
    }
    spelling_end();
    for (int i = 0; i < r.done_count; i++) free(r.done[i]);
    free(r.done);
    free(r.updated);
    for (int half = 0; half < 2; half++) {
        char p[PATH_MAX];
        snprintf(p, sizeof(p), GPUDEC_WORK "/%s", r.half[half].mount);
        if (r.half[half].mount[0]) prune(p);
    }
    prune(GPUDEC_WORK "/encrypted");
    res->encrypted = count_selfs(res->files, step, is_left_out, &r, &res->out_of_reach);
    for (int i = 0; i < r.left_count; i++) free(r.left[i]);
    free(r.left);
    write_log(g_log_path, "%d files were encrypted when copied, %d still are", selflist_count(), res->encrypted);
    return r.ended && r.right_game ? 0 : -1;
}
