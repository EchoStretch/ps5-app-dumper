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
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdarg.h>
#include <time.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/aio.h>
#include <errno.h>

#include "playgo_skip.h"
#include "selflist.h"
#include "sha256.h"
#include "sums.h"
#include "utils.h"
#include "webhb.h"

size_t folder_size_current = 0;
size_t total_bytes_copied = 0;
char current_copied[256] = {0};
int progress_thread_run = 1;
time_t copy_start_time = 0;
pthread_t progress_thread = 0;


/* ------------------------------------------------------------------ */
/*  Cooperative abort                                                  */
/* ------------------------------------------------------------------ */

static volatile int g_abort_requested = 0;

int g_split_mode = 3;  // default: split both
char g_folder_suffix[48] = "";
int g_ps4_backport_level = 0;
int g_ps5_backport_level = 0;

void request_abort(void) { g_abort_requested = 1; }
void clear_abort(void)   { g_abort_requested = 0; }
int  abort_requested(void) { return g_abort_requested; }

const char* detect_fs_type(const char *mountpoint) {
    char cmd[256], line[256];
    snprintf(cmd, sizeof(cmd), "mount | grep \"%s \"", mountpoint);
    FILE *fp = popen(cmd, "r");
    if (!fp) return "unknown";

    if (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "exfat")) { pclose(fp); return "exFAT"; }
        if (strstr(line, "vfat"))  { pclose(fp); return "FAT32"; }
        if (strstr(line, "ntfs"))  { pclose(fp); return "NTFS"; }
    }
    pclose(fp);
    return "unknown";
}

void debug_list_usbs(void) {
    FILE *fp = popen("mount | grep usb", "r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        printf_notification("Mounted USB: %s", line);
    }
    pclose(fp);
}

int read_decrypter_config(void) {
    if (get_app_data_path()[0] == '\0') return 1;

    char config_path[256];
    snprintf(config_path, sizeof(config_path), "%s/config.ini", get_app_data_path());

    FILE *f = fopen(config_path, "r");
    if (!f) return 1;

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "enable_decrypter", 9) == 0) {
            p += 9;
            while (*p == ' ' || *p == '\t' || *p == '=') p++;
            if (*p == '0') { fclose(f); return 0; }
            if (*p == '1') { fclose(f); return 1; }
        }
    }
    fclose(f);
    return 1;
}

int read_logging_config(void) {
    if (get_app_data_path()[0] == '\0') return 1;

    char config_path[256];
    snprintf(config_path, sizeof(config_path), "%s/config.ini", get_app_data_path());

    FILE *f = fopen(config_path, "r");
    if (!f) return 1;

    char line[128];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "enable_logging", 14) == 0) {
            p += 14;
            while (*p == ' ' || *p == '\t' || *p == '=') p++;
            if (*p == '0') { g_enable_logging = 0; found = 1; }
            else if (*p == '1') { g_enable_logging = 1; found = 1; }
        }
    }
    fclose(f);
    return found ? g_enable_logging : 1;
}

int read_backport_config(void)
{
    if (get_app_data_path()[0] == '\0') return 1; 

    char cfg_path[512];
    snprintf(cfg_path, sizeof(cfg_path), "%s/config.ini", get_app_data_path());

    FILE *f = fopen(cfg_path, "r");
    if (!f) return 1;

    char line[256];
    int  value = 1;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "enable_backport", 15) == 0) {
            p += 15;
            while (*p == ' ' || *p == '\t' || *p == '=') p++;
            if (*p == '0') value = 0;
            else if (*p == '1') value = 1;
        }
    }
    fclose(f);
    return value;
}

int read_elf2fself_config(void)
{
    if (get_app_data_path()[0] == '\0') return 1;

    char config_path[256];
    snprintf(config_path, sizeof(config_path), "%s/config.ini", get_app_data_path());

    FILE *f = fopen(config_path, "r");
    if (!f) return 1;

    char line[128];
    int value = 1;  // default: enabled
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "enable_elf2fself", 16) == 0) {
            p += 16;
            while (*p == ' ' || *p == '\t' || *p == '=') p++;
            if (*p == '0') value = 0;
            else if (*p == '1') value = 1;
        }
    }
    fclose(f);
    return value;  // 1 = enable, 0 = disable
}

