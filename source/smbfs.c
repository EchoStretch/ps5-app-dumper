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

/* The file calls of this payload, for paths on an SMB share. See smbfs.h.

   Each share has a few connections, because libsmb2 lets only one thread at a
   time use one. A file stays on the connection it was opened on. When that is
   lost it is made anew and the file opened again: every read and write says
   where in the file it goes, so it can simply be repeated. */

#include <aio.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/stat.h>
#ifdef __linux__                /* the tests */
#include <sys/vfs.h>
#else
#include <sys/mount.h>
#endif

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

#include "smbfs.h"
#include "utils.h"
#include "webhb.h"

int     __real_open(const char *, int, ...);
int     __real_close(int);
ssize_t __real_read(int, void *, size_t);
ssize_t __real_write(int, const void *, size_t);
ssize_t __real_pread(int, void *, size_t, off_t);
ssize_t __real_pwrite(int, const void *, size_t, off_t);
off_t   __real_lseek(int, off_t, int);
int     __real_fstat(int, struct stat *);
int     __real_fsync(int);
int     __real_ftruncate(int, off_t);
int     __real_stat(const char *, struct stat *);
int     __real_lstat(const char *, struct stat *);
int     __real_statfs(const char *, struct statfs *);
int     __real_access(const char *, int);
int     __real_mkdir(const char *, mode_t);
int     __real_rmdir(const char *);
int     __real_unlink(const char *);
int     __real_rename(const char *, const char *);
DIR    *__real_opendir(const char *);
struct dirent *__real_readdir(DIR *);
int     __real_closedir(DIR *);
FILE   *__real_fopen(const char *, const char *);
int     __real_fclose(FILE *);
void   *__real_mmap(void *, size_t, int, int, int, off_t);
int     __real_munmap(void *, size_t);
int     __real_msync(void *, size_t, int);
int     __real_aio_read(struct aiocb *);
int     __real_aio_write(struct aiocb *);
int     __real_aio_error(const struct aiocb *);
ssize_t __real_aio_return(struct aiocb *);
int     __real_aio_suspend(const struct aiocb *const [], int, const struct timespec *);
int     __real_aio_cancel(int, struct aiocb *);
int     __real_target_scan(target_entry_t *, int);
int     __real_target_is_known(const char *);

#define CONNS         4         /* per share; the last one is the watcher's */
#define IO_CHUNK      (1u << 20)
#define ANSWER_SECS   20        /* one request */
#ifndef RETRY_SECS
#define RETRY_SECS    70        /* a lost connection, while a dump is running;
                                   below what the copy waits for a transfer */
#endif
#ifndef WATCH_SECS
#define WATCH_SECS    15
#endif
#ifndef M2_ROOT
#define M2_ROOT       "/mnt/ext1"
#endif
#define FD_BASE       0x50000000
#define FD_MAX        128
#define SMB_PATH_MAX  1024

typedef struct {
    pthread_mutex_t      mtx;
    struct smb2_context *ctx;
    unsigned             gen;   /* changes with every new connection */
    int                  files; /* open on it */
    char                 folder[128];   /* the share's, as of this connection */
} conn_t;

typedef struct {
    smb_share_cfg_t cfg;
    char            server[128], share[80], folder[128];
    _Atomic int     used;
    int             checked, online;
    _Atomic unsigned epoch;     /* changes with the settings */
    _Atomic int     lost;       /* fail at once until the watcher gets through */
    char            error[160];
    uint64_t        total, avail;
    conn_t          conn[CONNS];
} share_t;

typedef struct {
    int             used, slot, flags, wrote;
    unsigned        gen, epoch;
    conn_t         *conn;
    struct smb2fh  *fh;
    char            path[SMB_PATH_MAX];
    off_t           off;
    uint64_t        size;
} vfile_t;

static share_t         g_share[SMB_SHARES];
static vfile_t         g_file[FD_MAX];
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;   /* tables and settings, never held over the network */
static pthread_cond_t  g_wake = PTHREAD_COND_INITIALIZER;
static char            g_store[256];
static int           (*g_busy)(void);

static time_t mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

static int fail(int err) { errno = err; return -1; }

/* ------------------------------------------------------------------ */
/*  Paths                                                              */
/* ------------------------------------------------------------------ */

static void mount_name(int slot, char *out, size_t size)
{
    if (slot) snprintf(out, size, "/mnt/smb%d", slot - 1);
    else      snprintf(out, size, "/mnt/smb");
}

/* The slot a path belongs to, -1 for none. rest is what follows the mount
   point, without slashes in front, doubled ones or one at the end. */
static int resolve(const char *path, char *rest, size_t size)
{
    int slot = 0;
    if (!path || strncmp(path, "/mnt/smb", 8)) return -1;
    path += 8;
    if (*path >= '0' && *path < '0' + SMB_SHARES - 1) slot = *path++ - '0' + 1;
    if (*path && *path != '/') return -1;
    if (!rest) return slot;

    size_t n = 0;
    while (*path) {
        while (*path == '/') path++;
        size_t len = strcspn(path, "/");
        if (!len) break;
        if ((len == 2 && !strncmp(path, "..", 2)) || n + len + 2 > size) { rest[0] = '\0'; return SMB_SHARES; }
        if (len != 1 || *path != '.') {
            if (n) rest[n++] = '/';
            memcpy(rest + n, path, len);
            n += len;
        }
        path += len;
    }
    rest[n] = '\0';
    return slot;
}

int smbfs_slot(const char *path) { return resolve(path, NULL, 0); }

/* //server/share/folder out of what people type: \\server\share, smb://... */
static int parse_address(const char *in, char *server, size_t server_size, char *share, size_t share_size,
                         char *folder, size_t folder_size)
{
    char buf[160];
    snprintf(buf, sizeof(buf), "%s", in);
    for (char *p = buf; *p; p++) {
        if ((unsigned char)*p < ' ') return -1;
        if (*p == '\\') *p = '/';
    }
    char *p = buf;
    if (!strncasecmp(p, "smb:", 4)) p += 4;
    while (*p == '/' || *p == ' ') p++;
    size_t n = strlen(p);
    while (n && (p[n - 1] == '/' || p[n - 1] == ' ')) p[--n] = '\0';

    char *s = strchr(p, '/');
    if (!s || s == p) return -1;
    *s++ = '\0';
    while (*s == '/') s++;
    char *f = strchr(s, '/');
    if (f) { *f++ = '\0'; while (*f == '/') f++; }
    if (!*s || strchr(p, '@') || strchr(p, ' ') || (f && strstr(f, ".."))) return -1;
    if (strlen(p) >= server_size || strlen(s) >= share_size || (f && strlen(f) >= folder_size)) return -1;
    strcpy(server, p);
    strcpy(share, s);
    strcpy(folder, f ? f : "");
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Connections                                                        */
/* ------------------------------------------------------------------ */

/* Errors that say something about the connection rather than the file. -1 is
   what libsmb2 returns when its socket broke, not EPERM. */
static int is_dead(int rc)
{
    switch (-rc) {
    case 1: case EIO: case ETIMEDOUT: case ECONNRESET: case ECONNABORTED: case ECONNREFUSED: case EPIPE:
    case ENOTCONN: case EHOSTUNREACH: case EHOSTDOWN: case ENETUNREACH: case ENETDOWN: case ENETRESET:
    case ECANCELED: case EBADF: case EAGAIN:
        return 1;
    }
    return 0;
}

/* What libsmb2 does not tell a caller that only gets NULL. */
static int last_error(struct smb2_context *ctx)
{
    int nt = smb2_get_nterror(ctx), e = nt ? nterror_to_errno((uint32_t)nt) : EIO;
    return e > 0 ? -e : -EIO;
}

/* A switched-off PC does not answer at all, and the system would wait for it
   for more than a minute. 0 when something listens or the name is not a plain
   address, which is left to libsmb2. */
static int knock(const char *server)
{
    char host[128];
    int port = 445;
    struct sockaddr_in to;
    snprintf(host, sizeof(host), "%s", server);
    char *colon = strchr(host, ':');
    if (colon) { *colon = '\0'; port = atoi(colon + 1); }
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &to.sin_addr) != 1) return 0;

    int fd = socket(AF_INET, SOCK_STREAM, 0), err = 0;
    if (fd < 0) return -errno;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&to, sizeof(to)) != 0) {
        err = errno;
        if (err == EINPROGRESS) {
            struct pollfd p = { .fd = fd, .events = POLLOUT };
            socklen_t len = sizeof(err);
            if (poll(&p, 1, 4000) <= 0) err = ETIMEDOUT;
            else if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0) err = errno;
        }
    }
    __real_close(fd);
    return -err;
}

