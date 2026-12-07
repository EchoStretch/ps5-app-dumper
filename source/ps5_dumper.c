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

#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>

#include "ps5_dumper.h"
#include "ps5_pkg.h"
#include "utils.h"
#include "eboot_only.h"
#include "selfpager.h"

extern int decrypt_all(const char *src_game, const char *dst_game,
                       int do_elf2fself, int do_backport, int is_ps4);
/* ps4_pkg.h shares its include guard and struct names with ps5_pkg.h */
extern int isfpkg_ps4(const char *pkgfn);
extern int unpkg_ps4(const char *pkgfn, const char *tidpath);


/* --------------------------------------------------------------------- */
/*  dump_ps5_ppsa_app() – main entry point                               */
/* --------------------------------------------------------------------- */
int dump_ps5_ppsa_app(
    const char *sandbox,          /* e.g. "/mnt/sandbox/pfsmnt"                */
    const char *app_folder,       /* e.g. "PPSA12345-app0"                     */
    const char *usb_path,         /* e.g. "/mnt/usb0"                          */
    int do_decrypt,
    int do_elf2fself,
    int do_backport)
{
    /* ------------------- 1. LOG & PATH SETUP ------------------- */
    char logpath[512];
    snprintf(logpath, sizeof(logpath), "%s/log.txt", usb_path);
    write_log(logpath, "=== dump_ps5_ppsa_app (FLAT) started === App: %s", app_folder);

    char src_game[1024], dst_game[1024];
    snprintf(src_game, sizeof(src_game), "%s/%s", sandbox, app_folder);
    snprintf(dst_game, sizeof(dst_game), "%s/%s%s", usb_path, app_folder, g_folder_suffix);

    mkdirs(dst_game);  // void return

    /* Extract PPSA Short ID once at top */
    char ppsa_short[32] = {0};
    const char *dash = strchr(app_folder, '-');
    if (dash) {
        size_t n = dash - app_folder;
        if (n >= sizeof(ppsa_short)) n = sizeof(ppsa_short) - 1;
        memcpy(ppsa_short, app_folder, n);
        ppsa_short[n] = '\0';
    } else {
        strncpy(ppsa_short, app_folder, sizeof(ppsa_short) - 1);
    }

    /* Package search priority (checks disc app_sc.pkg first) */
    char src_pkg[1024] = {0};
    const char *pkg_paths[] = {
        //"/mnt/disc/app/%s/app_sc.pkg",      /* 1st: Check for app_sc.pkg on disc */
        //"/mnt/disc/app/%s/app.pkg",         /* 2nd: Check for app.pkg on disc */
        "/user/app/%s/app.pkg",             /* 3rd: Internal storage */
        "/mnt/ext1/user/app/%s/app.pkg",    /* 4th: External storage 1 */
        "/mnt/ext0/user/app/%s/app.pkg",    /* 5th: External storage 0 */
        NULL
    };

    for (int i = 0; pkg_paths[i]; ++i) {
        snprintf(src_pkg, sizeof(src_pkg), pkg_paths[i], ppsa_short);
        if (file_exists(src_pkg)) {
            write_log(logpath, "Found package file: %s", src_pkg);
            printf_notification("Extracting package...");
            unpkg_ps5(src_pkg, dst_game);
            break;
        }
    }

    /* ------------------- 2. RESET PROGRESS GLOBALS ------------------- */
    progress_thread_run = 0;
    if (progress_thread) {
        pthread_join(progress_thread, NULL);
        progress_thread = 0;
    }
    folder_size_current = 0;
    total_bytes_copied = 0;
    copy_start_time = 0;
    current_copied[0] = '\0';

    /* ------------------- 3. CALCULATE TOTAL SIZE ------------------- */
    size_walker(src_game, &folder_size_current);
    if (folder_size_current == 0) {
        write_log(logpath, "Warning: No files found in %s", src_game);
        return -1;
    }

    /* ------------------- 4. START PROGRESS THREAD ------------------- */
    copy_start_time = time(NULL);
    strncpy(current_copied, app_folder, sizeof(current_copied) - 1);
    current_copied[sizeof(current_copied) - 1] = '\0';

    progress_thread_run = 1;
    if (pthread_create(&progress_thread, NULL, progress_status_func, NULL) != 0) {
        write_log(logpath, "ERROR: pthread_create(progress) failed");
        progress_thread_run = 0;
    }

    /* ------------------- 5. COPY MAIN APP ------------------- */
    write_log(logpath, "Copying main app: %s -> %s", src_game, dst_game);
    copy_dir_recursive_tracked(src_game, dst_game);

    /* ------------------- 6. STOP PROGRESS THREAD ------------------- */
    progress_thread_run = 0;
    if (progress_thread) {
        pthread_join(progress_thread, NULL);
        progress_thread = 0;
    }

    write_log(logpath, "Main app copy complete.");
    printf_notification("Main app copy complete.");

    /* ------------------- 7. COPY APPMETA (user & system) ------------------- */
    char src_user_meta[512], src_sys_meta[512], dst_flat[512];
    snprintf(src_user_meta, sizeof(src_user_meta), "/user/appmeta/%s", ppsa_short);
    snprintf(src_sys_meta, sizeof(src_sys_meta), "/system_data/priv/appmeta/%s", ppsa_short);
    snprintf(dst_flat,      sizeof(dst_flat),      "%s/sce_sys", dst_game);

    mkdirs(dst_flat);  // Ensure sce_sys exists

    if (dir_exists(src_user_meta)) {
        write_log(logpath, "Copying user appmeta (flat): %s -> %s", src_user_meta, dst_flat);
        copy_dir_recursive_tracked(src_user_meta, dst_flat);
    } else {
        write_log(logpath, "User appmeta not found: %s", src_user_meta);
    }

    if (dir_exists(src_sys_meta)) {
        write_log(logpath, "Copying system appmeta (flat): %s -> %s", src_sys_meta, dst_flat);
        copy_dir_recursive_tracked(src_sys_meta, dst_flat);
    } else {
        write_log(logpath, "System appmeta not found: %s", src_sys_meta);
    }

    /* ------------------- 8. ENSURE sce_sys SUBDIRS ------------------- */
    char trophy_dir[512], uds_dir[512];
    snprintf(trophy_dir, sizeof(trophy_dir), "%s/sce_sys/trophy2", dst_game);
    snprintf(uds_dir,    sizeof(uds_dir),    "%s/sce_sys/uds",     dst_game);
    mkdirs(trophy_dir);
    mkdirs(uds_dir);

    /* ------------------- 9. TROPHY & UDS (via npbind.dat) ------------------- */
    char npbind_src1[512], npbind_src2[512];
    snprintf(npbind_src1, sizeof(npbind_src1),
             "/system_data/priv/appmeta/%s/trophy2/npbind.dat", ppsa_short);
    snprintf(npbind_src2, sizeof(npbind_src2),
             "/system_data/priv/appmeta/%s/uds/npbind.dat", ppsa_short);

    const char *npbind_path = NULL;
    if (file_exists(npbind_src1)) npbind_path = npbind_src1;
    else if (file_exists(npbind_src2)) npbind_path = npbind_src2;

    if (npbind_path) {
        char npwr_id[32] = {0};
        if (read_npwr_id(npbind_path, npwr_id, sizeof(npwr_id)) == 0 && npwr_id[0]) {
            write_log(logpath, "NPWR ID extracted: %s", npwr_id);

            /* ---- Trophy ---- */
            char src_t[512], dst_t[512];
            snprintf(src_t, sizeof(src_t), "/user/trophy2/nobackup/conf/%s/TROPHY.UCP", npwr_id);
            snprintf(dst_t, sizeof(dst_t), "%s/sce_sys/trophy2/trophy00.ucp", dst_game);

            if (file_exists(src_t)) {
                write_log(logpath, "Copying trophy: %s -> %s", src_t, dst_t);
                copy_file_track(src_t, dst_t);
            } else {
                write_log(logpath, "Trophy file not found: %s", src_t);
            }

            /* ---- UDS ---- */
            char src_u[512], dst_u[512];
            snprintf(src_u, sizeof(src_u), "/user/np_uds/nobackup/conf/%s/uds.ucp", npwr_id);
            snprintf(dst_u, sizeof(dst_u), "%s/sce_sys/uds/uds00.ucp", dst_game);

            if (file_exists(src_u)) {
                write_log(logpath, "Copying UDS: %s -> %s", src_u, dst_u);
                copy_file_track(src_u, dst_u);
            } else {
                write_log(logpath, "UDS file not found: %s", src_u);
            }
        } else {
            write_log(logpath, "Failed to read NPWR ID from %s", npbind_path);
        }
    } else {
        write_log(logpath, "npbind.dat not found in either location.");
    }

    /* ------------------- 10. OPTIONAL DECRYPTION ------------------- */
    if (do_decrypt) {
        write_log(logpath, "Starting decryption (elf2fself=%d, backport=%d)...", do_elf2fself, do_backport);
        printf_notification("Decrypting...");
        int dec_err = decrypt_all(src_game, dst_game, do_elf2fself, do_backport, 0);
        if (dec_err == 0) {
            write_log(logpath, "Decryption completed successfully.");
            printf_notification("Decryption complete.");
        } else {
            write_log(logpath, "Decryption failed with code %d", dec_err);
            printf_notification("Decryption failed (%d)", dec_err);
        }
    }

    /* ------------------- 11. FINALIZE ------------------- */
    write_log(logpath, "=== Dump complete (FLAT): %s ===", dst_game);
    printf_notification("Dump complete: %s", app_folder);

    return 0;
}

