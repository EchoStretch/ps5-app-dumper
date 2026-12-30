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
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <sys/mman.h>
#include <sys/elf64.h>

#include "spelling.h"
#include "utils.h"
#include "decrypt.h"
#include "ps4_backport.h"
#include "ps4_parts.h"
#include "ps5_backport.h"
#include "elf2fself.h"
#include "selfpager.h"

/*=====================================================================
 *  Global progress
 *====================================================================*/
int g_total_files  = 0;
int g_current_file = 0;

/*=====================================================================
 *  Forward declarations (updated with is_ps4 parameter)
 *====================================================================*/
static int count_files_recursive(const char *dir_path);
static int process_file(const char *input_path, const char *output_path,
                        const char *root_dst, int do_elf2fself, int do_backport, int is_ps4);
static int decrypt_and_process_all(const char *input_dir, const char *output_dir,
                                   const char *root_dst, int do_elf2fself, int do_backport, int is_ps4);

/*=====================================================================
 *  Public entry point - NOW WITH is_ps4 parameter
 *====================================================================*/
int decrypt_all(const char *src_game, const char *dst_game,
                int do_elf2fself, int do_backport, int is_ps4)
{
    if (selfpager_blocked()) {
        write_log(g_log_path, "Decryption skipped: it crashes the console on firmware 14.00 and later. "
                              "The files were copied, the executables stay encrypted.");
        printf_notification("Decryption skipped: not safe on this firmware.\nExecutables stay encrypted.");
        return DECRYPT_ERROR_UNSUPPORTED_FW;
    }

    g_total_files = count_files_recursive(src_game);
    g_current_file = 0;

    int ret = decrypt_and_process_all(src_game, dst_game, dst_game,
                                      do_elf2fself, do_backport, is_ps4);

    /* === PS4 FULL BACKPORT (ONLY AFTER ALL FILES ARE DECRYPTED) === */
    if (ret == 0 && do_backport && is_ps4) {
        write_log(g_log_path, "Starting PS4 full backport on %s", dst_game);

        // 1. Backport all ELFs recursively
        ps4_backport_recursive(dst_game);

        // 2. Backport param.sfo
        char sfo_path[PATH_MAX];
        snprintf(sfo_path, sizeof(sfo_path), "%s/sce_sys/param.sfo", dst_game);

        if (access(sfo_path, F_OK) == 0) {
            ps4_backport_param_sfo(sfo_path);
        } else {
            write_log(g_log_path, "param.sfo not found at %s - skipping SDK backport in SFO", sfo_path);
        }
    }

    /* === PS5 FULL BACKPORT (ONLY AFTER ALL FILES ARE DECRYPTED) === */
    if (ret == 0 && do_backport && !is_ps4) {
        write_log(g_log_path, "Starting PS5 full backport on %s", dst_game);

        // 1. Backport all ELFs recursively (exactly like PS4)
        ps5_backport_recursive(dst_game);

        // 2. Backport param.json
        char json_path[PATH_MAX];
        snprintf(json_path, sizeof(json_path), "%s/sce_sys/param.json", dst_game);

        if (access(json_path, F_OK) == 0) {
            ps5_backport_param_json(json_path);
        } else {
            write_log(g_log_path, "param.json not found at %s - skipping PS5 param backport", json_path);
        }
    }

    return ret;
}

/*=====================================================================
 *  Count ELF files
 *====================================================================*/
static int count_files_recursive(const char *dir_path)
{
    int total = 0;
    DIR *dir = opendir(dir_path);
    if (!dir) return 0;

    struct dirent *ent;
    char full[PATH_MAX];

    while ((ent = readdir(dir)) != NULL) {
        if (abort_requested()) break;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;

        snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);

        if (ent->d_type == DT_DIR) {
            total += count_files_recursive(full);
        } else if (ent->d_type == DT_REG) {
            const char *ext = strrchr(ent->d_name, '.');
            if (ext && (!strcasecmp(ext, ".elf") || !strcasecmp(ext, ".self") ||
                        !strcasecmp(ext, ".prx") || !strcasecmp(ext, ".sprx") ||
                        !strcasecmp(ext, ".bin"))) {
                total++;
            }
        }
    }
    closedir(dir);
    return total;
}

/*=====================================================================
 *  Process ONE file: decrypt → copy → backport → fself
 *====================================================================*/