static struct smb2_context *dial(const smb_share_cfg_t *cfg, const char *server, const char *share,
                                 int *rc, char *err, size_t err_size)
{
    if ((*rc = knock(server)) != 0) {
        snprintf(err, err_size, *rc == -ECONNREFUSED ? "%s refuses SMB connections" : "%s does not answer", server);
        return NULL;
    }
    struct smb2_context *ctx = smb2_init_context();
    if (!ctx) { *rc = -ENOMEM; snprintf(err, err_size, "out of memory"); return NULL; }

    char user[72];
    snprintf(user, sizeof(user), "%s", cfg->user);
    char *name = strchr(user, '\\');
    if (name) { *name++ = '\0'; smb2_set_domain(ctx, user); }
    else name = user;
    if (!name[0]) name = "Guest";
    smb2_set_timeout(ctx, ANSWER_SECS);
    smb2_set_workstation(ctx, "PS5");
    smb2_set_user(ctx, name);
    if (cfg->password[0]) smb2_set_password(ctx, cfg->password);

    if ((*rc = smb2_connect_share(ctx, server, share, name)) < 0) {
        const char *why = smb2_get_error(ctx);
        snprintf(err, err_size, "%s", why && why[0] ? why : "the connection failed");
        for (char *p = err; *p; p++) if ((unsigned char)*p < ' ') *p = ' ';
        smb2_destroy_context(ctx);
        return NULL;
    }
    *rc = 0;
    return ctx;
}

/* with the connection locked */
static void hang_up(conn_t *c)
{
    if (!c->ctx) return;
    smb2_destroy_context(c->ctx);       /* frees what was open on it */
    c->ctx = NULL;
    c->gen++;
}

/* with the connection locked */
static int conn_up(share_t *s, conn_t *c)
{
    char server[128], share[80], folder[128], err[160] = "";
    smb_share_cfg_t cfg;
    int rc = 0;
    if (c->ctx) return 0;

    pthread_mutex_lock(&g_mtx);
    int used = s->used;
    unsigned epoch = s->epoch;
    cfg = s->cfg;
    memcpy(server, s->server, sizeof(server));
    memcpy(share, s->share, sizeof(share));
    memcpy(folder, s->folder, sizeof(folder));
    pthread_mutex_unlock(&g_mtx);
    if (!used) return -ENODEV;

    struct smb2_context *ctx = dial(&cfg, server, share, &rc, err, sizeof(err));
    memset(&cfg, 0, sizeof(cfg));
    pthread_mutex_lock(&g_mtx);
    int same = epoch == s->epoch;
    if (!ctx && same) snprintf(s->error, sizeof(s->error), "%s", err);
    pthread_mutex_unlock(&g_mtx);
    if (!ctx) return rc;
    if (!same) { smb2_destroy_context(ctx); return -ENODEV; }
    c->ctx = ctx;
    memcpy(c->folder, folder, sizeof(c->folder));
    c->gen++;
    return 0;
}

typedef struct req req_t;
struct req {
    int       (*fn)(conn_t *c, req_t *q);   /* >= 0, or -errno */
    int         slot, again;                /* again: an earlier try may have got through */
    const char *path, *to;
    vfile_t    *file;
    void       *buf;
    size_t      len;
    uint64_t    off;
    void       *out;
};

static void set_lost(share_t *s, int lost)
{
    char what[400] = "";        /* write_log() closes a stream, which takes the lock */
    pthread_mutex_lock(&g_mtx);
    if (s->lost != lost && lost)
        snprintf(what, sizeof(what), "//%s/%s: %s", s->server, s->share, s->error[0] ? s->error : "no answer");
    s->lost = lost;
    if (lost) s->online = 0;
    pthread_mutex_unlock(&g_mtx);
    if (what[0]) write_log(g_log_path, "SMB: lost %s", what);
}

/* Does one thing on one connection, and again on a new one if that broke. */
static int run_on(share_t *s, conn_t *c, req_t *q, int watcher)
{
    const time_t start = mono();
    int told = 0;
    for (int try = 0; ; try++) {
        if (s->lost && !watcher) return -EHOSTDOWN;
        pthread_mutex_lock(&c->mtx);
        const int was_up = c->ctx != NULL;
        int up = conn_up(s, c), rc = up ? up : q->fn(c, q);
        const int dead = up ? up != -ENODEV : is_dead(rc);
        if (dead) hang_up(c);
        pthread_mutex_unlock(&c->mtx);

        if (!dead) {
            if (told) write_log(g_log_path, "SMB: connected again after %lld s", (long long)(mono() - start));
            return rc;
        }
        q->again = 1;
        /* a server drops what was idle for long: that one is free */
        if (try == 0 && was_up) continue;
        const int wait = !watcher && g_busy && g_busy() && !abort_requested();
        if (!wait || mono() - start >= RETRY_SECS) {
            if (!watcher) set_lost(s, 1);
            return rc == -1 ? -EIO : rc;
        }
        if (!told) write_log(g_log_path, "SMB: the connection to //%s/%s broke (errno %d), trying again", s->server, s->share, -rc);
        told = 1;
        sleep(2);
    }
}

/* the connection with the fewest open files; the watcher's stays free */
static conn_t *pick(share_t *s)
{
    conn_t *best = &s->conn[0];
    for (int i = 1; i < CONNS - 1; i++) if (s->conn[i].files < best->files) best = &s->conn[i];
    return best;
}

static int run(int slot, req_t *q)
{
    if (slot >= SMB_SHARES) return -ENOENT;     /* ".." or too long */
    pthread_mutex_lock(&g_mtx);
    share_t *s = &g_share[slot];
    int used = s->used;
    conn_t *c = pick(s);
    pthread_mutex_unlock(&g_mtx);
    if (!used) return -ENOENT;
    q->slot = slot;
    return run_on(s, c, q, 0);
}

/* the path on the server: the share's folder in front */
static const char *remote(const conn_t *c, const char *rest, char *out, size_t size)
{
    const char *f = c->folder;
    snprintf(out, size, "%s%s%s", f, f[0] && rest[0] ? "/" : "", rest);
    return out;
}
#define REMOTE(p) remote(c, p, (char[SMB_PATH_MAX + 130]){0}, SMB_PATH_MAX + 130)

int smbfs_gone(const char *path)
{
    int slot = smbfs_slot(path);
    return slot >= 0 && slot < SMB_SHARES && g_share[slot].lost;
}

/* ------------------------------------------------------------------ */
/*  What has a path                                                    */
/* ------------------------------------------------------------------ */

static void to_stat(const struct smb2_stat_64 *a, struct stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_mode = a->smb2_type == SMB2_TYPE_DIRECTORY ? S_IFDIR | 0777 : S_IFREG | 0777;
    st->st_nlink = 1;
    st->st_ino = (ino_t)a->smb2_ino;
    st->st_size = a->smb2_type == SMB2_TYPE_DIRECTORY ? 0 : (off_t)a->smb2_size;
    st->st_blksize = IO_CHUNK;
    st->st_blocks = (blkcnt_t)((a->smb2_size + 511) / 512);
    st->st_mtime = (time_t)a->smb2_mtime;
    st->st_atime = (time_t)a->smb2_atime;
    st->st_ctime = (time_t)a->smb2_ctime;
}

