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
#include <pthread.h>
#include <stdint.h>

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
size_t folder_files = 0;
size_t files_copied = 0;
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

static uint64_t be_get(const unsigned char *p, int bytes)
{
    uint64_t v = 0;
    while (bytes--) v = v << 8 | *p++;
    return v;
}

/* The trophy sets an npbind.dat names, at most `max`. Returns how many, 0 when
   it has none or is damaged.
   A header of 0x80 bytes (record size at 0x10, record count at 0x18), then the
   records, each a run of fields: tag, length (16 bit, big endian), value. Tag
   0x10 is the NPWR id, tag 0x11 the set's number as text. The number is not
   the record's place: a game can have one set, number 1. */
int read_npbind_sets(const char *npbind_path, struct npbind_set *sets, int max)
{
    unsigned char head[0x80], rec[0x400];
    int found = 0;
    FILE *fp = fopen(npbind_path, "rb");
    if (!fp) return 0;

    if (fread(head, 1, sizeof(head), fp) == sizeof(head) && be_get(head, 4) == 0xD294A018u) {
        const uint64_t size = be_get(head + 0x10, 8), count = be_get(head + 0x18, 8);
        for (uint64_t i = 0; size >= 4 && size <= sizeof(rec) && i < count && found < max; i++) {
            char id[16] = {0};
            int number = -1;
            if (fread(rec, 1, size, fp) != size) break;
            for (size_t at = 0; at + 4 <= size; ) {
                const unsigned tag = (unsigned)be_get(rec + at, 2);
                const size_t   len = (size_t)be_get(rec + at + 2, 2);
                const unsigned char *v = rec + at + 4;
                if (!tag || len > size - at - 4) break;
                if (tag == 0x10 && len == 12 && !memcmp(v, "NPWR", 4)) {
                    size_t k = 4;
                    while (k < 12 && (isdigit(v[k]) || v[k] == '_')) k++;
                    if (k == 12) memcpy(id, v, 12);     /* it goes into a path */
                } else if (tag == 0x11 && len && isdigit(v[0])) {
                    number = v[0] - '0';
                    if (len > 1 && isdigit(v[1])) number = number * 10 + v[1] - '0';
                }
                at += 4 + len;
            }
            if (!id[0] || number < 0) continue;
            memcpy(sets[found].id, id, sizeof(id));
            sets[found++].number = number;
        }
    }
    fclose(fp);
    return found;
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

        __atomic_fetch_add(&total_bytes_copied, n, __ATOMIC_RELAXED);
        copied += n;
    }
    return 0;
}

int copy_stalled = 0;
int (*copy_target_gone)(const char *path) = NULL;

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

/* Two blocks take turns: while one is written and hashed the next is read. */
typedef struct {
    struct aiocb cb[2][2];      /* [block][0 read, 1 write] */
    uint8_t      pending[2][2];
    void        *buf[2];
} copy_state_t;

static int copy_start(copy_state_t *c, int slot, int writing, int fd, off_t off, size_t n)
{
    struct aiocb *cb = &c->cb[slot][writing];
    memset(cb, 0, sizeof(*cb));
    cb->aio_fildes = fd;
    cb->aio_buf    = c->buf[slot];
    cb->aio_nbytes = n;
    cb->aio_offset = off;
    if ((writing ? aio_write(cb) : aio_read(cb)) < 0) return -1;
    c->pending[slot][writing] = 1;
    return 0;
}

/* 0 when all n bytes went through. A transfer that is given up on stays
   pending: its buffer is the system's from then on. */
static int copy_finish(copy_state_t *c, int slot, int writing, size_t n)
{
    struct aiocb *cb = &c->cb[slot][writing];
    if (aio_wait_bounded(cb)) return -1;
    c->pending[slot][writing] = 0;
    ssize_t r = aio_return(cb);
    if (r < 0) return -1;
    /* a full or failing drive can take part of a block; a short read has no errno */
    if ((size_t)r != n) { errno = writing ? EIO : 0; return -1; }
    return 0;
}

static size_t copy_block(size_t left) { return left < BUF_SIZE ? left : BUF_SIZE; }