int read_split_config(void)
{
    if (get_app_data_path()[0] == '\0') return 3;

    char config_path[256];
    snprintf(config_path, sizeof(config_path), "%s/config.ini", get_app_data_path());

    FILE *f = fopen(config_path, "r");
    if (!f) return 3;

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "split", 5) == 0) {
            p += 5;
            while (*p == ' ' || *p == '\t' || *p == '=') p++;
            int val = atoi(p);
            if (val >= 0 && val <= 3) {
                fclose(f);
                return val;
            }
        }
    }
    fclose(f);
    return 3;
}

int read_npwr_id(const char *npbind_path, char *npwr_out, size_t out_size)
{
    if (!npbind_path || !npwr_out || out_size == 0) return -1;

    FILE *fp = fopen(npbind_path, "rb");
    if (!fp) return -1;

    unsigned char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf), fp);
    fclose(fp);

    if (n < 9) return -1;

    for (size_t i = 0; i <= n - 9; i++)
    {
        if (buf[i] == 'N' && buf[i+1] == 'P' && buf[i+2] == 'W' && buf[i+3] == 'R')
        {
            size_t j;
            for (j = 0; j < out_size - 1 && i + j < n; j++)
            {
                if (isprint(buf[i+j]))
                    npwr_out[j] = buf[i+j];
                else
                    break;
            }
            npwr_out[j] = '\0';
            return 0;
        }
    }

    return -1;
}

#define BUF_SIZE 0x800000

typedef struct async_result {
    int64_t ret;
    uint32_t state;
} async_result_t;

typedef struct async_request {
    off_t   off;
    size_t  len;
    void   *buf;
    async_result_t *res;
    int     fd;
} async_request_t;

static int fs_nread(int fd, void *buf, size_t n)
{
    ssize_t r = read(fd, buf, n);
    if (r < 0) return -1;
    if ((size_t)r != n) { errno = EIO; return -1; }
    return 0;
}

static int fs_nwrite(int fd, const void *buf, size_t n)
{
    ssize_t r = write(fd, buf, n);
    if (r < 0) return -1;
    if ((size_t)r != n) { errno = EIO; return -1; }
    return 0;
}

static int fs_ncopy(int fd_in, int fd_out, size_t size, SHA256_CTX *sum)
{
    char buf[0x4000];
    size_t copied = 0;

    while (copied < size) {
        if (abort_requested()) { errno = ECANCELED; return -1; }

        size_t n = size - copied;
        if (n > sizeof(buf)) n = sizeof(buf);

        if (fs_nread(fd_in, buf, n)) return -1;
        if (fs_nwrite(fd_out, buf, n)) return -1;
        if (sum) sha256_update(sum, (uint8_t *)buf, n);

        total_bytes_copied += n;
        copied += n;
    }
    return 0;
}

int copy_stalled = 0;

/* Waits for one transfer, but not for ever: a file whose data the console does
   not have can leave a read pending for good. 0 when it is over, -1 when it is
   given up - the system may still write to its buffer then. */
#define STALL_SECONDS 120
static int aio_wait_bounded(struct aiocb *cb)
{
  const struct aiocb *list[1] = { cb };
  const struct timespec second = { .tv_sec = 1 };
  for(int i=0; i<STALL_SECONDS; i++) {
    if(aio_error(cb) != EINPROGRESS) return 0;
    /* a stop waits a little for what is under way, not for all of it */
    if(abort_requested() && i >= 15) break;
    aio_suspend(list, 1, &second);
  }
  if(aio_error(cb) != EINPROGRESS) return 0;
  if(aio_cancel(cb->aio_fildes, cb) == AIO_CANCELED) aio_return(cb);
  else copy_stalled = 1;
  errno = ETIMEDOUT;
  return -1;
}

typedef struct { struct aiocb r, w; } copy_cb_t;