static int do_stat(conn_t *c, req_t *q)   { return smb2_stat(c->ctx, REMOTE(q->path), q->out); }
static int do_mkdir(conn_t *c, req_t *q)
{
    int rc = smb2_mkdir(c->ctx, REMOTE(q->path));
    return rc == -EEXIST && q->again ? 0 : rc;
}
static int do_rmdir(conn_t *c, req_t *q)
{
    int rc = smb2_rmdir(c->ctx, REMOTE(q->path));
    return rc == -ENOENT && q->again ? 0 : rc;
}
static int do_unlink(conn_t *c, req_t *q)
{
    int rc = smb2_unlink(c->ctx, REMOTE(q->path));
    return rc == -ENOENT && q->again ? 0 : rc;
}
static int do_rename(conn_t *c, req_t *q)
{
    struct smb2_stat_64 st;
    int rc = smb2_rename(c->ctx, REMOTE(q->path), REMOTE(q->to));
    if (rc == -ENOENT && q->again && smb2_stat(c->ctx, REMOTE(q->to), &st) == 0) rc = 0;
    return rc;
}
static int do_statvfs(conn_t *c, req_t *q) { return smb2_statvfs(c->ctx, REMOTE(""), q->out); }

static int v_stat(int slot, const char *rest, struct stat *st)
{
    struct smb2_stat_64 a;
    memset(&a, 0, sizeof(a));
    if (!rest[0]) {             /* the mount point itself */
        if (slot >= SMB_SHARES || !g_share[slot].used) return fail(ENOENT);
        if (g_share[slot].lost) return fail(EHOSTDOWN);
        a.smb2_type = SMB2_TYPE_DIRECTORY;
    } else {
        req_t q = { .fn = do_stat, .path = rest, .out = &a };
        int rc = run(slot, &q);
        if (rc < 0) return fail(-rc);
    }
    to_stat(&a, st);
    return 0;
}

#define SPLIT(path) char rest[SMB_PATH_MAX]; const int slot = resolve(path, rest, sizeof(rest))
#define SIMPLE(f, p) do { req_t q = { .fn = f, .path = p }; int rc = run(slot, &q); \
                          return rc < 0 ? fail(-rc) : 0; } while (0)

int __wrap_stat(const char *path, struct stat *st)
{
    SPLIT(path);
    return slot < 0 ? __real_stat(path, st) : v_stat(slot, rest, st);
}

int __wrap_lstat(const char *path, struct stat *st)
{
    SPLIT(path);
    return slot < 0 ? __real_lstat(path, st) : v_stat(slot, rest, st);
}

int __wrap_access(const char *path, int mode)
{
    struct stat st;
    SPLIT(path);
    return slot < 0 ? __real_access(path, mode) : v_stat(slot, rest, &st);
}

int __wrap_mkdir(const char *path, mode_t mode)
{
    SPLIT(path);
    if (slot < 0) return __real_mkdir(path, mode);
    if (!rest[0]) return fail(EEXIST);
    SIMPLE(do_mkdir, rest);
}

int __wrap_rmdir(const char *path)
{
    SPLIT(path);
    if (slot < 0) return __real_rmdir(path);
    if (!rest[0]) return fail(EBUSY);
    SIMPLE(do_rmdir, rest);
}

int __wrap_unlink(const char *path)
{
    SPLIT(path);
    if (slot < 0) return __real_unlink(path);
    if (!rest[0]) return fail(EPERM);
    SIMPLE(do_unlink, rest);
}

static int v_rename(int slot, const char *from, const char *to)
{
    req_t q = { .fn = do_rename, .path = from, .to = to };
    return run(slot, &q);
}

int __wrap_rename(const char *from, const char *to)
{
    char dest[SMB_PATH_MAX], aside[SMB_PATH_MAX + 8];
    SPLIT(from);
    const int slot_to = resolve(to, dest, sizeof(dest));
    if (slot < 0 && slot_to < 0) return __real_rename(from, to);
    if (slot != slot_to) return fail(EXDEV);
    if (!rest[0] || !dest[0]) return fail(EBUSY);

    int rc = v_rename(slot, rest, dest);
    if (rc != -EEXIST && rc != -EACCES) return rc < 0 ? fail(-rc) : 0;

    /* The callers expect a file in the way to be replaced, which a server does
       not do. It steps aside first, so a failure can put it back. */
    struct stat a, b;
    if (v_stat(slot, rest, &a) || v_stat(slot, dest, &b) || !S_ISREG(a.st_mode) || !S_ISREG(b.st_mode)) return fail(-rc);
    snprintf(aside, sizeof(aside), "%s.old~", dest);
    { req_t q = { .fn = do_unlink, .path = aside }; run(slot, &q); }
    if ((rc = v_rename(slot, dest, aside)) < 0) return fail(-rc);
    if ((rc = v_rename(slot, rest, dest)) < 0) { v_rename(slot, aside, dest); return fail(-rc); }
    { req_t q = { .fn = do_unlink, .path = aside }; run(slot, &q); }
    return 0;
}