static int process_file(const char *input_path, const char *output_path,
                        const char *root_dst, int do_elf2fself, int do_backport, int is_ps4)
{
    /* --- 1. DECRYPT --- */
    int fd = open(input_path, O_RDONLY);
    if (fd < 0) return -1;

    uint64_t out_size = 0;
    char *out_data = NULL;
    int res = decrypt_self(fd, &out_data, &out_size);
    close(fd);
    if (res != 0) return res;

    /* Create output dir */
    char *slash = strrchr(output_path, '/');
    if (slash) {
        char dir[PATH_MAX];
        size_t len = slash - output_path;
        memcpy(dir, output_path, len);
        dir[len] = '\0';
        mkdirs(dir);
    }

    int out_fd = open(output_path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        munmap(out_data, out_size);
        return -1;
    }
    write(out_fd, out_data, out_size);
    munmap(out_data, out_size);
    close(out_fd);

    /* --- 2. COPY TO decrypted/ (for ELF/PRX + always for param.sfo) --- */
    int copy_to_decrypted = (do_elf2fself || do_backport || strstr(output_path, "param.sfo") != NULL);

    if (copy_to_decrypted) {
        const char *rel = output_path + strlen(root_dst);
        if (*rel == '/') rel++;

        char dest_path[PATH_MAX];
        snprintf(dest_path, sizeof(dest_path), "%s/decrypted/%s", root_dst, rel);

        char *last = strrchr(dest_path, '/');
        if (last) {
            *last = '\0';
            mkdirs(dest_path);
            *last = '/';
        }

        int src = open(output_path, O_RDONLY);
        int dst = open(dest_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (src >= 0 && dst >= 0) {
            char buf[8192];
            ssize_t n;
            while ((n = read(src, buf, sizeof(buf))) > 0)
                write(dst, buf, n);
            fsync(dst);
            close(dst);
        }
        if (src >= 0) close(src);
        if (dst >= 0) close(dst);

        if (strstr(output_path, "param.sfo")) {
            write_log(g_log_path, "Copied param.sfo to decrypted folder");
        }
    }

    /* --- 4. FSELF --- */
    if (do_elf2fself) {
        char tmp[PATH_MAX];
        snprintf(tmp, sizeof(tmp), "%s.tmp", output_path);
        if (rename(output_path, tmp) == 0) {
            if (elf2fself(tmp, output_path) == 0) {
                unlink(tmp);
            } else {
                rename(tmp, output_path);
            }
        }
    }

    return 0;
}

/*=====================================================================
 *  Walk and process each file in order
 *====================================================================*/
static int decrypt_and_process_all(const char *input_dir, const char *output_dir,
                                   const char *root_dst, int do_elf2fself, int do_backport, int is_ps4)
{
    DIR *dir = opendir(input_dir);
    if (!dir) return -1;

    struct dirent *ent;
    char in_path[PATH_MAX];
    char out_path[PATH_MAX];

    while ((ent = readdir(dir)) != NULL) {
        if (abort_requested()) break;
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;

        snprintf(in_path, sizeof(in_path), "%s/%s", input_dir, name);
        snprintf(out_path, sizeof(out_path), "%s/%s", output_dir, name);

        if (ent->d_type == DT_DIR) {
            /* Skip union folders */
            if (ent->d_namlen == sizeof("PPSA00000-app0-patch0-union") - 1 &&
                strncmp(input_dir, "/mnt/sandbox/pfsmnt", 19) == 0 &&
                strncmp(name + 9, "-app0-patch0-union", 18) == 0) {
                continue;
            }
            decrypt_and_process_all(in_path, out_path, root_dst, do_elf2fself, do_backport, is_ps4);
            continue;
        }

        if (ent->d_type != DT_REG) continue;

        const char *ext = strrchr(name, '.');
        if (!ext) continue;
        if (strcasecmp(ext, ".elf") && strcasecmp(ext, ".self") &&
            strcasecmp(ext, ".prx") && strcasecmp(ext, ".sprx") &&
            strcasecmp(ext, ".bin")) continue;

        spelling_fix(out_path);     /* over the encrypted one, not next to it */
        /* left out of the dump: it is not on the console, and opening it could hang */
        if (is_ps4 && ps4_parts_has_holes(in_path) && !file_exists(out_path)) continue;

        /* PROGRESS */
        char msg[512];
        g_current_file++;
        snprintf(msg, sizeof(msg), "Decrypting %d/%d: %s", g_current_file, g_total_files, name);
        printf_notification(msg);

        /* PROCESS FULLY */
        write_log(g_log_path, "Decrypt %d/%d: %s", g_current_file, g_total_files, in_path);
        int res = process_file(in_path, out_path, root_dst, do_elf2fself, do_backport, is_ps4);
        write_log(g_log_path, "Decrypt %d/%d: result %d%s", g_current_file, g_total_files, res,
                  res == DECRYPT_ERROR_INPUT_NOT_SELF ? " (not a SELF, left as copied)" : "");
    }

    closedir(dir);
    return 0;
}