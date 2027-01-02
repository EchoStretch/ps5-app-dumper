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

#include "spelling.h"
#include "gpudec.h"
#include "pfs.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <pthread.h>
#include <dirent.h>

#include "ps4_dumper.h"
#include "ps4_parts.h"
#include "ps4_pkg.h"
#include "ps5_dumper.h"
#include "utils.h"

extern int decrypt_all(const char *src_game, const char *dst_game,
                       int do_elf2fself, int do_backport, int is_ps4);

/* ----------------------------------------------------------------- */
/*  Progress callback for unpfs() – updates utils.c globals          */
/* ----------------------------------------------------------------- */
static void pfs_progress(uint64_t copied, uint64_t total, const char *current_file)
{
    total_bytes_copied = copied;
    folder_size_current = total;
    if (current_file) {
        strncpy(current_copied, current_file, sizeof(current_copied) - 1);
        current_copied[sizeof(current_copied) - 1] = '\0';
    }
}

/* ----------------------------------------------------------------- */
/*  Helper: extract title ID from folder name                        */
/* ----------------------------------------------------------------- */
static void extract_title_from_folder(const char *folder, char *out_title, size_t out_size)
{
    if (!folder || !out_title || out_size == 0) return;
    size_t i = 0;
    while (folder[i] && folder[i] != '-' && i + 1 < out_size) {
        out_title[i] = folder[i];
        i++;
    }
    out_title[i] = '\0';
}

/* ----------------------------------------------------------------- */
/*  Helper: check if path contains '/'                               */
/* ----------------------------------------------------------------- */
static int is_path_like(const char *s)
{
    return s && strchr(s, '/') != NULL;
}

/* ----------------------------------------------------------------- */
/*  Helper: copy meta files                                          */
/* ----------------------------------------------------------------- */
static void copy_meta_file(const char *tmpl, const char *title_id,
                           const char *dst_base, const char *logpath)
{
    char src[1024], dst[1024];
    snprintf(src, sizeof(src), tmpl, title_id);
    const char *fname = strrchr(tmpl, '/');
    fname = fname ? fname + 1 : tmpl;
    snprintf(dst, sizeof(dst), "%s/sce_sys/%s", dst_base, fname);

    if (!file_exists(src)) {        /* titles on USB extended storage have theirs elsewhere */
        char ext[256];
        snprintf(ext, sizeof(ext), "external/%s", title_id);
        snprintf(src, sizeof(src), tmpl, ext);
        if (!file_exists(src)) snprintf(src, sizeof(src), tmpl, title_id);
    }

    /* A game without trophies has no npbind.dat. Copying it anyway would put it
       on the checksum list as FAILED, and such a dump cannot be resumed. Where the
       package did have one, that is encrypted, and the clear copy is missing. */
    if (!file_exists(src) && !file_exists(dst)) {
        write_log(logpath, "Info: this title has no %s", fname);
        return;
    }

    if (fs_copy_file(src, dst) == 0) {
        write_log(logpath, "Copied meta: %s", dst);
    } else {
        write_log(logpath, "Warning: Failed to copy %s", src);
    }
}

/* ----------------------------------------------------------------- */
/*  Helper: does a file start with the given bytes                   */
/* ----------------------------------------------------------------- */
static int file_starts_with(const char *path, const char *magic, size_t len)
{
    char buf[16];
    if (len > sizeof(buf)) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(buf, 1, len, f);
    fclose(f);
    return n == len && memcmp(buf, magic, len) == 0;
}