int __wrap_statfs(const char *path, struct statfs *sf)
{
    SPLIT(path);
    if (slot < 0) return __real_statfs(path, sf);
    struct smb2_statvfs v;
    memset(&v, 0, sizeof(v));
    req_t q = { .fn = do_statvfs, .out = &v };
    int rc = run(slot, &q);
    if (rc < 0) return fail(-rc);
    memset(sf, 0, sizeof(*sf));
    sf->f_bsize = v.f_bsize;
    sf->f_blocks = v.f_blocks;
    sf->f_bfree = v.f_bfree;
    sf->f_bavail = v.f_bavail;
#ifndef __linux__
    snprintf(sf->f_fstypename, sizeof(sf->f_fstypename), "smb");
    mount_name(slot, sf->f_mntonname, sizeof(sf->f_mntonname));
#endif
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Open files                                                         */
/* ------------------------------------------------------------------ */

static vfile_t *vfile(int fd)
{
    if (fd < FD_BASE || fd >= FD_BASE + FD_MAX) return NULL;
    return &g_file[fd - FD_BASE];
}
#define IS_VFD(fd) ((fd) >= FD_BASE && (fd) < FD_BASE + FD_MAX)

/* libsmb2 asks for no more than the flags say, and a server does not tell the
   size of a file to somebody who may only write it: always open for both. */
static struct smb2fh *open_rw(struct smb2_context *ctx, const char *path, int flags)
{
    if ((flags & O_ACCMODE) == O_WRONLY) flags = (flags & ~O_ACCMODE) | O_RDWR;
    return smb2_open(ctx, path, flags);
}

/* Opens the file on this connection unless it is already. */
static int file_up(conn_t *c, req_t *q)
{
    vfile_t *f = q->file;
    struct smb2_stat_64 st;
    int rc;
    if (f->epoch != g_share[f->slot].epoch) return -ESTALE;
    if (f->fh && f->gen == c->gen) return 0;
    const int first = !f->fh && !f->gen;
    int flags = first ? f->flags : f->flags & O_ACCMODE;
    if (!(f->fh = open_rw(c->ctx, REMOTE(f->path), flags))) return last_error(c->ctx);
    f->gen = c->gen;
    if ((rc = smb2_fstat(c->ctx, f->fh, &st)) < 0) {
        /* left open it could not even be deleted */
        if (!is_dead(rc)) { smb2_close(c->ctx, f->fh); f->fh = NULL; }
        return rc;
    }
    if (first) {
        if (st.smb2_type == SMB2_TYPE_DIRECTORY) { smb2_close(c->ctx, f->fh); f->fh = NULL; return -EISDIR; }
        f->size = st.smb2_size;
    } else if (f->wrote && st.smb2_size < f->size) {
        /* the server went down with data it had only in memory */
        write_log(g_log_path, "SMB: %s lost data while the connection was gone (%llu of %llu bytes are there)",
                  f->path, (unsigned long long)st.smb2_size, (unsigned long long)f->size);
        return -ENXIO;
    } else if (!f->wrote) f->size = st.smb2_size;
    return 0;
}

static int do_open(conn_t *c, req_t *q) { return file_up(c, q); }

static int do_read(conn_t *c, req_t *q)
{
    int rc = file_up(c, q);
    if (rc < 0) return rc;
    uint32_t max = smb2_get_max_read_size(c->ctx);
    size_t n = q->len < IO_CHUNK ? q->len : IO_CHUNK;
    if (max && n > max) n = max;
    return smb2_pread(c->ctx, q->file->fh, q->buf, (uint32_t)n, q->off);
}

static int do_write(conn_t *c, req_t *q)
{
    int rc = file_up(c, q);
    if (rc < 0) return rc;
    uint32_t max = smb2_get_max_write_size(c->ctx);
    size_t n = q->len < IO_CHUNK ? q->len : IO_CHUNK;
    if (max && n > max) n = max;
    rc = smb2_pwrite(c->ctx, q->file->fh, q->buf, (uint32_t)n, q->off);
    if (rc > 0) {
        q->file->wrote = 1;
        if (q->off + (uint64_t)rc > q->file->size) q->file->size = q->off + (uint64_t)rc;
    }
    return rc;
}

static int do_fsync(conn_t *c, req_t *q)
{
    int rc = file_up(c, q);
    return rc < 0 ? rc : smb2_fsync(c->ctx, q->file->fh);
}

static int do_truncate(conn_t *c, req_t *q)
{
    int rc = file_up(c, q);
    if (rc < 0 || (rc = smb2_ftruncate(c->ctx, q->file->fh, q->off)) < 0) return rc;
    q->file->size = q->off;
    return 0;
}

static int on_file(vfile_t *f, req_t *q)
{
    if (!f->used) return -EBADF;
    q->file = f;
    q->slot = f->slot;
    return run_on(&g_share[f->slot], f->conn, q, 0);
}

static int v_open(int slot, const char *rest, int flags)
{
    if (slot >= SMB_SHARES || !rest[0]) return fail(rest[0] ? ENOENT : EISDIR);
    pthread_mutex_lock(&g_mtx);
    int i = 0;
    while (i < FD_MAX && g_file[i].used) i++;
    if (i == FD_MAX || !g_share[slot].used) {
        pthread_mutex_unlock(&g_mtx);
        return fail(i == FD_MAX ? EMFILE : ENOENT);
    }
    vfile_t *f = &g_file[i];
    memset(f, 0, sizeof(*f));
    f->used = 1;
    f->slot = slot;
    f->epoch = g_share[slot].epoch;
    f->flags = flags & (O_ACCMODE | O_CREAT | O_TRUNC | O_EXCL);
    f->conn = pick(&g_share[slot]);
    f->conn->files++;
    snprintf(f->path, sizeof(f->path), "%s", rest);
    pthread_mutex_unlock(&g_mtx);

    req_t q = { .fn = do_open };
    int rc = on_file(f, &q);
    if (rc < 0) {
        pthread_mutex_lock(&g_mtx);
        f->conn->files--;
        f->used = 0;
        pthread_mutex_unlock(&g_mtx);
        return fail(-rc);
    }
    if (flags & O_APPEND) f->off = (off_t)f->size;
    return FD_BASE + i;
}

static int do_check(conn_t *c, req_t *q)
{
    struct smb2_stat_64 st;
    int rc = smb2_stat(c->ctx, REMOTE(q->path), &st);
    return rc < 0 ? rc : st.smb2_size < q->off ? -ENXIO : 0;
}

/* A file whose connection is gone is closed already, on the server too. What
   was written had been confirmed; whether it is there is looked up once more. */
static int v_close(vfile_t *f)
{
    int rc = 0, closed = 0;
    pthread_mutex_lock(&g_mtx);
    if (!f->used || f->used == 2) { pthread_mutex_unlock(&g_mtx); return fail(EBADF); }
    f->used = 2;
    pthread_mutex_unlock(&g_mtx);

    pthread_mutex_lock(&f->conn->mtx);
    if (f->fh && f->conn->ctx && f->gen == f->conn->gen) {
        rc = smb2_close(f->conn->ctx, f->fh);
        closed = !is_dead(rc);
        if (!closed) hang_up(f->conn);
    }
    pthread_mutex_unlock(&f->conn->mtx);
    if (!closed) {
        rc = 0;
        if (f->wrote && f->epoch != g_share[f->slot].epoch) rc = -ESTALE;
        else if (f->wrote) {
            req_t q = { .fn = do_check, .slot = f->slot, .path = f->path, .off = f->size };
            rc = run_on(&g_share[f->slot], f->conn, &q, 0);
        }
    }

    pthread_mutex_lock(&g_mtx);
    f->conn->files--;
    f->used = 0;
    pthread_mutex_unlock(&g_mtx);
    return rc < 0 ? fail(rc == -1 ? EIO : -rc) : 0;
}

static ssize_t v_io(vfile_t *f, void *buf, size_t len, off_t off, int writing)
{
    size_t done = 0;
    while (done < len) {
        req_t q = { .fn = writing ? do_write : do_read, .buf = (char *)buf + done,
                    .len = len - done, .off = (uint64_t)off + done };
        int rc = on_file(f, &q);
        if (rc < 0 && done && !writing) break;
        if (rc < 0) return fail(-rc);
        if (rc == 0) break;
        done += (size_t)rc;
    }
    return (ssize_t)done;
}

int __wrap_open(const char *path, int flags, ...)
{
    int mode = 0;
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap); }
    SPLIT(path);
    return slot < 0 ? __real_open(path, flags, mode) : v_open(slot, rest, flags);
}

int __wrap_close(int fd) { return IS_VFD(fd) ? v_close(vfile(fd)) : __real_close(fd); }

ssize_t __wrap_pread(int fd, void *b, size_t n, off_t off)
{
    return IS_VFD(fd) ? v_io(vfile(fd), b, n, off, 0) : __real_pread(fd, b, n, off);
}

ssize_t __wrap_pwrite(int fd, const void *b, size_t n, off_t off)
{
    return IS_VFD(fd) ? v_io(vfile(fd), (void *)b, n, off, 1) : __real_pwrite(fd, b, n, off);
}

ssize_t __wrap_read(int fd, void *b, size_t n)
{
    if (!IS_VFD(fd)) return __real_read(fd, b, n);
    ssize_t r = v_io(vfile(fd), b, n, vfile(fd)->off, 0);
    if (r > 0) vfile(fd)->off += r;
    return r;
}

ssize_t __wrap_write(int fd, const void *b, size_t n)
{
    if (!IS_VFD(fd)) return __real_write(fd, b, n);
    ssize_t r = v_io(vfile(fd), (void *)b, n, vfile(fd)->off, 1);
    if (r > 0) vfile(fd)->off += r;
    return r;
}

off_t __wrap_lseek(int fd, off_t off, int whence)
{
    if (!IS_VFD(fd)) return __real_lseek(fd, off, whence);
    vfile_t *f = vfile(fd);
    if (!f->used) return fail(EBADF);
    off_t to = off + (whence == SEEK_CUR ? f->off : whence == SEEK_END ? (off_t)f->size : 0);
    if (to < 0) return fail(EINVAL);
    return f->off = to;
}

