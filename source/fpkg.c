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

#include "app_scan.h"
#include "fpkg.h"
#include "utils.h"

extern const unsigned char fpkg_elf[];
extern const size_t        fpkg_elf_len;

#define ARGS_FILE   GPUDEC_WORK "/fpkg-args"
#define CANCEL_FILE GPUDEC_WORK "/fpkg-cancel"
/* It says something twice a second while it works; opening a large game or a
   slow drive's flush can take a while. */
#define SILENT_MAX  600

void fpkg_settings(dumper_config_t *cfg, int is_ps4)
{
    if (!is_ps4) cfg->ps4_fpkg = 0;
    if (!cfg->ps4_fpkg) return;
    cfg->split = 3;
    cfg->enable_elf2fself = 0;
}

void fpkg_work_dir(const char *dest, const char *title_id, char *out, size_t out_size)
{
    snprintf(out, out_size, "%s/" FPKG_WORK_PREFIX "%s", dest, title_id);
}

static void part_path(const char *work, char *out, size_t out_size)  { snprintf(out, out_size, "%s/package.part", work); }
static void state_path(const char *work, char *out, size_t out_size) { snprintf(out, out_size, "%s/package.state", work); }

/* "[Title]-[CUSA01234].pkg", as the helper names one. */
static int package_there(const char *dest, const char *title_id)
{
    char tail[32];
    struct dirent *e;
    int found = 0;
    const size_t len = (size_t)snprintf(tail, sizeof(tail), "[%s].pkg", title_id);
    DIR *d = opendir(dest);
    if (!d) return 0;
    while (!found && (e = readdir(d))) {
        const size_t n = strlen(e->d_name);
        found = e->d_name[0] == '[' && n >= len && !strcmp(e->d_name + n - len, tail);
    }
    closedir(d);
    return found;
}

dump_presence_t fpkg_presence(const char *dest, const char *title_id, int is_ps4, const dumper_config_t *cfg)
{
    char work[512];
    if (!is_ps4 || !cfg->ps4_fpkg) return dump_presence(dest, title_id, is_ps4, cfg->split);
    fpkg_work_dir(dest, title_id, work, sizeof(work));
    /* An unfinished one first: with it a finished package is an older one. */
    if (dir_exists(work)) return DUMP_INCOMPLETE;
    return package_there(dest, title_id) ? DUMP_PRESENT : DUMP_ABSENT;
}

int fpkg_begun(const char *work)
{
    char p[600];
    state_path(work, p, sizeof(p));
    if (!file_exists(p)) return 0;
    part_path(work, p, sizeof(p));
    return file_exists(p);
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
                snprintf(what, sizeof(what), "%s, MB", line + at);
                step(what, (int)(done >> 20), (int)(of >> 20));
            } else if (!strncmp(line, "L ", 2)) {
                write_log(g_log_path, "Package: %s", line + 2);
            } else if (!strncmp(line, "ERR ", 4)) {
                snprintf(err, err_size, "%s", line + 4);
                more = 0;
            } else if (sscanf(line, "OK %llu %n", &done, &at) >= 1 && at) {
                write_log(g_log_path, "Package: %llu MB, %s", done >> 20, line + at);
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

int fpkg_begin(const char *work, const char *app_dir, const char *dump, const char *patch_dir, const char *patch,
               gpudec_step_t step, char *err, size_t err_size)
{
    char part[600], state[600], image[2][400];
    snprintf(image[0], sizeof(image[0]), SANDBOX_PATH "/%s-nest/pfs_image.dat", app_dir);
    snprintf(image[1], sizeof(image[1]), SANDBOX_PATH "/%s-nest/pfs_image.dat", patch_dir);
    part_path(work, part, sizeof(part));
    state_path(work, state, sizeof(state));
    const char *args[] = { "begin", part, state, image[0], dump, image[1], patch };
    return run(args, patch_dir[0] ? 7 : 5, step, NULL, 0, err, err_size);
}

int fpkg_finish(const char *work, const char *dest, const char *dump, const char *patch,
                gpudec_step_t step, char *out, size_t out_size, char *err, size_t err_size)
{
    char part[600], state[600];
    part_path(work, part, sizeof(part));
    state_path(work, state, sizeof(state));
    const char *args[] = { "finish", part, state, dest, dump, patch };
    return run(args, patch[0] ? 6 : 5, step, out, out_size, err, err_size);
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