/* ----------------------------------------------------------------- */
/*  Helper: copy a tree, keeping any file already at the destination */
/* ----------------------------------------------------------------- */
static void copy_tree_missing(const char *src_dir, const char *dst_dir, const char *logpath)
{
    DIR *d = opendir(src_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char src[1024], dst[1024];
        snprintf(src, sizeof(src), "%s/%s", src_dir, e->d_name);
        snprintf(dst, sizeof(dst), "%s/%s", dst_dir, e->d_name);
        struct stat st;
        if (stat(src, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            copy_tree_missing(src, dst, logpath);
            continue;
        }
        if (file_exists(dst)) continue;
        mkdirs(dst_dir);
        if (fs_copy_file(src, dst) == 0)
            write_log(logpath, "Copied appmeta: %s", dst);
        else
            write_log(logpath, "Warning: Failed to copy %s", src);
    }
    closedir(d);
}

/* ----------------------------------------------------------------- */
/*  Disc installs: restore the metadata a package needs              */
/*                                                                   */
/*  A disc title's app PFS carries the disc param.sfo -- an SCECDF   */
/*  container with a disc-form table (APP00_CONTENT_ID, DISC_NUMBER, */
/*  its own SYSTEM_VER) -- and no icons. The digital param.sfo and   */
/*  the rest of the metadata exist only outside the PFS, in the      */
/*  console's appmeta folders:                                       */
/*    /system_data/priv/appmeta/<id>/param.sfo                       */
/*    /user/appmeta/<id>/  icons, pic0/pic1, snd0, keymap_rp, ...    */
/*  The digital param.sfo cannot be rebuilt from the disc one: the   */
/*  two differ in values as well as key names, SYSTEM_VER included.  */
/*  /user/appmeta is copied whole, since what it holds varies by     */
/*  title; files already in the dump are never overwritten, except   */
/*  a disc param.sfo.                                                */
/* ----------------------------------------------------------------- */
static void restore_disc_metadata(const char *title_id, const char *dst_base, const char *logpath)
{
    char sfo[1024], src[1024], dst[1024];
    snprintf(sfo, sizeof(sfo), "%s/sce_sys/param.sfo", dst_base);

    if (file_starts_with(sfo, "SCECDF", 6)) {
        snprintf(src, sizeof(src), "/system_data/priv/appmeta/%s/param.sfo", title_id);
        if (file_starts_with(src, "\0PSF", 4) && fs_copy_file(src, sfo) == 0)
            write_log(logpath, "Disc param.sfo replaced with the digital one: %s", src);
        else
            write_log(logpath, "Warning: sce_sys/param.sfo is a disc param (SCECDF) and no digital copy was found at %s", src);
    }

    snprintf(src, sizeof(src), "/user/appmeta/%s", title_id);
    snprintf(dst, sizeof(dst), "%s/sce_sys", dst_base);
    copy_tree_missing(src, dst, logpath);
}

/* ----------------------------------------------------------------- */
/*  Extract PFS image with progress                                  */
/* ----------------------------------------------------------------- */
static int extract_pfs_image(const char *pfs_path, const char *dst_dir,
                             const char *type, const pfs_holes_t *holes, const char *logpath)
{
    if (!file_exists(pfs_path)) {
        write_log(logpath, "Info: No %s pfs_image.dat found: %s", type, pfs_path);
        return -1;
    }

    printf_notification("Extracting %s filesystem...", type);

    // Reset progress state
    folder_size_current = 0;
    total_bytes_copied = 0;
    copy_start_time = time(NULL);
    current_copied[0] = '\0';

    // Restart progress thread
    if (progress_thread) {
        progress_thread_run = 0;
        pthread_join(progress_thread, NULL);
        progress_thread = 0;
    }
    progress_thread_run = 1;
    if (pthread_create(&progress_thread, NULL, progress_status_func, NULL) != 0) {
        progress_thread = 0;
    }

    if (unpfs_partial(pfs_path, dst_dir, pfs_progress, holes) != 0) {
        write_log(logpath, "ERROR: unpfs failed for %s: %s", type, pfs_path);
        progress_thread_run = 0;
        if (progress_thread) pthread_join(progress_thread, NULL);
        progress_thread = 0;
        return -1;
    }

    // Stop progress thread
    progress_thread_run = 0;
    if (progress_thread) {
        pthread_join(progress_thread, NULL);
        progress_thread = 0;
    }

    write_log(logpath, "Successfully extracted %s PFS: %s", type, pfs_path);
    return 0;
}

/* ----------------------------------------------------------------- */
/*  Decrypt SELFs if requested                                       */
/* ----------------------------------------------------------------- */
static int decrypt_if_needed(const char *sandbox_root, const char *title_id,
                             const char *suffix, const char *dst_dir,
                             int do_decrypt, int do_elf2fself, int do_backport,
                             const char *logpath)
{
    /* with the GPU method the job does it, once everything is copied */
    if (!do_decrypt || gpudec_available()) return 0;
    /* no point in decrypting a dump the user just gave up on */
    if (abort_requested()) return 0;

    char src_dir[1024];
    snprintf(src_dir, sizeof(src_dir), "%s/%s-%s", sandbox_root, title_id, suffix);

    if (!dir_exists(src_dir)) {
        write_log(logpath, "Info: No sandbox dir to decrypt: %s", src_dir);
        return 0;
    }

    printf_notification("Decrypting %s SELFs...", suffix);
    if (decrypt_all(src_dir, dst_dir, do_elf2fself, do_backport, 1) != 0) {
        write_log(logpath, "ERROR: decrypt_all failed for %s", src_dir);
        return -1;
    }

    write_log(logpath, "Decrypted %s -> %s", src_dir, dst_dir);
    return 0;
}

/* ----------------------------------------------------------------- */
/*  Main dump function                                               */
/* ----------------------------------------------------------------- */
int ps4_trophies_locked = 0;

static int is_clear_trophy(const char *path)
{
    unsigned char m[4] = {0};
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    const size_t n = fread(m, 1, sizeof(m), f);
    fclose(f);
    return n == sizeof(m) && !memcmp(m, "\xdc\xa2\x4d\x00", sizeof(m));
}

int dump_ps4_cusa_app_real(
    const char *title_id_param,
    const char *app_folder,
    const char *patch_folder,
    const char *usb_path,
    int do_decrypt,
    int do_elf2fself,
    int do_backport
)
{
    char title_id[128] = {0};
    char sandbox_root[1024] = {0};
    const char *default_sandbox_root = "/mnt/sandbox/pfsmnt";

    if (is_path_like(title_id_param)) {
        strncpy(sandbox_root, title_id_param, sizeof(sandbox_root)-1);
        if (app_folder && app_folder[0]) {
            extract_title_from_folder(app_folder, title_id, sizeof(title_id));
        } else {
            write_log(g_log_path, "ERROR: app_folder required when passing sandbox path");
            printf_notification("ERROR: app_folder required");
            return -1;
        }
    } else {
        strncpy(title_id, title_id_param ? title_id_param : "", sizeof(title_id)-1);
        strncpy(sandbox_root, default_sandbox_root, sizeof(sandbox_root)-1);
    }

    const char *usb_base = usb_path ? usb_path : "/mnt/usb0";

    char logpath[512];
    snprintf(logpath, sizeof(logpath), "%s/log.txt", usb_base);
    write_log(logpath, "Starting dump for %s (split=%d) [sandbox=%s]", title_id, g_split_mode, sandbox_root);

    char base_path[1024] = {0};
    char dst_app[1024]   = {0};
    char dst_pat[1024]   = {0};

    snprintf(base_path, sizeof(base_path), "%s/%s", usb_base, title_id);

    if (g_split_mode == 0) {
        snprintf(dst_app, sizeof(dst_app), "%s%s", base_path, g_folder_suffix);
        snprintf(dst_pat, sizeof(dst_pat), "%s%s", base_path, g_folder_suffix);
        mkdirs(dst_app);
    } else {
        if (g_split_mode & 1) {
            snprintf(dst_app, sizeof(dst_app), "%s-app0%s", base_path, g_folder_suffix);
            mkdirs(dst_app);
        }
        if (g_split_mode & 2) {
            snprintf(dst_pat, sizeof(dst_pat), "%s-patch0%s", base_path, g_folder_suffix);
            mkdirs(dst_pat);
        }
    }

    /* === APP BLOCK === */
    if ((!g_split_mode) || (g_split_mode & 1)) {
        char src_pkg[1024] = {0};
        int pkg_existed = 0;

        const char *pkg_paths[] = {
            "/user/app/%s/app.pkg",
            "/mnt/ext1/user/app/%s/app.pkg",
            "/mnt/ext0/user/app/%s/app.pkg",
            NULL
        };

        for (int i = 0; pkg_paths[i]; ++i) {
            snprintf(src_pkg, sizeof(src_pkg), pkg_paths[i], title_id);
            if (file_exists(src_pkg) && isfpkg_ps4(src_pkg) == 0) {
                printf_notification("Extracting app package...");
                unpkg_ps4(src_pkg, dst_app);
                pkg_existed = 1;
                break;
            }
        }

        char sce_sys[1024];
        snprintf(sce_sys, sizeof(sce_sys), "%s/sce_sys", dst_app);
        mkdirs(sce_sys);

        copy_meta_file("/system_data/priv/appmeta/%s/nptitle.dat", title_id, dst_app, logpath);
        copy_meta_file("/system_data/priv/appmeta/%s/npbind.dat",  title_id, dst_app, logpath);

        char pfs_path[1024];
        snprintf(pfs_path, sizeof(pfs_path), "%s/%s-app0-nest/pfs_image.dat", sandbox_root, title_id);
        if (file_exists(pfs_path)) {
            write_log(logpath, "Found app PFS (PKG: %s): %s", pkg_existed ? "YES" : "NO", pfs_path);
            extract_pfs_image(pfs_path, dst_app, "app", ps4_parts_holes(0), logpath);
            if (copy_stalled) return -1;
        } else {
            write_log(logpath, "No app PFS found: %s", pfs_path);
        }

        decrypt_if_needed(sandbox_root, title_id, "app0", dst_app,
                          do_decrypt, do_elf2fself, do_backport, logpath);

        /* Last, so neither the PFS extraction nor the decrypt pass can put the disc param back. */
        if (!abort_requested())
            restore_disc_metadata(title_id, dst_app, logpath);
    }

    /* === PATCH BLOCK === */
    if (!g_split_mode) spelling_begin(dst_pat);     /* the update goes over the game */
    if ((!g_split_mode) || (g_split_mode & 2)) {
        char src_pkg[1024] = {0};
        int pkg_existed = 0;

        const char *pkg_paths[] = {
            "/user/patch/%s/patch.pkg",
            "/mnt/ext1/user/patch/%s/patch.pkg",
            "/mnt/ext0/user/patch/%s/patch.pkg",
            NULL
        };

        for (int i = 0; pkg_paths[i]; ++i) {
            snprintf(src_pkg, sizeof(src_pkg), pkg_paths[i], title_id);
            if (file_exists(src_pkg) && isfpkg_ps4(src_pkg) == 0) {
                printf_notification("Extracting patch package...");
                unpkg_ps4(src_pkg, dst_pat);
                pkg_existed = 1;
                break;
            }
        }

        char sce_sys[1024];
        snprintf(sce_sys, sizeof(sce_sys), "%s/sce_sys", dst_pat);
        mkdirs(sce_sys);

        copy_meta_file("/system_data/priv/appmeta/%s/nptitle.dat", title_id, dst_pat, logpath);
        copy_meta_file("/system_data/priv/appmeta/%s/npbind.dat",  title_id, dst_pat, logpath);

        char pfs_path[1024];
        snprintf(pfs_path, sizeof(pfs_path), "%s/%s-patch0-nest/pfs_image.dat", sandbox_root, title_id);
        if (file_exists(pfs_path)) {
            write_log(logpath, "Found patch PFS (PKG: %s): %s", pkg_existed ? "YES" : "NO", pfs_path);
            extract_pfs_image(pfs_path, dst_pat, "patch", ps4_parts_holes(1), logpath);
            if (copy_stalled) { spelling_end(); return -1; }
        } else {
            write_log(logpath, "No patch PFS found: %s", pfs_path);
        }

        decrypt_if_needed(sandbox_root, title_id, "patch0", dst_pat,
                          do_decrypt, do_elf2fself, do_backport, logpath);
    }

    spelling_end();

    /* === Trophy Copy === */
    /* The package holds these encrypted; the console keeps a clear copy of each
       set it has registered. */
    const char *npbind_path = NULL;
    char npbind_local[1024];

    snprintf(npbind_local, sizeof(npbind_local), "%s/sce_sys/npbind.dat", dst_app);
    if (file_exists(npbind_local)) npbind_path = npbind_local;
    else if ((g_split_mode & 2) && dst_pat[0]) {
        snprintf(npbind_local, sizeof(npbind_local), "%s/sce_sys/npbind.dat", dst_pat);
        if (file_exists(npbind_local)) npbind_path = npbind_local;
    }

    ps4_trophies_locked = 0;
    struct npbind_set sets[32];
    int n_sets = npbind_path ? read_npbind_sets(npbind_path, sets, 32) : 0;
    if (npbind_path && !n_sets && read_npwr_id(npbind_path, sets[0].id, sizeof(sets[0].id)) == 0 && sets[0].id[0]) {
        sets[0].number = 0;
        n_sets = 1;
    }

    for (int i = 0; i < n_sets; i++) {
        char src_t[512];
        snprintf(src_t, sizeof(src_t), "/user/trophy/conf/%s/TROPHY.TRP", sets[i].id);
        write_log(logpath, "NPWR ID: %s (trophy%02d)", sets[i].id, sets[i].number);

        if (!file_exists(src_t)) {
            char in_app[1200], in_pat[1200];
            snprintf(in_app, sizeof(in_app), "%s/sce_sys/trophy/trophy%02d.trp", dst_app, sets[i].number);
            snprintf(in_pat, sizeof(in_pat), "%s/sce_sys/trophy/trophy%02d.trp", dst_pat, sets[i].number);
            /* a fake-signed package holds them in the clear */
            if ((dst_app[0] && is_clear_trophy(in_app)) || (dst_pat[0] && is_clear_trophy(in_pat))) continue;
            write_log(logpath, "WARNING: %s is not registered on this console, so trophy%02d.trp "
                      "stays encrypted. Start the game once, then dump it again.", sets[i].id, sets[i].number);
            ps4_trophies_locked++;
            continue;
        }
        const char *dst[2] = { dst_app, dst_pat };
        for (int d = 0; d < 2; d++) {
            if (!dst[d][0] || (d && !strcmp(dst_app, dst_pat))) continue;
            char dst_dir[1100], dst_file[1200];
            snprintf(dst_dir, sizeof(dst_dir), "%s/sce_sys/trophy", dst[d]);
            snprintf(dst_file, sizeof(dst_file), "%s/trophy%02d.trp", dst_dir, sets[i].number);
            mkdirs(dst_dir);
            if (copy_file_track(src_t, dst_file) == 0)
                write_log(logpath, "Copied trophy to %s: %s", d ? "PATCH" : "APP", dst_file);
            else
                write_log(logpath, "WARNING: could not copy %s to %s", src_t, dst_file);
        }
    }

    /* the caller goes on with a package or the decryption, and says when it is over */
    const int more = unpfs_loose || (do_decrypt && gpudec_available());
    write_log(logpath, "%s - split=%d", more ? "Files copied" : "Dump complete", g_split_mode);
    if (unpfs_loose) printf_notification("Not finished yet: %s\nThe package is made next.\nKeep the game open.", title_id);
    else if (more)   printf_notification("Files copied: %s\nDecrypting is next.\nKeep the game open.", title_id);
    else             printf_notification("Dump complete: %s", title_id);
    return 0;
}

/* ----------------------------------------------------------------- */
/*  Entry Points                                                     */
/* ----------------------------------------------------------------- */
int ps4_dumper_start(
    const char *title_id,
    const char *app_folder,
    const char *patch_folder,
    const char *usb_path,
    int do_decrypt,
    int do_elf2fself,
    int do_backport
)
{
    read_split_config();  // CRITICAL: Loads split=3 from config.ini
    return dump_ps4_cusa_app(title_id, app_folder, patch_folder, usb_path,
                             do_decrypt, do_elf2fself, do_backport);
}

int dump_ps4_cusa_app(
    const char *title_id,
    const char *app_folder,
    const char *patch_folder,
    const char *usb_path,
    int do_decrypt,
    int do_elf2fself,
    int do_backport
)
{
    /* The layout is the configured one: dump_job.c and dump_store.c look for
       the folders it names. Only a half the title does not have is left out. */
    int have = 0;
    if (app_folder && app_folder[0])   have |= 1;
    if (patch_folder && patch_folder[0]) have |= 2;

    int old_split = g_split_mode;
    if (old_split && !(old_split & have)) {
        write_log(g_log_path, "ERROR: split=%d asks for the %s alone, and %s has none",
                  old_split, old_split == 2 ? "update" : "game", app_folder ? app_folder : "this title");
        printf_notification("Nothing to dump:\nthis game has no %s installed.", old_split == 2 ? "update" : "base game");
        return -1;
    }
    g_split_mode = old_split & have;    /* 0, all in one folder, stays 0 */

    if (ps4_parts_load(app_folder, patch_folder, g_split_mode) != 0) {
        write_log(g_log_path, "Parts of %s were never installed, and it cannot be told which files those are", app_folder);
        if (gpudec_available()) {
            g_split_mode = old_split;
            return DUMP_PARTS_UNKNOWN;
        }
    }
    if (ps4_parts_left_out())
        write_log(g_log_path, "%d files are of chunks this console never installed, they are left out", ps4_parts_left_out());

    int ret = dump_ps4_cusa_app_real(title_id, app_folder, patch_folder, usb_path,
                                     do_decrypt, do_elf2fself, do_backport);

    g_split_mode = old_split;
    return ret;
}