int __wrap_fstat(int fd, struct stat *st)
{
    if (!IS_VFD(fd)) return __real_fstat(fd, st);
    if (!vfile(fd)->used) return fail(EBADF);
    struct smb2_stat_64 a;
    memset(&a, 0, sizeof(a));
    a.smb2_type = SMB2_TYPE_FILE;
    a.smb2_size = vfile(fd)->size;
    to_stat(&a, st);
    return 0;
}

int __wrap_fsync(int fd)
{
    if (!IS_VFD(fd)) return __real_fsync(fd);
    req_t q = { .fn = do_fsync };
    int rc = on_file(vfile(fd), &q);
    return rc < 0 ? fail(-rc) : 0;
}

int __wrap_ftruncate(int fd, off_t size)
{
    if (!IS_VFD(fd)) return __real_ftruncate(fd, size);
    req_t q = { .fn = do_truncate, .off = (uint64_t)size };
    int rc = on_file(vfile(fd), &q);
    return rc < 0 ? fail(-rc) : 0;
}

/* ------------------------------------------------------------------ */
/*  Folders                                                            */
/* ------------------------------------------------------------------ */

typedef struct vdir {
    struct vdir  *next;
    int           count, room, pos;
    struct { char name[256]; int dir; } *ent;
    struct dirent cur;
} vdir_t;
static vdir_t *g_dirs;

static int do_list(conn_t *c, req_t *q)
{
    vdir_t *d = q->out;
    struct smb2dirent *e;
    struct smb2dir *in = smb2_opendir(c->ctx, REMOTE(q->path));
    if (!in) return last_error(c->ctx);
    d->count = 0;
    int rc = 0;
    while ((e = smb2_readdir(c->ctx, in))) {
        if (strlen(e->name) >= sizeof(d->ent->name) || !strcmp(e->name, ".") || !strcmp(e->name, "..")) continue;
        if (d->count == d->room) {
            void *more = realloc(d->ent, (size_t)(d->room + 256) * sizeof(*d->ent));
            if (!more) { rc = -ENOMEM; break; }
            d->ent = more;
            d->room += 256;
        }
        strcpy(d->ent[d->count].name, e->name);
        d->ent[d->count++].dir = e->st.smb2_type == SMB2_TYPE_DIRECTORY;
    }
    smb2_closedir(c->ctx, in);
    return rc;
}

/* a folder handle of ours, NULL for the system's */
static vdir_t *vdir(DIR *d)
{
    if (!__atomic_load_n(&g_dirs, __ATOMIC_ACQUIRE)) return NULL;
    pthread_mutex_lock(&g_mtx);
    vdir_t *v = g_dirs;
    while (v && v != (vdir_t *)d) v = v->next;
    pthread_mutex_unlock(&g_mtx);
    return v;
}

DIR *__wrap_opendir(const char *path)
{
    SPLIT(path);
    if (slot < 0) return __real_opendir(path);
    vdir_t *d = calloc(1, sizeof(*d));
    if (!d) { errno = ENOMEM; return NULL; }
    req_t q = { .fn = do_list, .path = rest, .out = d };
    int rc = run(slot, &q);
    if (rc < 0) { free(d->ent); free(d); errno = -rc; return NULL; }
    pthread_mutex_lock(&g_mtx);
    d->next = g_dirs;
    __atomic_store_n(&g_dirs, d, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_mtx);
    return (DIR *)d;
}

struct dirent *__wrap_readdir(DIR *dir)
{
    vdir_t *d = vdir(dir);
    if (!d) return __real_readdir(dir);
    if (d->pos >= d->count) return NULL;
    memset(&d->cur, 0, sizeof(d->cur));
    snprintf(d->cur.d_name, sizeof(d->cur.d_name), "%s", d->ent[d->pos].name);
    d->cur.d_type = d->ent[d->pos].dir ? DT_DIR : DT_REG;
    d->cur.d_reclen = sizeof(d->cur);
#ifndef __linux__
    d->cur.d_namlen = (uint8_t)strlen(d->cur.d_name);
#endif
    d->pos++;
    return &d->cur;
}

int __wrap_closedir(DIR *dir)
{
    vdir_t *d = vdir(dir);
    if (!d) return __real_closedir(dir);
    pthread_mutex_lock(&g_mtx);
    vdir_t **p = &g_dirs;
    while (*p != d) p = &(*p)->next;
    *p = d->next;
    pthread_mutex_unlock(&g_mtx);
    free(d->ent);
    free(d);
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Streams                                                            */
/* ------------------------------------------------------------------ */

/* Info files and checksum lists, all of them small: a stream works on a local
   copy, and what was written is sent when it is closed. The copy has no name,
   so nothing stays behind. */
typedef struct vstream { struct vstream *next; FILE *f; int writing, append; char path[SMB_PATH_MAX]; } vstream_t;
static vstream_t *g_streams;
static unsigned   g_stream_no;

static int pump(int from, int to)
{
    char *buf = malloc(1 << 18);
    ssize_t n = -1;
    if (!buf) return fail(ENOMEM);
    while ((n = __wrap_read(from, buf, 1 << 18)) > 0)
        if (__wrap_write(to, buf, (size_t)n) != n) { n = -1; break; }
    int err = errno;
    free(buf);
    errno = err;
    return n < 0 ? -1 : 0;
}

FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (smbfs_slot(path) < 0) return __real_fopen(path, mode);
    const int append = mode[0] == 'a', writing = append || mode[0] == 'w';
    if ((mode[0] != 'r' && !writing) || strchr(mode, '+')) { errno = EINVAL; return NULL; }

    /* the file is made right away, so a caller learns now that it cannot be */
    int fd = __wrap_open(path, append ? O_WRONLY | O_CREAT : writing ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0666);
    if (fd < 0) return NULL;

    char tmp[320], *slash;
    pthread_mutex_lock(&g_mtx);
    snprintf(tmp, sizeof(tmp), "%s", g_store);
    unsigned no = g_stream_no++;
    pthread_mutex_unlock(&g_mtx);
    slash = strrchr(tmp, '/');
    snprintf(slash ? slash + 1 : tmp, 32, ".smb%u.tmp", no);
    vstream_t *v = calloc(1, sizeof(*v));
    FILE *f = v ? __real_fopen(tmp, "w+") : NULL;
    int err = errno;
    if (f) __real_unlink(tmp);
    if (f && !writing && (pump(fd, fileno(f)) || fseeko(f, 0, SEEK_SET))) { err = errno; __real_fclose(f); f = NULL; }
    __wrap_close(fd);
    if (!f) { free(v); errno = err; return NULL; }

    v->f = f;
    v->writing = writing;
    v->append = append;
    snprintf(v->path, sizeof(v->path), "%s", path);
    pthread_mutex_lock(&g_mtx);
    v->next = g_streams;
    __atomic_store_n(&g_streams, v, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_mtx);
    return f;
}

int __wrap_fclose(FILE *f)
{
    vstream_t *v = NULL;
    if (__atomic_load_n(&g_streams, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&g_mtx);
        vstream_t **p = &g_streams;
        while (*p && (*p)->f != f) p = &(*p)->next;
        if ((v = *p)) *p = v->next;
        pthread_mutex_unlock(&g_mtx);
    }
    if (!v) return __real_fclose(f);

    int bad = 0, err = 0;
    if (v->writing) {
        bad = fflush(f) || ferror(f) || __real_lseek(fileno(f), 0, SEEK_SET) < 0;
        int fd = bad ? -1 : __wrap_open(v->path, O_WRONLY | O_CREAT | (v->append ? O_APPEND : O_TRUNC), 0666);
        bad = fd < 0 || pump(fileno(f), fd) != 0;
        err = errno;
        if (fd >= 0 && __wrap_close(fd) && !bad) { bad = 1; err = errno; }
        if (bad) write_log(g_log_path, "SMB: %s could not be written, errno %d", v->path, err);
    }
    __real_fclose(f);
    free(v);
    return bad ? fail(err) : 0;
}

/* ------------------------------------------------------------------ */
/*  Mapped files                                                       */
/* ------------------------------------------------------------------ */

