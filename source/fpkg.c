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
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "dlc_installed.h"
#include "dlc_keys.h"
#include "dlc_owned.h"
#include "app_scan.h"
#include "fpkg.h"
#include "ps5_dumper.h"
#include "sums.h"
#include "utils.h"

extern const unsigned char fpkg_elf[];
extern const size_t        fpkg_elf_len;

#define ARGS_FILE   GPUDEC_WORK "/fpkg-args"
#define CANCEL_FILE GPUDEC_WORK "/fpkg-cancel"
#define KEYS_FILE   GPUDEC_WORK "/fpkg-keys"     /* the helper does not see a network share */
/* It says something twice a second while it works; opening a large game or a
   slow drive's flush can take a while. */
#define SILENT_MAX  600

void fpkg_settings(dumper_config_t *cfg, int is_ps4)
{
    cfg->fpkg = is_ps4 ? cfg->ps4_fpkg : cfg->ps5_fpkg;
    if (!is_ps4) cfg->ps4_update_apart = 0;     /* the console has only the updated game */
    if (!cfg->fpkg) return;
    cfg->split = 3;
    cfg->enable_elf2fself = 0;
}

void fpkg_work_dir(const char *dest, const char *title_id, char *out, size_t out_size)
{
    snprintf(out, out_size, "%s/" FPKG_WORK_PREFIX "%s", dest, title_id);
}

static void part_path(const char *work, char *out, size_t out_size)  { snprintf(out, out_size, "%s/package.part", work); }
static void state_path(const char *work, char *out, size_t out_size) { snprintf(out, out_size, "%s/package.state", work); }

static int any_file(const char *dir)
{
    struct dirent *e;
    int any = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    while (!any && (e = readdir(d))) any = e->d_name[0] != '.';
    closedir(d);
    return any;
}

/* The entry of dest called "[Title]-[CUSA01234]" and then end, as the helper
   names a package. */
static int find_named(const char *dest, const char *title_id, const char *end, int dir, char *out, size_t out_size)
{
    char tail[32], p[700];
    struct dirent *e;
    int found = 0;
    const size_t len = (size_t)snprintf(tail, sizeof(tail), "[%s]%s", title_id, end);
    DIR *d = opendir(dest);
    if (!d) return 0;
    while (!found && (e = readdir(d))) {
        const size_t n = strlen(e->d_name);
        if (e->d_name[0] != '[' || n < len || strcmp(e->d_name + n - len, tail)) continue;
        snprintf(p, sizeof(p), "%s/%s", dest, e->d_name);
        found = dir ? dir_exists(p) : file_exists(p);
        if (found && out) snprintf(out, out_size, "%s", p);
    }
    closedir(d);
    return found;
}

static int package_there(const char *dest, const char *title_id)
{
    char dir[700];
    return find_named(dest, title_id, ".pkg", 0, NULL, 0) ||
           (find_named(dest, title_id, "", 1, dir, sizeof(dir)) && find_named(dir, title_id, ".pkg", 0, NULL, 0));
}

/* As the helper's file_name(): what a file system or a tool may trip over is
   left out. */
static void game_name(const char *title, const char *title_id, char *out, size_t out_size)
{
    char t[128];
    size_t n = 0;
    for (const unsigned char *c = (const unsigned char *)title; *c && n < sizeof(t) - 5; ) {
        if (c[0] == 0xE2 && c[1] == 0x84 && c[2] == 0xA2) { c += 3; continue; }                /* TM */
        if (c[0] == 0xC2 && (c[1] == 0xAE || c[1] == 0xA9)) { c += 2; continue; }              /* (R), (C) */
        if (*c < 0x20 || strchr("<>:\"/\\|?*", *c)) { c++; continue; }
        if (*c == ' ' && (!n || t[n - 1] == ' ')) { c++; continue; }
        t[n++] = (char)*c++;
    }
    while (n && ((t[n - 1] & 0xC0) == 0x80 ? 0 : t[n - 1] == ' ' || t[n - 1] == '.')) n--;
    t[n] = '\0';
    if (n) snprintf(out, out_size, "[%s]-[%s]", t, title_id);
    else   snprintf(out, out_size, "[%s]", title_id);
}