int fs_copy_range(int src, off_t src_off, int dst, size_t size, SHA256_CTX *sum)
{
    size_t copied = 0;
    int ret = -1, slot = 0, err, kept = 0;
    const size_t room = copy_block(size);
    copy_state_t *c;

    if (!size) return 0;
    if (!(c = calloc(1, sizeof(*c)))) return -1;
    if (!(c->buf[0] = malloc(room))) goto done;
    if (size > room && !(c->buf[1] = malloc(room))) goto done;

    if (copy_start(c, 0, 0, src, src_off, room)) goto done;
    while (copied < size) {
        const size_t n = copy_block(size - copied);
        const size_t next = copy_block(size - copied - n);

        if (abort_requested()) { errno = ECANCELED; goto done; }
        if (copy_finish(c, slot, 0, n)) goto done;
        if (copy_start(c, slot, 1, dst, (off_t)copied, n)) goto done;
        if (next && copy_start(c, !slot, 0, src, src_off + (off_t)(copied + n), next)) goto done;
        if (sum) sha256_update(sum, c->buf[slot], n);
        if (copy_finish(c, slot, 1, n)) goto done;

        copied += n;
        __atomic_fetch_add(&total_bytes_copied, n, __ATOMIC_RELAXED);
        slot = !slot;
    }
    ret = 0;

done:
    err = errno;
    /* what is still under way has to end before its buffer and files go */
    for (int i = 0; i < 4; i++) {
        int s = i / 2, w = i % 2;
        if (!c->pending[s][w]) continue;
        if (!copy_stalled && aio_wait_bounded(&c->cb[s][w]) == 0) aio_return(&c->cb[s][w]);
        else kept = 1;
    }
    if (!kept) {
        free(c->buf[0]);
        free(c->buf[1]);
        free(c);
    }
    errno = err;
    return ret;
}

#define SMALL_FILE 0x100000

/* update UI string */
static void show_current(const char *path)
{
    static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mtx);
    strncpy(current_copied, path, sizeof(current_copied)-1);
    current_copied[sizeof(current_copied)-1] = '\0';
    pthread_mutex_unlock(&mtx);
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

    show_current(src);

    if (st.st_size < SMALL_FILE) {
        ret = fs_ncopy(src_fd, dst_fd, st.st_size, sum);
    } else {
        ret = fs_copy_range(src_fd, 0, dst_fd, st.st_size, sum);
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

void copy_failed(const char *src, long long size, int err)
{
    __atomic_fetch_add(&copy_failed_count, 1, __ATOMIC_RELAXED);
    write_log(g_log_path, "Copy FAILED: %s (%lld bytes, errno %d%s)", src, size, err, err ? "" : ": short read");
}

int copy_file_track(const char *src, const char *dst)
{
    if (copy_start_time == 0) copy_start_time = time(NULL);
    errno = 0;      /* a short read sets none, and an old one misleads */
    int ret = fs_copy_file(src, dst);
    if (ret != 0 && !abort_requested()) {
        int err = errno;
        struct stat st;
        long long size = stat(src, &st) == 0 ? (long long)st.st_size : -1;
        copy_failed(src, size, err);
    }
    __atomic_fetch_add(&files_copied, 1, __ATOMIC_RELAXED);
    return ret;
}

/* Small files cost the time it takes to open, create and close them, not the
   time their bytes take. So several are under way at once, each read and
   written in one piece, while the folder walk goes on. */
#define SMALL_THREADS 8
#define SMALL_QUEUE   64

typedef struct { char src[1024], dst[1024]; size_t size; mode_t mode; } small_file_t;

typedef struct small_pool small_pool_t;
typedef struct {
    small_pool_t *pool;
    pthread_t     tid;
    int           busy;
    small_file_t  file;
    uint8_t      *buf;
} small_worker_t;

struct small_pool {
    pthread_mutex_t mtx;
    pthread_cond_t  work, moved;
    small_file_t    queue[SMALL_QUEUE];
    int             head, count, busy, closing, threads;
    unsigned        finished;               /* changes with every file that is over */
    uint64_t        bytes, read_ns, write_ns;
    time_t          started;
    small_worker_t  worker[SMALL_THREADS];
};

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void copy_small(small_worker_t *w)
{
    const small_file_t *f = &w->file;
    size_t got = 0, put = 0;
    int err = 0;

    show_current(f->src);
    const uint64_t t0 = now_ns();
    int fd = open(f->src, O_RDONLY);
    if (fd < 0) err = errno;
    while (fd >= 0 && got < f->size) {
        ssize_t n = read(fd, w->buf + got, f->size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) err = errno;
        if (n <= 0) break;
        got += (size_t)n;
    }
    if (fd >= 0) close(fd);
    int ok = fd >= 0 && got == f->size;

    const uint64_t t1 = now_ns();
    if (ok) {
        fd = open(f->dst, O_WRONLY | O_CREAT | O_TRUNC, f->mode | 0600);
        if (fd < 0) { err = errno; ok = 0; }
        while (ok && put < got) {
            ssize_t n = write(fd, w->buf + put, got - put);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { err = n < 0 ? errno : EIO; ok = 0; break; }
            put += (size_t)n;
        }
        if (fd >= 0 && close(fd) != 0 && ok) { err = errno; ok = 0; }
    }
    const uint64_t t2 = now_ns();

    if (ok) {
        selflist_note(f->dst, w->buf, got);
        sums_add_buffer(f->dst, w->buf, got);
    } else {
        sums_fail(f->dst);
        copy_failed(f->src, (long long)f->size, err);
    }
    __atomic_fetch_add(&total_bytes_copied, put, __ATOMIC_RELAXED);
    __atomic_fetch_add(&files_copied, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&w->pool->bytes, put, __ATOMIC_RELAXED);
    __atomic_fetch_add(&w->pool->read_ns, t1 - t0, __ATOMIC_RELAXED);
    __atomic_fetch_add(&w->pool->write_ns, t2 - t1, __ATOMIC_RELAXED);
}

static void *small_thread(void *arg)
{
    small_worker_t *w = arg;
    small_pool_t *p = w->pool;

    pthread_mutex_lock(&p->mtx);
    for (;;) {
        while (!p->count && !p->closing) pthread_cond_wait(&p->work, &p->mtx);
        if (abort_requested() || copy_stalled) p->count = 0;
        if (!p->count) {
            if (p->closing) break;
            pthread_cond_broadcast(&p->moved);
            continue;
        }
        w->file = p->queue[p->head];
        p->head = (p->head + 1) % SMALL_QUEUE;
        p->count--;
        p->busy++;
        w->busy = 1;
        pthread_cond_broadcast(&p->moved);
        pthread_mutex_unlock(&p->mtx);

        copy_small(w);

        pthread_mutex_lock(&p->mtx);
        w->busy = 0;
        p->busy--;
        p->finished++;
        pthread_cond_broadcast(&p->moved);
    }
    pthread_mutex_unlock(&p->mtx);
    return NULL;
}

/* Waits, with the lock held, until at most this many files are queued and in
   work. Like aio_wait_bounded it gives up when none of them gets anywhere. */
static int small_wait(small_pool_t *p, int queued, int busy)
{
    unsigned seen = p->finished;
    int idle = 0;
    while (p->count > queued || p->busy > busy) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec++;
        int rc = pthread_cond_timedwait(&p->moved, &p->mtx, &until);
        if (p->finished != seen) { seen = p->finished; idle = 0; }
        else if (rc == ETIMEDOUT) idle++;
        if (idle < (abort_requested() ? 30 : STALL_SECONDS)) continue;

        copy_stalled = 1;
        for (int i = 0; i < p->threads; i++) {
            if (!p->worker[i].busy) continue;
            show_current(p->worker[i].file.src);
            sums_fail(p->worker[i].file.dst);
            write_log(g_log_path, "No answer while copying %s", p->worker[i].file.src);
        }
        return -1;
    }
    return 0;
}