/* Backporting changes a few bytes of a mapped file. The map is memory here,
   and the blocks that changed are written when it is given up. */
#define MAP_BLOCK 0x10000
typedef struct vmap { struct vmap *next; uint8_t *mem; size_t len; int shared; uint64_t *sum; char path[SMB_PATH_MAX + 16]; } vmap_t;
static vmap_t *g_maps;

static uint64_t block_sum(const vmap_t *m, size_t at)
{
    uint64_t h = 1469598103934665603ull;
    size_t end = at + MAP_BLOCK < m->len ? at + MAP_BLOCK : m->len;
    for (; at < end; at++) h = (h ^ m->mem[at]) * 1099511628211ull;
    return h;
}

static int map_store(vmap_t *m)
{
    int fd = -1, rc = 0;
    if (!m->shared) return 0;
    for (size_t at = 0, i = 0; at < m->len; at += MAP_BLOCK, i++) {
        uint64_t now = block_sum(m, at);
        size_t n = m->len - at < MAP_BLOCK ? m->len - at : MAP_BLOCK;
        if (now == m->sum[i]) continue;
        if (fd < 0 && (fd = __wrap_open(m->path, O_WRONLY)) < 0) { rc = -1; break; }
        if (__wrap_pwrite(fd, m->mem + at, n, (off_t)at) != (ssize_t)n) { rc = -1; break; }
        m->sum[i] = now;
    }
    int err = errno;
    if (fd >= 0 && __wrap_close(fd)) { rc = -1; err = errno; }
    if (rc) write_log(g_log_path, "SMB: a change to %s could not be written, errno %d", m->path, err);
    errno = err;
    return rc;
}

void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    if (!IS_VFD(fd)) return __real_mmap(addr, len, prot, flags, fd, off);
    vfile_t *f = vfile(fd);
    char mount[16];
    if (!f->used || off || !len || (flags & MAP_FIXED)) { errno = EINVAL; return MAP_FAILED; }
    vmap_t *m = calloc(1, sizeof(*m));
    if (!m) { errno = ENOMEM; return MAP_FAILED; }
    m->len = len;
    m->shared = (flags & MAP_SHARED) && (prot & PROT_WRITE);
    m->mem = __real_mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m->mem == MAP_FAILED) { free(m); errno = ENOMEM; return MAP_FAILED; }
    mount_name(f->slot, mount, sizeof(mount));
    snprintf(m->path, sizeof(m->path), "%s/%s", mount, f->path);
    m->sum = m->shared ? calloc(len / MAP_BLOCK + 1, sizeof(*m->sum)) : NULL;
    if ((m->shared && !m->sum) || v_io(f, m->mem, len, 0, 0) < 0) {
        int err = m->shared && !m->sum ? ENOMEM : errno;
        __real_munmap(m->mem, len);
        free(m->sum);
        free(m);
        errno = err;
        return MAP_FAILED;
    }
    for (size_t at = 0, i = 0; m->shared && at < len; at += MAP_BLOCK, i++) m->sum[i] = block_sum(m, at);
    pthread_mutex_lock(&g_mtx);
    m->next = g_maps;
    __atomic_store_n(&g_maps, m, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_mtx);
    return m->mem;
}

static vmap_t *map_find(void *addr, int take)
{
    if (!__atomic_load_n(&g_maps, __ATOMIC_ACQUIRE)) return NULL;
    pthread_mutex_lock(&g_mtx);
    vmap_t **p = &g_maps, *m;
    while (*p && (*p)->mem != addr) p = &(*p)->next;
    if ((m = *p) && take) *p = m->next;
    pthread_mutex_unlock(&g_mtx);
    return m;
}

int __wrap_msync(void *addr, size_t len, int flags)
{
    vmap_t *m = map_find(addr, 0);
    return m ? map_store(m) : __real_msync(addr, len, flags);
}

int __wrap_munmap(void *addr, size_t len)
{
    vmap_t *m = map_find(addr, 1);
    if (!m) return __real_munmap(addr, len);
    int rc = map_store(m), err = errno;
    __real_munmap(m->mem, m->len);
    free(m->sum);
    free(m);
    errno = err;
    return rc;
}

/* ------------------------------------------------------------------ */
/*  Transfers in the background                                        */
/* ------------------------------------------------------------------ */

/* The copy of a large file reads the next block while it writes this one. */
typedef struct { const struct aiocb *cb; int writing, over, err; ssize_t ret; } vaio_t;
#define AIO_MAX 32
static vaio_t         g_aio[AIO_MAX];
static pthread_cond_t g_aio_over = PTHREAD_COND_INITIALIZER;

static vaio_t *aio_slot(const struct aiocb *cb)     /* with the lock held */
{
    for (int i = 0; i < AIO_MAX; i++) if (g_aio[i].cb == cb) return &g_aio[i];
    return NULL;
}

static void *aio_thread(void *arg)
{
    vaio_t *a = arg;
    const struct aiocb *cb = a->cb;
    ssize_t n = v_io(vfile(cb->aio_fildes), (void *)cb->aio_buf, cb->aio_nbytes, cb->aio_offset, a->writing);
    int err = n < 0 ? errno : 0;
    pthread_mutex_lock(&g_mtx);
    a->ret = n;
    a->err = err;
    a->over = 1;
    pthread_cond_broadcast(&g_aio_over);
    pthread_mutex_unlock(&g_mtx);
    return NULL;
}

static int aio_start(struct aiocb *cb, int writing)
{
    pthread_t tid;
    pthread_attr_t attr;
    pthread_mutex_lock(&g_mtx);
    vaio_t *a = aio_slot(NULL);
    if (a) *a = (vaio_t){ .cb = cb, .writing = writing };
    pthread_mutex_unlock(&g_mtx);
    if (!a) return fail(EAGAIN);
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    int rc = pthread_create(&tid, &attr, aio_thread, a);
    pthread_attr_destroy(&attr);
    if (rc) { pthread_mutex_lock(&g_mtx); a->cb = NULL; pthread_mutex_unlock(&g_mtx); return fail(EAGAIN); }
    return 0;
}

int __wrap_aio_read(struct aiocb *cb)  { return IS_VFD(cb->aio_fildes) ? aio_start(cb, 0) : __real_aio_read(cb); }
int __wrap_aio_write(struct aiocb *cb) { return IS_VFD(cb->aio_fildes) ? aio_start(cb, 1) : __real_aio_write(cb); }

int __wrap_aio_error(const struct aiocb *cb)
{
    if (!IS_VFD(cb->aio_fildes)) return __real_aio_error(cb);
    pthread_mutex_lock(&g_mtx);
    vaio_t *a = aio_slot(cb);
    int rc = !a ? EINVAL : a->over ? a->err : EINPROGRESS;
    pthread_mutex_unlock(&g_mtx);
    return rc;
}

ssize_t __wrap_aio_return(struct aiocb *cb)
{
    if (!IS_VFD(cb->aio_fildes)) return __real_aio_return(cb);
    pthread_mutex_lock(&g_mtx);
    vaio_t *a = aio_slot(cb);
    ssize_t rc = a && a->over ? a->ret : -1;
    int err = a && a->over ? a->err : EINVAL;
    if (a && a->over) a->cb = NULL;
    pthread_mutex_unlock(&g_mtx);
    if (rc < 0) errno = err;
    return rc;
}

/* the copy only ever waits for one */
int __wrap_aio_suspend(const struct aiocb *const list[], int n, const struct timespec *timeout)
{
    if (n != 1 || !list[0] || !IS_VFD(list[0]->aio_fildes)) return __real_aio_suspend(list, n, timeout);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += timeout ? timeout->tv_sec : 3600;
    until.tv_nsec += timeout ? timeout->tv_nsec : 0;
    if (until.tv_nsec >= 1000000000L) { until.tv_nsec -= 1000000000L; until.tv_sec++; }
    int rc = 0;
    pthread_mutex_lock(&g_mtx);
    vaio_t *a = aio_slot(list[0]);
    while (a && a->cb == list[0] && !a->over && rc == 0) rc = pthread_cond_timedwait(&g_aio_over, &g_mtx, &until);
    pthread_mutex_unlock(&g_mtx);
    return rc ? fail(EAGAIN) : 0;
}