static int fs_ncopy_large(int src, int dst, size_t size, SHA256_CTX *sum)
{
  size_t copied = 0;
  copy_cb_t *cb = calloc(1, sizeof(*cb));
  void *buf = malloc(BUF_SIZE);
  int ret = -1;

  if(!buf || !cb) goto done;

  while(copied < size) {
    size_t n = size - copied < BUF_SIZE ? size - copied : BUF_SIZE;
    if(abort_requested()) { errno = ECANCELED; goto done; }

    memset(&cb->r, 0, sizeof(cb->r));
    cb->r.aio_fildes = src;
    cb->r.aio_buf    = buf;
    cb->r.aio_nbytes = n;
    cb->r.aio_offset = (off_t)copied;
    if(aio_read(&cb->r) < 0) goto done;
    if(aio_wait_bounded(&cb->r)) return -1;    /* buf and cb stay the system's */
    ssize_t got = aio_return(&cb->r);
    if(got < 0) goto done;
    if((size_t)got != n) { errno = 0; goto done; }

    memset(&cb->w, 0, sizeof(cb->w));
    cb->w.aio_fildes = dst;
    cb->w.aio_buf    = buf;
    cb->w.aio_nbytes = n;
    cb->w.aio_offset = (off_t)copied;
    if(aio_write(&cb->w) < 0) goto done;
    if(sum) sha256_update(sum, buf, n);     /* while the drive is busy */
    if(aio_wait_bounded(&cb->w)) return -1;
    ssize_t put = aio_return(&cb->w);
    if(put < 0) goto done;
    if((size_t)put != n) { errno = EIO; goto done; }    /* a full or failing drive can take part of a block */

    copied += n;
    total_bytes_copied += n;
  }
  ret = 0;

done:;
  int err = errno;
  free(buf);
  free(cb);
  errno = err;
  return ret;
}

int fs_copy_file(const char *src, const char *dst)
{
    struct stat st;
    int src_fd = -1, dst_fd = -1;
    int ret = -1;
    SHA256_CTX ctx, *sum = sums_on() ? &ctx : NULL;
    unsigned char first[4];
    ssize_t got = 0;

    if (stat(src, &st) != 0 || !S_ISREG(st.st_mode))
        goto cleanup;

    src_fd = open(src, O_RDONLY);
    if (src_fd < 0) goto cleanup;

    dst_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode | 0600);
    if (dst_fd < 0) goto cleanup;

    got = pread(src_fd, first, sizeof(first), 0);
    if (got > 0) selflist_note(dst, first, (size_t)got);
    if (sum) sha256_init(sum);

    /* update UI string */
    strncpy(current_copied, src, sizeof(current_copied)-1);
    current_copied[sizeof(current_copied)-1] = '\0';

    if (st.st_size < 0x100000) {
        ret = fs_ncopy(src_fd, dst_fd, st.st_size, sum);
    } else {
        ret = fs_ncopy_large(src_fd, dst_fd, st.st_size, sum);
    }

cleanup:
    if (copy_stalled && ret != 0) {
        /* closing a file with a transfer pending can hang as well */
        if (sum) sums_fail(dst);
        return ret;
    }
    if (dst_fd >= 0 && close(dst_fd) != 0) ret = -1;
    if (src_fd >= 0) close(src_fd);
    if (sum && ret == 0) {
        uint8_t hash[32];
        sha256_final(sum, hash);
        sums_add(dst, hash, first, got > 0 ? (size_t)got : 0);
    } else if (sum) sums_fail(dst);
    return ret;
}

int copy_failed_count = 0;

int copy_file_track(const char *src, const char *dst)
{
    if (copy_start_time == 0) copy_start_time = time(NULL);
    size_t before = total_bytes_copied;
    errno = 0;      /* a short read sets none, and an old one misleads */
    int ret = fs_copy_file(src, dst);
    if (ret != 0 && !abort_requested()) {
        int err = errno;
        struct stat st;
        long long size = stat(src, &st) == 0 ? (long long)st.st_size : -1;
        copy_failed_count++;
        write_log(g_log_path, "Copy FAILED: %s (%lld of %lld bytes, errno %d%s)", src,
                  (long long)(total_bytes_copied - before), size, err, err ? "" : ": short read");
    }
    return ret;
}