static int eboot_source_path(const char *sandbox, const char *app_folder,
                             char *out, size_t out_size)
{
    if (!sandbox || !*sandbox || !app_folder || !*app_folder ||
        strchr(app_folder, '/') || strstr(app_folder, "..") || !out || out_size == 0)
        return -1;
    int n = snprintf(out, out_size, "%s/%s/eboot.bin", sandbox, app_folder);
    return n < 0 || (size_t)n >= out_size ? -1 : 0;
}

int ps5_eboot_source_size(const char *sandbox, const char *app_folder, uint64_t *size)
{
    if (!size) return -1;
    char src[1024];
    struct stat st;
    if (eboot_source_path(sandbox, app_folder, src, sizeof(src)) != 0 ||
        stat(src, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return -1;
    *size = (uint64_t)st.st_size;
    return 0;
}

static int copy_eboot_plain(const char *src, const char *dst, void *ctx)
{
    (void)ctx;
    if (abort_requested()) return -1;
    return copy_file_track(src, dst);
}

static int decrypt_eboot_self(const char *src, const char *dst, void *ctx)
{
    (void)ctx;
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;

    char *elf = NULL;
    uint64_t elf_size = 0;
    int rc = decrypt_self(in, &elf, &elf_size);
    close(in);
    if (rc != 0) return rc;
    if (!elf || elf_size == 0 || elf_size > SIZE_MAX) {
        if (elf && elf_size) munmap(elf, (size_t)elf_size);
        return -1;
    }

    int out = open(dst, O_WRONLY | O_TRUNC);
    if (out < 0) {
        munmap(elf, (size_t)elf_size);
        return -1;
    }

    uint64_t left = elf_size;
    char *p = elf;
    while (left && !abort_requested()) {
        size_t chunk = left > (1u << 20) ? (1u << 20) : (size_t)left;
        ssize_t written = write(out, p, chunk);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { rc = -1; break; }
        p += written;
        left -= (uint64_t)written;
    }
    if (left != 0 || fsync(out) != 0) rc = -1;
    if (close(out) != 0) rc = -1;
    munmap(elf, (size_t)elf_size);
    if (rc != 0) unlink(dst);
    else total_bytes_copied = (size_t)elf_size;
    return rc;
}

int dump_ps5_ppsa_eboot_file(const char *sandbox, const char *app_folder, const char *dst_path)
{
    char src[1024];
    uint64_t source_size = 0;
    if (!dst_path || !*dst_path ||
        eboot_source_path(sandbox, app_folder, src, sizeof(src)) != 0 ||
        ps5_eboot_source_size(sandbox, app_folder, &source_size) != 0 ||
        source_size > SIZE_MAX)
        return -1;

    folder_size_current = (size_t)source_size;
    total_bytes_copied = 0;
    copy_start_time = time(NULL);
    snprintf(current_copied, sizeof(current_copied), "eboot.bin");
    write_log(g_log_path, "EBOOT-only: processing %s -> %s", src, dst_path);

    int rc = eboot_only_dump_file(src, dst_path, copy_eboot_plain, decrypt_eboot_self, NULL);
    if (rc != 0) {
        write_log(g_log_path, "EBOOT-only: failed with code %d", rc);
        return rc;
    }

    struct stat st;
    if (stat(dst_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return -1;
    total_bytes_copied = (size_t)st.st_size;
    write_log(g_log_path, "EBOOT-only: published %s (%llu bytes)", dst_path,
              (unsigned long long)st.st_size);
    return 0;
}

/* The mounted DLC's sce_sys holds little more than pfs-version.dat; param.json
   and the rest come out of the installed ac.pkg, the icon out of appmeta. */
static void dump_dlc_metadata(const char *title_id, int label_len, const char *label, const char *dst)
{
    static const char *pkg_paths[] = {
        "/user/addcont/%s/%.*s/ac.pkg",
        "/mnt/ext1/user/addcont/%s/%.*s/ac.pkg",
        "/mnt/ext0/user/addcont/%s/%.*s/ac.pkg",
        NULL
    };
    char pkg[512];
    int found = 0;
    for (int i = 0; pkg_paths[i] && !found; i++) {
        snprintf(pkg, sizeof(pkg), pkg_paths[i], title_id, label_len, label);
        found = file_exists(pkg);
    }
    if (!found) {
        write_log(g_log_path, "DLC: no ac.pkg for %s/%.*s", title_id, label_len, label);
    } else if (isfpkg_ps4(pkg) == 0) {
        write_log(g_log_path, "DLC: extracting %s", pkg);
        unpkg_ps4(pkg, dst);
    } else {
        write_log(g_log_path, "DLC: extracting %s", pkg);
        unpkg_ps5(pkg, dst);
    }

    char meta[512], sce_sys[1100];
    snprintf(meta, sizeof(meta), "/user/appmeta/addcont/%s/%.*s", title_id, label_len, label);
    snprintf(sce_sys, sizeof(sce_sys), "%s/sce_sys", dst);
    if (dir_exists(meta)) {
        mkdirs(sce_sys);
        write_log(g_log_path, "DLC: copying appmeta %s -> %s", meta, sce_sys);
        copy_dir_recursive_tracked(meta, sce_sys);
    }
}

int dump_dlc_folder(const char *sandbox, const char *name, const char *title_id, const char *dest)
{
    char src[1024], dst[1024];
    snprintf(src, sizeof(src), "%s/%s", sandbox, name);
    snprintf(dst, sizeof(dst), "%s/%s", dest, name);

    write_log(g_log_path, "DLC: copying %s -> %s", src, dst);
    printf_notification("Dumping DLC: %s", name);
    mkdirs(dst);
    size_t before = total_bytes_copied;
    copy_dir_recursive_tracked(src, dst);
    if (abort_requested()) return -1;
    unsigned long long bytes = (unsigned long long)(total_bytes_copied - before);

    /* the label between _00- and -ac is what the content is called */
    const char *label = strstr(name, "_00-");
    label = label ? label + 4 : name;
    int label_len = (int)strlen(label) - 3;

    dump_dlc_metadata(title_id, label_len, label, dst);
    if (abort_requested()) return -1;
    char info[1100];
    snprintf(info, sizeof(info), "%s/%s.dump-info.json", dest, name);
    FILE *f = fopen(info, "w");
    if (f) {
        fprintf(f, "{\n  \"tool\": \"ps5-app-dumper\",\n  \"kind\": \"dlc\",\n  \"titleId\": \"%s\",\n"
                   "  \"title\": \"%.*s\",\n  \"folder\": \"%s\",\n  \"state\": \"done\",\n  \"bytes\": %llu,\n"
                   "  \"finished\": %lld\n}\n",
                title_id, label_len, label, name, bytes, (long long)time(NULL));
        fclose(f);
    }
    write_log(g_log_path, "DLC: done %s", name);
    return 0;
}