static small_pool_t *small_start(void)
{
    small_pool_t *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    pthread_mutex_init(&p->mtx, NULL);
    pthread_cond_init(&p->work, NULL);
    pthread_cond_init(&p->moved, NULL);
    p->started = time(NULL);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    for (int i = 0; i < SMALL_THREADS; i++) {
        small_worker_t *w = &p->worker[p->threads];
        w->pool = p;
        if (!(w->buf = malloc(SMALL_FILE))) break;
        if (pthread_create(&w->tid, &attr, small_thread, w) != 0) { free(w->buf); break; }
        p->threads++;
    }
    pthread_attr_destroy(&attr);
    if (!p->threads) { free(p); return NULL; }
    return p;
}

static void small_add(small_pool_t *p, const char *src, const char *dst, const struct stat *st)
{
    pthread_mutex_lock(&p->mtx);
    if (small_wait(p, SMALL_QUEUE - 1, SMALL_THREADS) == 0) {
        small_file_t *f = &p->queue[(p->head + p->count) % SMALL_QUEUE];
        snprintf(f->src, sizeof(f->src), "%s", src);
        snprintf(f->dst, sizeof(f->dst), "%s", dst);
        f->size = (size_t)st->st_size;
        f->mode = st->st_mode & 07777;
        p->count++;
        pthread_cond_signal(&p->work);
    }
    pthread_mutex_unlock(&p->mtx);
}