/* dest/X.pkg to dest/X/X.pkg; made is changed to say so. */
static int into_folder(char *made, size_t made_size)
{
    char dir[700], to[1000];
    const size_t n = strlen(made);
    const char *name = strrchr(made, '/');
    if (n < 5 || !name || strcmp(made + n - 4, ".pkg")) return -1;
    snprintf(dir, sizeof(dir), "%.*s", (int)(n - 4), made);
    snprintf(to, sizeof(to), "%s%s", dir, name);
    mkdirs(dir);
    if (rename(made, to) != 0) {
        write_log(g_log_path, "Package: %s could not be moved into its folder, errno %d", made, errno);
        rmdir(dir);
        return -1;
    }
    snprintf(made, made_size, "%s", to);
    return 0;
}

void fpkg_dlc_dir(const char *dest, const char *title_id, const char *title, int make, char *out, size_t out_size)
{
    char game[700], pkg[1000], name[200];
    if (!find_named(dest, title_id, "", 1, game, sizeof(game))) {
        if (find_named(dest, title_id, ".pkg", 0, pkg, sizeof(pkg))) {
            snprintf(game, sizeof(game), "%.*s", (int)strlen(pkg) - 4, pkg);
            if (make) into_folder(pkg, sizeof(pkg));
        } else {
            game_name(title, title_id, name, sizeof(name));
            snprintf(game, sizeof(game), "%s/%s", dest, name);
        }
    }
    snprintf(out, out_size, "%s/DLC", game);
    if (make) mkdirs(out);
}

void fpkg_dlc_waiting(const char *work, char *out, size_t out_size) { snprintf(out, out_size, "%s/DLC", work); }

void fpkg_dlc_dir_drop(const char *dlc)
{
    char game[1000];
    snprintf(game, sizeof(game), "%.*s", (int)(strrchr(dlc, '/') - dlc), dlc);
    if (rmdir(dlc) == 0) rmdir(game);       /* neither goes when something is in it */
}

/* An update only goes over the package it was made with, and that one is being
   replaced. Takes no file but those named as ours. */
static void drop_old_updates(const char *dir, const char *title_id)
{
    char updates[1000], mark[32], p[1400];
    struct dirent *e;
    snprintf(updates, sizeof(updates), "%s/Updates", dir);
    snprintf(mark, sizeof(mark), "[%s]-[v", title_id);
    DIR *d = opendir(updates);
    if (!d) return;
    while ((e = readdir(d))) {
        const size_t n = strlen(e->d_name);
        if (e->d_name[0] != '[' || n < 5 || strcmp(e->d_name + n - 5, "].pkg") || !strstr(e->d_name, mark)) continue;
        snprintf(p, sizeof(p), "%s/%s", updates, e->d_name);
        write_log(g_log_path, "Package: removing %s, it was made for the package that is replaced", p);
        unlink(p);
    }
    closedir(d);
    rmdir(updates);
}

/* The package of a DLC in dir, by its content id or by a title, which is looked
   into for the id. Not the one called but. */
static int find_dlc(const char *dir, const char *id, const char *but, char *out, size_t out_size)
{
    struct dirent *e;
    int found = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    while (!found && (e = readdir(d))) {
        char has[37];
        const size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 4, ".pkg") || !strcmp(e->d_name, but)) continue;
        snprintf(out, out_size, "%s/%s", dir, e->d_name);
        found = e->d_name[0] == '[' ? dlc_package_id(out, has) == 0 && !strcmp(has, id)
                                    : n == strlen(id) + 4 && !strncmp(e->d_name, id, n - 4);
    }
    closedir(d);
    return found;
}

/* Where the package from goes in dir: under its name, unless another DLC has
   that there. */
static void dlc_place(const char *from, const char *dir, char *to, size_t to_size)
{
    char id[37], has[37];
    snprintf(to, to_size, "%s%s", dir, strrchr(from, '/'));
    if (dlc_package_id(from, id) == 0 && file_exists(to) && (dlc_package_id(to, has) != 0 || strcmp(has, id)))
        snprintf(to, to_size, "%s/%s.pkg", dir, id);
}