/* Every request ends by itself, answered or not, so its end is waited for: a
   transfer left behind would count as a console that hangs. */
int __wrap_aio_cancel(int fd, struct aiocb *cb)
{
    if (!IS_VFD(fd)) return __real_aio_cancel(fd, cb);
    pthread_mutex_lock(&g_mtx);
    vaio_t *a = cb ? aio_slot(cb) : NULL;
    while (a && !a->over) pthread_cond_wait(&g_aio_over, &g_mtx);
    pthread_mutex_unlock(&g_mtx);
    return AIO_CANCELED;
}

/* ------------------------------------------------------------------ */
/*  The list of destinations                                           */
/* ------------------------------------------------------------------ */

/* The M.2 drive. webhb knows the mount point, but leaves out file systems it
   does not expect a drive to have, so it is looked at here once more. Without
   a drive the folder is an empty one of the root file system: same device as
   its parent. */
static int m2_scan(target_entry_t *t)
{
    struct stat st, up;
    struct statfs sf;
    if (__real_stat(M2_ROOT, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    if (__real_stat(M2_ROOT "/..", &up) != 0 || st.st_dev == up.st_dev) return -1;
    if (__real_statfs(M2_ROOT, &sf) != 0) return -1;

    uint64_t total = (uint64_t)sf.f_blocks * sf.f_bsize;
    if (total < 64ull * 1024 * 1024) return -1;
    memset(t, 0, sizeof(*t));
    snprintf(t->mount, sizeof(t->mount), "%s", M2_ROOT);
    t->total_bytes = total;
    t->free_bytes  = (int64_t)sf.f_bavail > 0 ? (uint64_t)sf.f_bavail * sf.f_bsize : 0;
    t->writable    = 1;
#ifdef MNT_RDONLY
    snprintf(t->fs, sizeof(t->fs), "%s", sf.f_fstypename);
    if (sf.f_flags & MNT_RDONLY) t->writable = 0;
#endif
    return 0;
}

int __wrap_target_scan(target_entry_t *out, int max)
{
    int n = __real_target_scan(out, max), listed = 0;
    for (int i = 0; i < n; i++) if (!strcmp(out[i].mount, M2_ROOT)) listed = 1;
    if (!listed && n >= 0 && n < max && m2_scan(&out[n]) == 0) n++;
    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < SMB_SHARES && n >= 0 && n < max; i++) {
        const share_t *s = &g_share[i];
        if (!s->used || !s->online) continue;
        target_entry_t *t = &out[n++];
        memset(t, 0, sizeof(*t));
        mount_name(i, t->mount, sizeof(t->mount));
        snprintf(t->fs, sizeof(t->fs), "smb");
        t->writable = 1;
        t->total_bytes = s->total;
        t->free_bytes = s->avail;
    }
    pthread_mutex_unlock(&g_mtx);
    return n;
}

int __wrap_target_is_known(const char *mount)
{
    SPLIT(mount);
    if (slot < 0) {
        target_entry_t t;
        if (mount && !strcmp(mount, M2_ROOT) && m2_scan(&t) == 0) return 0;
        return __real_target_is_known(mount);
    }
    char name[16];
    if (slot >= SMB_SHARES) return -1;
    mount_name(slot, name, sizeof(name));
    pthread_mutex_lock(&g_mtx);
    int ok = !strcmp(name, mount) && g_share[slot].used && g_share[slot].online;
    pthread_mutex_unlock(&g_mtx);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/*  Settings and the watcher                                           */
/* ------------------------------------------------------------------ */

/* One look at a share: is it there, and how much room does it have. */
static void look(share_t *s)
{
    struct smb2_statvfs v;
    char what[400] = "";
    memset(&v, 0, sizeof(v));
    pthread_mutex_lock(&g_mtx);
    unsigned epoch = s->epoch;
    pthread_mutex_unlock(&g_mtx);
    req_t q = { .fn = do_statvfs, .slot = (int)(s - g_share), .out = &v };
    int rc = run_on(s, &s->conn[CONNS - 1], &q, 1);

    pthread_mutex_lock(&g_mtx);
    if (epoch == s->epoch && s->used) {
        const int was = s->online;
        if (rc >= 0) {
            s->total = (uint64_t)v.f_blocks * v.f_bsize;
            s->avail = (uint64_t)v.f_bavail * v.f_bsize;
            s->error[0] = '\0';
            s->lost = 0;
        } else if (!s->error[0])
            snprintf(s->error, sizeof(s->error), rc == -ENOENT ? "the folder is not there" : "no answer (errno %d)", -rc);
        s->online = rc >= 0;
        if (was != s->online || !s->checked)
            snprintf(what, sizeof(what), "//%s/%s %s%s", s->server, s->share,
                      s->online ? "is there" : "cannot be used: ", s->online ? "" : s->error);
        s->checked = 1;
        pthread_cond_broadcast(&g_wake);
    }
    pthread_mutex_unlock(&g_mtx);
    if (what[0]) write_log(g_log_path, "SMB: %s", what);
}

/* one thread per share: one that does not answer must not hold up the others */
static void *watch(void *arg)
{
    share_t *s = arg;
    for (;;) {
        pthread_mutex_lock(&g_mtx);
        int used = s->used;
        unsigned epoch = s->epoch;
        pthread_mutex_unlock(&g_mtx);
        if (used) look(s);

        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += WATCH_SECS;
        pthread_mutex_lock(&g_mtx);
        while (epoch == s->epoch)
            if (pthread_cond_timedwait(&g_wake, &g_mtx, &until)) break;
        pthread_mutex_unlock(&g_mtx);
    }
    return NULL;
}

/* with the lock held */
static int store(void)
{
    char tmp[sizeof(g_store) + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_store);
    int fd = __real_open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
    if (!f) { if (fd >= 0) __real_close(fd); return -1; }
    fprintf(f, "; SMB shares of PS5 App Dumper, set up in its web page. The passwords are readable.\n");
    for (int i = 0; i < SMB_SHARES; i++) {
        if (!g_share[i].used) continue;
        fprintf(f, "share%d=%s\nuser%d=%s\npassword%d=%s\n", i, g_share[i].cfg.address,
                i, g_share[i].cfg.user, i, g_share[i].cfg.password);
    }
    int bad = fflush(f) || ferror(f) || __real_fsync(fd);
    if (__real_fclose(f)) bad = 1;
    if (!bad && __real_rename(tmp, g_store) == 0) return 0;
    __real_unlink(tmp);
    return -1;
}

static int adopt(share_t *s, const smb_share_cfg_t *cfg)
{
    char server[128], share[80], folder[128];
    if (parse_address(cfg->address, server, sizeof(server), share, sizeof(share), folder, sizeof(folder))) return -1;
    s->cfg = *cfg;
    snprintf(s->cfg.address, sizeof(s->cfg.address), "//%s/%s%s%s", server, share, folder[0] ? "/" : "", folder);
    strcpy(s->server, server);
    strcpy(s->share, share);
    strcpy(s->folder, folder);
    s->used = 1;
    return 0;
}

static int text_ok(const char *s)
{
    for (; *s; s++) if ((unsigned char)*s < ' ') return 0;
    return 1;
}

void smbfs_init(const char *file, int (*busy)(void))
{
    char line[256];
    smb_share_cfg_t cfg[SMB_SHARES];
    memset(cfg, 0, sizeof(cfg));
    snprintf(g_store, sizeof(g_store), "%s", file);
    signal(SIGPIPE, SIG_IGN);           /* a connection may break while something is sent */
    g_busy = busy;

    char dir[256];
    snprintf(dir, sizeof(dir), "%s", file);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) { *slash = '\0'; mkdirs(dir); }

    FILE *f = __real_fopen(file, "r");
    while (f && fgets(line, sizeof(line), f)) {
        int i, at = 0;
        line[strcspn(line, "\r\n")] = '\0';
        if (sscanf(line, "share%d=%n", &i, &at) == 1 && at && i >= 0 && i < SMB_SHARES)
            snprintf(cfg[i].address, sizeof(cfg[i].address), "%s", line + at);
        else if (sscanf(line, "user%d=%n", &i, &at) == 1 && at && i >= 0 && i < SMB_SHARES)
            snprintf(cfg[i].user, sizeof(cfg[i].user), "%s", line + at);
        else if (sscanf(line, "password%d=%n", &i, &at) == 1 && at && i >= 0 && i < SMB_SHARES)
            snprintf(cfg[i].password, sizeof(cfg[i].password), "%s", line + at);
    }
    if (f) __real_fclose(f);

    for (int i = 0; i < SMB_SHARES; i++) {
        for (int k = 0; k < CONNS; k++) pthread_mutex_init(&g_share[i].conn[k].mtx, NULL);
        if (cfg[i].address[0]) adopt(&g_share[i], &cfg[i]);
    }
    memset(cfg, 0, sizeof(cfg));

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    for (int i = 0; i < SMB_SHARES; i++) {
        pthread_t tid;
        if (pthread_create(&tid, &attr, watch, &g_share[i])) write_log(g_log_path, "SMB: no thread to watch a share");
    }
    pthread_attr_destroy(&attr);
}

void smbfs_settle(int seconds)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += seconds;
    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < SMB_SHARES; )
        if (!g_share[i].used || g_share[i].checked) i++;
        else if (pthread_cond_timedwait(&g_wake, &g_mtx, &until)) break;
    pthread_mutex_unlock(&g_mtx);
}