void copy_dir_recursive_tracked(const char *src, const char *dst)
{
    DIR *d = opendir(src);
    if (!d) {
        if (errno != ENOENT) {      /* not every title has every folder */
            copy_failed_count++;
            write_log(g_log_path, "Copy FAILED: folder %s (errno %d)", src, errno);
            sums_fail(dst);
        }
        return;
    }

    mkdirs(dst);

    struct dirent *dp;
    struct stat st;
    char src_path[1024], dst_path[1024];

    while ((dp = readdir(d)) != NULL)
    {
        if (abort_requested() || copy_stalled) break;
        if (!strcmp(dp->d_name, ".") || !strcmp(dp->d_name, "..")) continue;

        snprintf(src_path, sizeof(src_path), "%s/%s", src, dp->d_name);
        snprintf(dst_path, sizeof(dst_path), "%s/%s", dst, dp->d_name);
        if (playgo_skip(src_path)) {
            write_log(g_log_path, "Not installed on this console, left out: %s", src_path);
            sums_skip(dst_path);
            continue;
        }

        if (stat(src_path, &st) == 0)
        {
            if (S_ISDIR(st.st_mode))
                copy_dir_recursive_tracked(src_path, dst_path);
            else if (S_ISREG(st.st_mode))
                copy_file_track(src_path, dst_path);
        } else {
            copy_failed_count++;
            write_log(g_log_path, "Copy FAILED: %s (errno %d)", src_path, errno);
            sums_fail(dst_path);
        }
    }
    closedir(d);
}

void size_walker(const char *path, size_t *acc)
{
    DIR *d = opendir(path);
    if (!d) return;

    struct dirent *dp;
    struct stat st;
    char sub[1024];

    while ((dp = readdir(d)) != NULL)
    {
        if (abort_requested()) break;
        if (!strcmp(dp->d_name, ".") || !strcmp(dp->d_name, "..")) continue;
        snprintf(sub, sizeof(sub), "%s/%s", path, dp->d_name);
        if (stat(sub, &st) == 0)
        {
            if (S_ISDIR(st.st_mode)) size_walker(sub, acc);
            else if (S_ISREG(st.st_mode)) *acc += (size_t)st.st_size;
        }
    }
    closedir(d);
}

void *progress_status_func(void *arg)
{
    while (progress_thread_run)
    {
        sleep(7);
        if (folder_size_current == 0 || copy_start_time == 0) continue;

        size_t remaining_bytes = folder_size_current > total_bytes_copied ? folder_size_current - total_bytes_copied : 0;

        double elapsed_sec = difftime(time(NULL), copy_start_time);
        double avg_speed_mb_s = elapsed_sec > 0 ? (double)total_bytes_copied / (1024.0*1024.0) / elapsed_sec : 0;

        double est_sec = avg_speed_mb_s > 0 ? (double)remaining_bytes / (1024.0*1024.0) / avg_speed_mb_s : 0;

        int pct = folder_size_current ? (int)((total_bytes_copied * 100) / folder_size_current) : 0;
        if (pct > 100) pct = 100;

        double copied_gb = (double)total_bytes_copied / (1024.0*1024.0*1024.0);
        double total_gb   = (double)folder_size_current / (1024.0*1024.0*1024.0);

        int est_h = (int)(est_sec / 3600);
        int est_m = (int)((est_sec - est_h*3600)/60);
        int est_s = (int)(est_sec - est_h*3600 - est_m*60);

        /* The toast goes to the screen only: the log line below says the
           same, and the web console would otherwise show every tick twice. */
        printf_notification_quiet(
            "Copying: %s\nProgress: %d%%\n%.2fGB of %.2fGB\nAverage speed: %.2f MB/s\nETA: %02d:%02d:%02d",
            current_copied, pct, copied_gb, total_gb, avg_speed_mb_s, est_h, est_m, est_s
        );

        /* write_log feeds the web console even with file logging off */
        write_log(g_log_path,
                  "Progress: %d%% Copied: %.2f/%.2f GB Remaining: %.2f GB "
                  "Average speed: %.2f MB/s ETA: %02d:%02d:%02d",
                  pct, copied_gb, total_gb, (double)remaining_bytes/(1024.0*1024.0*1024.0),
                  avg_speed_mb_s, est_h, est_m, est_s);
    }
    return NULL;
}