/* to is there now: the same DLC under its other name was replaced by it. */
static void dlc_placed(const char *dir, const char *to)
{
    char id[37], old[1400];
    if (dlc_package_id(to, id) != 0 || !find_dlc(dir, id, strrchr(to, '/') + 1, old, sizeof(old))) return;
    write_log(g_log_path, "Package: removing %s, replaced by %s", old, to);
    unlink(old);
}

/* Everything is finished: from the working folder to dest, in a folder of the
   game's when something goes beside its package. made is where that is. */
static int place(const char *work, const char *dest, const char *title_id, char *made, size_t made_size)
{
    static const char *const beside[] = { "DLC", "Updates" };
    char from[2][600], dir[1000], to[1000];
    int any = 0, rc = 0;
    for (int k = 0; k < 2; k++) {
        snprintf(from[k], sizeof(from[k]), "%s/%s", work, beside[k]);
        any |= any_file(from[k]);
    }
    snprintf(to, sizeof(to), "%s%s", dest, strrchr(made, '/'));
    if (rename(made, to) != 0) {
        write_log(g_log_path, "Package: %s could not be moved to %s, errno %d", made, to, errno);
        return -1;
    }
    snprintf(made, made_size, "%s", to);
    snprintf(dir, sizeof(dir), "%.*s", (int)strlen(made) - 4, made);
    /* a folder from an earlier dump is used again */
    if (!any && !dir_exists(dir)) return 0;
    drop_old_updates(dir, title_id);
    if (into_folder(made, made_size) != 0) return -1;
    for (int k = 0; k < 2; k++) {
        struct dirent *e;
        if (!any_file(from[k])) continue;
        snprintf(to, sizeof(to), "%s/%s", dir, beside[k]);
        mkdirs(to);
        DIR *d = opendir(from[k]);
        while (d && (e = readdir(d))) {
            char a[1400], b[1400];
            if (e->d_name[0] == '.') continue;
            snprintf(a, sizeof(a), "%s/%s", from[k], e->d_name);
            if (k == 0) dlc_place(a, to, b, sizeof(b));
            else        snprintf(b, sizeof(b), "%s/%s", to, e->d_name);
            if (rename(a, b) == 0) {
                if (k == 0) dlc_placed(to, b);
                continue;
            }
            write_log(g_log_path, "Package: %s could not be moved to %s, errno %d", a, b, errno);
            rc = -1;
        }
        if (d) closedir(d);
    }
    return rc;
}

dump_presence_t fpkg_presence(const char *dest, const char *title_id, int is_ps4, const dumper_config_t *cfg)
{
    char work[512];
    if (!cfg->fpkg) return dump_presence(dest, title_id, is_ps4, cfg->split);
    fpkg_work_dir(dest, title_id, work, sizeof(work));
    /* An unfinished one first: with it a finished package is an older one. */
    if (dir_exists(work)) return DUMP_INCOMPLETE;
    return package_there(dest, title_id) ? DUMP_PRESENT : DUMP_ABSENT;
}

/* An update on its own: these are there from its begin to its end, and then
   Updates/ is. */
static void update_paths(const char *work, char *part, char *state, char *dir, size_t size)
{
    snprintf(part, size, "%s/update.part", work);
    snprintf(state, size, "%s/update.state", work);
    snprintf(dir, size, "%s/Updates", work);
}

int fpkg_begun(const char *work)
{
    char part[600], state[600], upart[600], ustate[600], updates[600];
    const char *id = strrchr(work, '-');
    part_path(work, part, sizeof(part));
    state_path(work, state, sizeof(state));
    /* the game's may be finished already, and wait for the update's */
    if (!(file_exists(state) && file_exists(part)) && !(id && find_named(work, id + 1, ".pkg", 0, NULL, 0))) return 0;
    update_paths(work, upart, ustate, updates, sizeof(upart));
    if (!file_exists(upart) && !dir_exists(updates)) return 1;      /* it has none of its own */
    return any_file(updates) || (file_exists(upart) && file_exists(ustate));
}

