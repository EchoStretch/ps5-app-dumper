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
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

#include "ps5_dumper.h"
#include "ps5_pkg.h"
#include "utils.h"

#include "gpudec.h"
#include "playgo_skip.h"

uint64_t dump_room;

extern int decrypt_all(const char *src_game, const char *dst_game,
                       int do_elf2fself, int do_backport, int is_ps4);
/* ps4_pkg.h shares its include guard and struct names with ps5_pkg.h */
extern int isfpkg_ps4(const char *pkgfn);
extern int unpkg_ps4(const char *pkgfn, const char *tidpath);


/* What the package keeps encrypted of sce_sys (nptitle.dat, npbind.dat) is here
   as it should be, so this goes over what came out of the package. */
void ps5_copy_appmeta(const char *title_id, const char *dst_game, const char *logpath)
{
    static const char *const from[] = { "/user/appmeta/%s", "/system_data/priv/appmeta/%s" };
    copy_loose_t *const loose = copy_loose;
    char src[512], dst[1100];
    snprintf(dst, sizeof(dst), "%s/sce_sys", dst_game);
    mkdirs(dst);
    copy_loose = NULL;      /* that would leave these out, they are not in a sce_sys */
    for (int i = 0; i < 2; i++) {
        snprintf(src, sizeof(src), from[i], title_id);
        if (dir_exists(src)) {
            write_log(logpath, "Copying appmeta (flat): %s -> %s", src, dst);
            copy_dir_recursive_tracked(src, dst);
        } else {
            write_log(logpath, "Appmeta not found: %s", src);
        }
    }
    copy_loose = loose;
}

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

    char sce_sys[1100];
    snprintf(sce_sys, sizeof(sce_sys), "%s/sce_sys", dst_game);
    int left_out = playgo_skip_load(ppsa_short, sce_sys, src_game);
    if (left_out > 0)
        write_log(logpath, "%d files are of chunks this console never installed, they are left out", left_out);
    else if (left_out < 0) {
        write_log(g_log_path, "Parts of %s were never installed, and it cannot be told which files those are", ppsa_short);
        if (gpudec_available() || copy_loose) return DUMP_PARTS_UNKNOWN;
    }

    /* ------------------- 2. RESET PROGRESS GLOBALS ------------------- */
    progress_thread_run = 0;
    if (progress_thread) {
        pthread_join(progress_thread, NULL);
        progress_thread = 0;
    }
    folder_size_current = 0;
    total_bytes_copied = 0;
    folder_files = files_copied = 0;
    copy_start_time = 0;
    current_copied[0] = '\0';

    /* ------------------- 3. CALCULATE TOTAL SIZE ------------------- */
    size_t files = 0;
    tree_walker(src_game, &folder_size_current, &files);
    const size_t skipped = (size_t)playgo_skip_count();
    folder_files = files > skipped ? files - skipped : 0;
    write_log(logpath, "%zu files, %.1f GB", folder_files, folder_size_current / 1073741824.0);
    if (folder_size_current > playgo_skip_bytes()) folder_size_current -= playgo_skip_bytes();
    if (dump_room && !copy_loose && folder_size_current > dump_room) return DUMP_NO_ROOM;
    if (folder_size_current == 0) {
        write_log(logpath, "Warning: No files found in %s", src_game);
        return -1;
    }

    /* ------------------- 4. START PROGRESS THREAD ------------------- */
    if (copy_loose) folder_size_current = 0;        /* a part of it that nobody measured */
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
    if (!copy_loose) printf_notification("Main app copy complete.");

    /* ------------------- 7. COPY APPMETA (user & system) ------------------- */
    ps5_copy_appmeta(ppsa_short, dst_game, logpath);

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
    /* with the GPU method the job does it, after the DLC: the game has to be closed for it */
    if (do_decrypt && !gpudec_available()) {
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
    /* the caller goes on with the decryption, and says when it is over */
    const int more = copy_loose || (do_decrypt && gpudec_available());
    write_log(logpath, "=== %s (FLAT): %s ===", more ? "Files copied" : "Dump complete", dst_game);
    if (copy_loose) printf_notification("Not finished yet: %s\nThe package is made next.\nKeep the game open.", app_folder);
    else if (more) printf_notification("Files copied: %s\nDecrypting is next.\nKeep the game open.", app_folder);
    else printf_notification("Dump complete: %s", app_folder);

    return 0;
}

/* The mounted DLC's sce_sys holds little more than pfs-version.dat; param.json
   and the rest come out of the installed ac.pkg, the icon out of appmeta. */
void dump_dlc_metadata(const char *title_id, const char *dlc_name, const char *dst)
{
    /* the label between _00- and -ac is what the content is called */
    const char *label = strstr(dlc_name, "_00-");
    label = label ? label + 4 : dlc_name;
    const int label_len = (int)strlen(label) - 3;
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
    /* A DLC whose content id carries the title id of another edition of the
       game is installed under that id, not under the game's. */
    char owner[16] = "";
    const char *dash = strchr(dlc_name, '-'), *under = dash ? strstr(dash, "_00-") : NULL;
    if (under && under - dash - 1 == 9) snprintf(owner, sizeof(owner), "%.9s", dash + 1);
    for (int i = 0; owner[0] && strcmp(owner, title_id) && pkg_paths[i] && !found; i++) {
        snprintf(pkg, sizeof(pkg), pkg_paths[i], owner, label_len, label);
        if ((found = file_exists(pkg))) title_id = owner;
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

    dump_dlc_metadata(title_id, name, dst);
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