/* Returns when every file handed over is on the drive. */
static void small_finish(small_pool_t *p)
{
    pthread_mutex_lock(&p->mtx);
    int stalled = copy_stalled || small_wait(p, 0, 0) != 0;
    p->closing = 1;
    pthread_cond_broadcast(&p->work);
    pthread_mutex_unlock(&p->mtx);

    if (stalled) {      /* a thread may never come back: all of it stays theirs */
        for (int i = 0; i < p->threads; i++) pthread_detach(p->worker[i].tid);
        return;
    }
    for (int i = 0; i < p->threads; i++) {
        pthread_join(p->worker[i].tid, NULL);
        free(p->worker[i].buf);
    }
    if (p->finished >= 100)
        write_log(g_log_path, "Small files: %u with %.1f MB, folder done in %lld s; per file %.1f ms to read, %.1f ms to write, %d at once",
                  p->finished, (double)p->bytes / 1048576.0, (long long)(time(NULL) - p->started),
                  (double)p->read_ns / 1e6 / p->finished, (double)p->write_ns / 1e6 / p->finished, p->threads);
    pthread_cond_destroy(&p->work);
    pthread_cond_destroy(&p->moved);
    pthread_mutex_destroy(&p->mtx);
    free(p);
}

static void copy_tree(const char *src, const char *dst, small_pool_t *pool);

void copy_dir_recursive_tracked(const char *src, const char *dst)
{
    if (copy_start_time == 0) copy_start_time = time(NULL);
    small_pool_t *pool = small_start();     /* without one, file by file */
    copy_tree(src, dst, pool);
    if (pool) small_finish(pool);
}

copy_loose_t *copy_loose = NULL;

static int loose_file(const char *path)
{
    unsigned char h[4] = {0};
    if (strstr(path, "/sce_sys/")) return 1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 1;       /* the copy says what is wrong with it */
    const ssize_t n = read(fd, h, sizeof(h));
    close(fd);
    return n < 0 || is_self_magic(h, (size_t)n);
}

static void copy_tree(const char *src, const char *dst, small_pool_t *pool)
{
    DIR *d = opendir(src);
    if (!d) {
        if (errno != ENOENT) {      /* not every title has every folder */
            __atomic_fetch_add(&copy_failed_count, 1, __ATOMIC_RELAXED);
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
        if (copy_target_gone && (copy_target_gone(dst) || copy_target_gone(src))) {
            /* every file still to come would fail the same way */
            if (!copy_failed_count++) sums_fail(dst);
            write_log(g_log_path, "Copy FAILED: the rest of %s, the network share is gone", src);
            break;
        }
        if (!strcmp(dp->d_name, ".") || !strcmp(dp->d_name, "..")) continue;

        snprintf(src_path, sizeof(src_path), "%s/%s", src, dp->d_name);
        snprintf(dst_path, sizeof(dst_path), "%s/%s", dst, dp->d_name);
        if (playgo_skip(src_path)) {
            write_log(g_log_path, "Not installed on this console, left out: %s", src_path);
            if (copy_loose && copy_loose->skipped)
                fprintf(copy_loose->skipped, "%s\n", src_path + strlen(copy_loose->root) + 1);
            sums_skip(dst_path);
            continue;
        }

        if (stat(src_path, &st) == 0)
        {
            if (S_ISDIR(st.st_mode))
                copy_tree(src_path, dst_path, pool);
            else if (copy_loose && S_ISREG(st.st_mode) && !loose_file(src_path))
                continue;
            else if (S_ISREG(st.st_mode) && pool && st.st_size < SMALL_FILE)
                small_add(pool, src_path, dst_path, &st);
            else if (S_ISREG(st.st_mode))
                copy_file_track(src_path, dst_path);
        } else {
            __atomic_fetch_add(&copy_failed_count, 1, __ATOMIC_RELAXED);
            write_log(g_log_path, "Copy FAILED: %s (errno %d)", src_path, errno);
            sums_fail(dst_path);
        }
    }
    closedir(d);
}

void size_walker(const char *path, size_t *acc)
{
    size_t files = 0;
    tree_walker(path, acc, &files);
}

/* Seconds the copy still needs, -1 when that cannot be said. A file counts
   as some bytes more than it has, for the time opening and creating it takes:
   by bytes alone, a folder of tiny files makes hours look like days. */
#define FILE_COST 0x100000
long long copy_eta(uint64_t total)
{
    const uint64_t bytes = total_bytes_copied;
    const double elapsed = copy_start_time ? difftime(time(NULL), copy_start_time) : 0;
    double done = (double)bytes, left = total > bytes ? (double)(total - bytes) : 0;
    if (folder_files) {
        const size_t n = files_copied < folder_files ? files_copied : folder_files;
        done += (double)n * FILE_COST;
        left += (double)(folder_files - n) * FILE_COST;
    }
    return elapsed > 0 && done > 0 ? (long long)(elapsed * left / done) : -1;
}

void tree_walker(const char *path, size_t *acc, size_t *files)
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
            if (S_ISDIR(st.st_mode)) tree_walker(sub, acc, files);
            else if (S_ISREG(st.st_mode)) { *acc += (size_t)st.st_size; ++*files; }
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

        long long eta = copy_eta(folder_size_current);
        double est_sec = eta > 0 ? (double)eta : 0;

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