uint64_t fpkg_installed_size(const char *title_id)
{
    static const char *const at[2][3] = {
        { "/user/app/%s/app.pkg", "/mnt/ext1/user/app/%s/app.pkg", "/mnt/ext0/user/app/%s/app.pkg" },
        { "/user/patch/%s/patch.pkg", "/mnt/ext1/user/patch/%s/patch.pkg", "/mnt/ext0/user/patch/%s/patch.pkg" },
    };
    uint64_t size[2] = {0};
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 3 && !size[k]; i++) {
            char p[128];
            struct stat st;
            snprintf(p, sizeof(p), at[k][i], title_id);
            if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) size[k] = (uint64_t)st.st_size;
        }
    return size[0] ? size[0] + size[1] : 0;
}

static int g_titles;

void fpkg_dlc_titles(int on) { g_titles = on; }

static unsigned long long owned_count;      /* the number of run()'s last "OK" */

/* On the screen and in the log, as often as the copy says how far it is. */
static void tell(const char *what, unsigned long long done, unsigned long long of)
{
    static char last[96];
    static time_t started, told;
    static unsigned long long before;       /* what it starts from was not done in this time */
    const time_t now = time(NULL);
    if (strcmp(last, what) || done <= before) {
        snprintf(last, sizeof(last), "%s", what);
        started = told = now;
        before = done;
    }
    if (!of || done >= of || now - told < 7) return;
    told = now;
    const double gb = 1024.0 * 1024 * 1024, speed = (double)(done - before) / (double)(now - started);
    const int pct = (int)(done * 100 / of), eta = speed > 0 ? (int)((double)(of - done) / speed) : 0;
    printf_notification_quiet("%s\nProgress: %d%%\n%.2fGB of %.2fGB\nAverage speed: %.2f MB/s\nETA: %02d:%02d:%02d",
                              what, pct, (double)done / gb, (double)of / gb, speed / 1048576, eta / 3600, eta / 60 % 60, eta % 60);
    write_log(g_log_path, "%s: %d%% %.2f/%.2f GB Average speed: %.2f MB/s ETA: %02d:%02d:%02d",
              what, pct, (double)done / gb, (double)of / gb, speed / 1048576, eta / 3600, eta / 60 % 60, eta % 60);
}

/* Runs the helper with one argument a line. "OK <size> <path>" ends it well. */
static int run(const char *const *args, int count, gpudec_step_t step, char *out, size_t out_size, char *err, size_t err_size)
{
    char line[1400];
    size_t have = 0;
    int rc = -1, silent = 0, cancelled = 0;

    err[0] = '\0';
    mkdirs(GPUDEC_WORK);
    unlink(CANCEL_FILE);
    FILE *f = fopen(ARGS_FILE, "w");
    if (!f) { snprintf(err, err_size, "its arguments cannot be written, errno %d", errno); return -1; }
    /* begin and finish have nothing to do with a DLC's name */
    if (g_titles && (!strncmp(args[0], "key", 3) || !strncmp(args[0], "addon", 5) || !strcmp(args[0], "owned"))) fputs("titles\n", f);
    for (int i = 0; i < count; i++) fprintf(f, "%s\n", args[i]);
    const int bad = ferror(f);
    if (fclose(f) || bad) { snprintf(err, err_size, "its arguments cannot be written"); return -1; }

    int s = elfldr_start(fpkg_elf, fpkg_elf_len, err, err_size);
    if (s < 0) { unlink(ARGS_FILE); return -1; }
    for (int more = 1; more; ) {
        struct pollfd pf = { .fd = s, .events = POLLIN };
        char c[512];
        if (abort_requested() && !cancelled) {
            /* it ends by itself, so that nothing is still writing when we go on */
            int fd = open(CANCEL_FILE, O_WRONLY | O_CREAT, 0644);
            if (fd >= 0) close(fd);
            cancelled = 1;
        }
        int n = poll(&pf, 1, 1000);
        if (n < 0 && errno == EINTR) continue;
        if (n == 0 && ++silent < SILENT_MAX) continue;
        if (n <= 0) { snprintf(err, err_size, "the package writer does not answer"); break; }
        silent = 0;
        ssize_t got = read(s, c, sizeof(c));
        if (got <= 0) break;
        for (ssize_t i = 0; i < got; i++) {
            unsigned long long done, of;
            int at = 0;
            if (c[i] != '\n') { if (have < sizeof(line) - 1) line[have++] = c[i]; continue; }
            while (have && line[have - 1] == '\r') have--;
            line[have] = '\0';
            have = 0;
            if (sscanf(line, "P %llu %llu %n", &done, &of, &at) >= 2 && at) {
                char what[96];
                tell(line + at, done, of);
                snprintf(what, sizeof(what), "%s, MB", line + at);      /* the page goes by the ", MB" */
                step(what, (int)(done >> 20), (int)(of >> 20));
            } else if (!strncmp(line, "L ", 2)) {
                write_log(g_log_path, "Package: %s", line + 2);
            } else if (!strncmp(line, "ERR ", 4)) {
                snprintf(err, err_size, "%s", line + 4);
                more = 0;
            } else if (sscanf(line, "OK %llu %n", &done, &at) >= 1 && at) {
                owned_count = done;
                if (strcmp(args[0], "owned") && strcmp(args[0], "keys")) write_log(g_log_path, "Package: %llu MB, %s", done >> 20, line + at);
                if (out) snprintf(out, out_size, "%s", line + at);
                rc = 0;
                more = 0;
            } else if (line[0]) write_log(g_log_path, "Package: %s", line);
        }
    }
    close(s);
    unlink(CANCEL_FILE);
    unlink(ARGS_FILE);
    if (rc && !err[0]) snprintf(err, err_size, "the package writer ended early");
    if (rc) write_log(g_log_path, "Package: FAILED, %s", err);
    return rc;
}