void smbfs_info(int slot, smb_share_info_t *out)
{
    memset(out, 0, sizeof(*out));
    if (slot < 0 || slot >= SMB_SHARES) return;
    const share_t *s = &g_share[slot];
    mount_name(slot, out->mount, sizeof(out->mount));
    pthread_mutex_lock(&g_mtx);
    if (s->used) {
        out->used = 1;
        snprintf(out->address, sizeof(out->address), "%s", s->cfg.address);
        snprintf(out->user, sizeof(out->user), "%s", s->cfg.user);
        out->has_password = s->cfg.password[0] != '\0';
        out->checked = s->checked;
        out->online = s->online;
        snprintf(out->error, sizeof(out->error), "%s", s->online ? "" : s->error);
        out->total_bytes = s->total;
        out->free_bytes = s->avail;
    }
    pthread_mutex_unlock(&g_mtx);
}

int smbfs_kept_password(int slot, const smb_share_cfg_t *form, char *out, size_t out_size)
{
    char server[128], share[80], folder[128];
    int ok = 0;
    out[0] = '\0';
    if (slot < 0 || slot >= SMB_SHARES ||
        parse_address(form->address, server, sizeof(server), share, sizeof(share), folder, sizeof(folder))) return 0;
    pthread_mutex_lock(&g_mtx);
    const share_t *s = &g_share[slot];
    if (s->used && s->cfg.password[0] && !strcasecmp(s->server, server) && !strcmp(s->cfg.user, form->user)) {
        snprintf(out, out_size, "%s", s->cfg.password);
        ok = 1;
    }
    pthread_mutex_unlock(&g_mtx);
    return ok;
}

int smbfs_set(int slot, const smb_share_cfg_t *cfg, char *err, size_t err_size)
{
    share_t next;
    if (slot < 0 || slot >= SMB_SHARES) { snprintf(err, err_size, "there is no such place for a share"); return -1; }
    memset(&next, 0, sizeof(next));
    if (cfg && (!text_ok(cfg->user) || !text_ok(cfg->password) || adopt(&next, cfg))) {
        snprintf(err, err_size, "write the address as \\\\PC\\Share or \\\\192.168.1.10\\Share\\Folder");
        return -1;
    }
    if (g_busy && g_busy()) { snprintf(err, err_size, "a dump or a move is running - wait for it to finish"); return -1; }

    share_t *s = &g_share[slot];
    pthread_mutex_lock(&g_mtx);
    s->cfg = next.cfg;
    memcpy(s->server, next.server, sizeof(s->server));
    memcpy(s->share, next.share, sizeof(s->share));
    memcpy(s->folder, next.folder, sizeof(s->folder));
    s->used = cfg != NULL;
    s->checked = s->online = s->lost = 0;
    s->error[0] = '\0';
    s->total = s->avail = 0;
    s->epoch++;
    int saved = store();
    pthread_mutex_unlock(&g_mtx);

    for (int k = 0; k < CONNS; k++) {       /* the old connections go */
        pthread_mutex_lock(&s->conn[k].mtx);
        hang_up(&s->conn[k]);
        pthread_mutex_unlock(&s->conn[k].mtx);
    }
    pthread_mutex_lock(&g_mtx);
    pthread_cond_broadcast(&g_wake);
    pthread_mutex_unlock(&g_mtx);
    if (saved) { snprintf(err, err_size, "it works until the dumper is started again: %s cannot be written", g_store); return -1; }
    return 0;
}

int smbfs_test(const smb_share_cfg_t *cfg, char *err, size_t err_size)
{
    char server[128], share[80], folder[128], path[192], back[8] = "";
    int rc;
    if (parse_address(cfg->address, server, sizeof(server), share, sizeof(share), folder, sizeof(folder)) ||
        !text_ok(cfg->user) || !text_ok(cfg->password)) {
        snprintf(err, err_size, "write the address as \\\\PC\\Share or \\\\192.168.1.10\\Share\\Folder");
        return -1;
    }
    struct smb2_context *ctx = dial(cfg, server, share, &rc, err, err_size);
    if (!ctx) return -1;

    struct smb2_stat_64 st;
    if (folder[0] && ((rc = smb2_stat(ctx, folder, &st)) < 0 || st.smb2_type != SMB2_TYPE_DIRECTORY)) {
        snprintf(err, err_size, "connected, but the share has no folder \"%s\"", folder);
        smb2_destroy_context(ctx);
        return -1;
    }
    snprintf(path, sizeof(path), "%s%s.ps5-app-dumper.test", folder, folder[0] ? "/" : "");
    struct smb2fh *fh = open_rw(ctx, path, O_WRONLY | O_CREAT | O_TRUNC);
    rc = fh ? smb2_fstat(ctx, fh, &st) : last_error(ctx);
    if (rc >= 0) rc = smb2_pwrite(ctx, fh, (const uint8_t *)"dumper", 6, 0);
    if (fh && smb2_close(ctx, fh) < 0 && rc >= 0) rc = -EIO;
    if (rc == 6) {
        rc = (fh = smb2_open(ctx, path, O_RDONLY)) ? smb2_pread(ctx, fh, (uint8_t *)back, 6, 0) : last_error(ctx);
        if (fh) smb2_close(ctx, fh);
        if (rc == 6 && memcmp(back, "dumper", 6)) rc = -EIO;
    }
    int gone = fh ? smb2_unlink(ctx, path) : 0;
    if (rc != 6)
        snprintf(err, err_size, rc == -EACCES ? "connected, but this user may not write there" : "connected, but writing a file failed (errno %d)", -rc);
    else if (gone < 0)
        snprintf(err, err_size, "connected and written, but this user may not delete files there");
    smb2_disconnect_share(ctx);
    smb2_destroy_context(ctx);
    return rc == 6 && gone >= 0 ? 0 : -1;
}