static int is_ps5(const char *title_id) { return !strncmp(title_id, "PPSA", 4); }

void fpkg_skip_path(const char *work, char *out, size_t out_size) { snprintf(out, out_size, "%s/left-out.txt", work); }

int fpkg_begin(const char *work, const char *app_dir, const char *dump, const char *patch_dir, const char *patch, int apart,
               gpudec_step_t step, char *err, size_t err_size)
{
    char part[600], state[600], image[2][400];
    snprintf(image[0], sizeof(image[0]), SANDBOX_PATH "/%s-nest/pfs_image.dat", app_dir);
    snprintf(image[1], sizeof(image[1]), SANDBOX_PATH "/%s-nest/pfs_image.dat", patch_dir);
    part_path(work, part, sizeof(part));
    state_path(work, state, sizeof(state));
    if (is_ps5(app_dir)) {
        char skip[600], mount[400];
        fpkg_skip_path(work, skip, sizeof(skip));
        snprintf(mount, sizeof(mount), SANDBOX_PATH "/%s", app_dir);
        const char *ps5[] = { "begin-ps5", part, state, mount, dump, skip };
        return run(ps5, file_exists(skip) ? 6 : 5, step, NULL, 0, err, err_size);
    }
    const char *args[] = { "begin", part, state, image[0], dump, image[1], patch };
    if (!patch_dir[0] || !apart) return run(args, patch_dir[0] ? 7 : 5, step, NULL, 0, err, err_size);

    char upart[600], ustate[600], updates[600];
    update_paths(work, upart, ustate, updates, sizeof(upart));
    const char *update[] = { "begin-update", upart, ustate, image[1], patch };
    return run(update, 5, step, NULL, 0, err, err_size) != 0 ? -1 : run(args, 5, step, NULL, 0, err, err_size);
}

int fpkg_finish(const char *work, const char *dest, const char *title_id, const char *dump, const char *patch,
                gpudec_step_t step, char *out, size_t out_size, char *err, size_t err_size)
{
    char part[600], state[600], upart[600], ustate[600], updates[600];
    part_path(work, part, sizeof(part));
    state_path(work, state, sizeof(state));
    update_paths(work, upart, ustate, updates, sizeof(upart));
    const int apart = file_exists(upart) || dir_exists(updates);
    const char *args[] = { is_ps5(title_id) ? "finish-ps5" : "finish", part, state, work, dump, patch };
    /* stays in the working folder until all of it is done, so it can be resumed */
    if (!find_named(work, title_id, ".pkg", 0, out, out_size) &&
        run(args, patch[0] && !apart ? 6 : 5, step, out, out_size, err, err_size) != 0) return -1;
    if (apart && !any_file(updates)) {
        const char *update[] = { "finish-update", upart, ustate, updates, patch, out };
        mkdirs(updates);
        if (run(update, 6, step, NULL, 0, err, err_size) != 0) return -1;
    }
    if (place(work, dest, title_id, out, out_size) == 0) return 0;
    snprintf(err, err_size, "it is finished, but could not be moved out of %s", work);
    return -1;
}

int fpkg_owned(const char *dlc, const char *there, const char *title_id, gpudec_step_t step, char *err, size_t err_size)
{
    char made[1000] = "";
    if (!file_exists(ENTITLEMENTS)) { snprintf(err, err_size, "the console has no list of them"); return -1; }
    mkdirs(dlc);
    unlink(KEYS_FILE);
    const int keys = dlc_keys_save(KEYS_FILE) > 0 ? 2 : 0;
    const char *all[6 + 2 * DLC_MAX] = { "keys", KEYS_FILE, "owned", dlc, ENTITLEMENTS, title_id };
    const char **args = all + 2;
    dlc_installed_t *have = calloc(DLC_MAX, sizeof(*have));
    int n = have ? dlc_installed(title_id, have, DLC_MAX) : 0;
    for (int i = 0; i < n; i++) args[4 + i] = have[i].label;
    static char small[DLC_MAX][37];
    const int owned = dlc_owned_small(title_id, small, DLC_MAX);
    for (int i = 0; i < owned; i++) if (fpkg_dlc_there(there, small[i])) args[4 + n++] = small[i] + 20;
    owned_count = 0;
    const int rc = run(args - keys, 4 + n + keys, step, made, sizeof(made), err, err_size);
    unlink(KEYS_FILE);
    free(have);
    if (rc != 0) return -1;
    return (int)owned_count;
}

int fpkg_dlc_there(const char *dlc, const char *name)
{
    char id[37], p[1400];
    snprintf(id, sizeof(id), "%.36s", name);        /* without its "-ac" */
    return find_dlc(dlc, id, "", p, sizeof(p));
}

/* "<content id>-ac", whose last 16 before that are the label. */
static const char *dlc_key(const char *name)
{
    char label[17];
    if (strlen(name) < 36) return NULL;
    snprintf(label, sizeof(label), "%.16s", name + 20);
    return dlc_keys_of(label);
}

static int pack_dlc(const char *dest, const char *title_id, const char *name, const char *dlc, int empty,
                    gpudec_step_t step, char *err, size_t err_size)
{
    char work[512], loose[700], part[700], mount[700], note[760] = "";
    fpkg_work_dir(dest, title_id, work, sizeof(work));
    snprintf(loose, sizeof(loose), "%s/%s", work, name);
    snprintf(part, sizeof(part), "%s/dlc.part", work);
    if (empty) snprintf(mount, sizeof(mount), "%s/dlc-empty", work);
    else       snprintf(mount, sizeof(mount), SANDBOX_PATH "/%s", name);
    if (empty) {
        mkdirs(mount);
        snprintf(note, sizeof(note), "%s/unlock.txt", mount);
        if (!is_ps5(title_id)) {        /* a PS4 package has to have a file */
            FILE *f = fopen(note, "w");
            if (f) { fputs("This DLC holds no files, it unlocks what the game has.\n", f); fclose(f); }
        }
    }
    mkdirs(loose);
    mkdirs(dlc);
    dump_dlc_metadata(title_id, name, loose);
    const char *key = is_ps5(title_id) ? dlc_key(name) : NULL;
    const char *all[] = { "key", key, is_ps5(title_id) ? "addon-ps5" : "addon", part, dlc, mount, loose };
    const int rc = run(key ? all : all + 2, key ? 7 : 5, step, NULL, 0, err, err_size);
    unlink(part);
    dump_remove_tree(loose);
    sums_forget(loose);     /* they are no part of a dump */
    if (empty) {
        unlink(note);
        rmdir(mount);
    }
    rmdir(work);        /* stays when a game's package is in it */
    return rc;
}

int fpkg_dlc(const char *dest, const char *title_id, const char *name, const char *dlc,
             gpudec_step_t step, char *err, size_t err_size)
{
    return pack_dlc(dest, title_id, name, dlc, 0, step, err, err_size);
}

int fpkg_dlc_empty(const char *dest, const char *title_id, const char *name, const char *dlc,
                   gpudec_step_t step, char *err, size_t err_size)
{
    return pack_dlc(dest, title_id, name, dlc, 1, step, err, err_size);
}

void fpkg_stage(const char *title_id, char *out, size_t out_size)
{
    char work[512];
    fpkg_discard(GPUDEC_WORK, title_id);        /* what a run that was cut off left */
    fpkg_work_dir(GPUDEC_WORK, title_id, work, sizeof(work));
    fpkg_dlc_waiting(work, out, out_size);
}

/* Not fs_copy_file(): that one notes what it copies as part of a dump. */
static int copy_package(const char *from, const char *to)
{
    static char buf[0x10000];
    ssize_t n = -1;
    int in = open(from, O_RDONLY), out = in < 0 ? -1 : open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out >= 0)
        while ((n = read(in, buf, sizeof(buf))) > 0)
            if (write(out, buf, (size_t)n) != n) { n = -1; break; }
    if (out >= 0 && fsync(out) != 0) n = -1;
    const int err = errno;
    if (out >= 0 && close(out) != 0) n = -1;
    if (in >= 0) close(in);
    if (n != 0) errno = err;
    return n == 0 ? 0 : -1;
}

int fpkg_deliver(const char *title_id, const char *stage, const char *dlc)
{
    struct dirent *e;
    int there = 0;
    DIR *d = opendir(stage);
    while (d && !abort_requested() && (e = readdir(d))) {
        char from[1400], to[1400], part[1410];
        const size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 4, ".pkg")) continue;
        snprintf(from, sizeof(from), "%s/%s", stage, e->d_name);
        dlc_place(from, dlc, to, sizeof(to));
        snprintf(part, sizeof(part), "%s.part", to);
        mkdirs(dlc);
        /* an older one stays until the new one is whole */
        if (copy_package(from, part) == 0 && rename(part, to) == 0) {
            write_log(g_log_path, "DLC: %s", to);
            dlc_placed(dlc, to);
            there++;
            continue;
        }
        write_log(g_log_path, "WARNING: DLC package %s could not be written, errno %d, it is LEFT OUT", to, errno);
        unlink(part);
    }
    if (d) closedir(d);
    fpkg_discard(GPUDEC_WORK, title_id);
    return there;
}

int fpkg_discard(const char *dest, const char *title_id)
{
    char work[512];
    /* the name says it is ours: exactly the prefix and a title id */
    if (strlen(title_id) != 9 || strspn(title_id, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 9) return -1;
    fpkg_work_dir(dest, title_id, work, sizeof(work));
    return dir_exists(work) ? dump_remove_tree(work) : 0;
}

int fpkg_list(const char *dest, dump_entry_t *out, int max)
{
    struct dirent *e;
    int n = 0;
    DIR *d = opendir(dest);
    if (!d) return 0;
    while (n < max && (e = readdir(d))) {
        const char *id = e->d_name + strlen(FPKG_WORK_PREFIX);
        char work[512];
        dump_entry_t in[2];
        if (strncmp(e->d_name, FPKG_WORK_PREFIX, strlen(FPKG_WORK_PREFIX)) || strlen(id) != 9) continue;
        fpkg_work_dir(dest, id, work, sizeof(work));
        if (!dir_exists(work)) continue;
        memset(&out[n], 0, sizeof(out[n]));
        if (dump_list_incomplete(work, in, 2) > 0) out[n] = in[0];
        snprintf(out[n].folder, sizeof(out[n].folder), "%s", e->d_name);
        snprintf(out[n].title_id, sizeof(out[n].title_id), "%s", id);
        if (!out[n].state[0]) snprintf(out[n].state, sizeof(out[n].state), "failed");
        n++;
    }
    closedir(d);
    return n;
}
