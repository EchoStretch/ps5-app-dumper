/* A stand-in for libsmb2: the "server" is a folder, and connections break when
   a test says so. Like the real one it loses open files with a connection. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include "fake_smb2.h"
#include "webhb.h"

int fake_connects, fake_ops, fake_overlaps;
_Atomic int fake_break_every, fake_short;
_Atomic double fake_down_until;

struct smb2fh { struct smb2fh *next; int fd, can_read; char path[2048]; struct smb2fh *all; };

/* Like a real server: a file opened for writing alone may not even be asked
   for its size, and one that is open cannot be deleted or renamed. */
static pthread_mutex_t all_mtx = PTHREAD_MUTEX_INITIALIZER;
static struct smb2fh *all;
static void add(struct smb2fh *f) { pthread_mutex_lock(&all_mtx); f->all = all; all = f; pthread_mutex_unlock(&all_mtx); }
static void drop(struct smb2fh *f)
{ pthread_mutex_lock(&all_mtx); struct smb2fh **p = &all; while (*p != f) p = &(*p)->all; *p = f->all; pthread_mutex_unlock(&all_mtx); }
static int in_use(const char *path)
{ pthread_mutex_lock(&all_mtx); struct smb2fh *f = all; while (f && strcmp(f->path, path)) f = f->all; pthread_mutex_unlock(&all_mtx); return f != NULL; }
struct smb2dir { DIR *d; struct smb2dirent e; char path[2048]; };
struct smb2_context { char root[512], user[80], pass[130], err[100]; int nt, broken, busy; struct smb2fh *fhs; };

double fake_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

/* the wrapped calls must not be used in here: plain system calls by other names */
int __real_open(const char *, int, ...); int __real_close(int);
ssize_t __real_pread(int, void *, size_t, off_t); ssize_t __real_pwrite(int, const void *, size_t, off_t);
int __real_stat(const char *, struct stat *); int __real_fstat(int, struct stat *);
int __real_mkdir(const char *, mode_t); int __real_rmdir(const char *); int __real_unlink(const char *);
int __real_rename(const char *, const char *); DIR *__real_opendir(const char *);
struct dirent *__real_readdir(DIR *); int __real_closedir(DIR *); int __real_ftruncate(int, off_t);

static int enter(struct smb2_context *c)
{
    if (__atomic_fetch_add(&c->busy, 1, __ATOMIC_SEQ_CST)) __atomic_fetch_add(&fake_overlaps, 1, __ATOMIC_SEQ_CST);
    int n = __atomic_add_fetch(&fake_ops, 1, __ATOMIC_SEQ_CST);
    if (fake_now() < fake_down_until || (fake_break_every && n % fake_break_every == 0)) c->broken = 1;
    return c->broken ? -1 : 0;
}
static int leave(struct smb2_context *c, int rc) { __atomic_fetch_sub(&c->busy, 1, __ATOMIC_SEQ_CST); return rc; }
#define BEGIN if (enter(c)) return leave(c, -1)
#define DONE(x) return leave(c, (x) < 0 ? -errno : 0)
static const char *at(struct smb2_context *c, const char *p, char *b) { snprintf(b, 2048, "%s/%s", c->root, p); return b; }
#define P(p) at(c, p, (char[2048]){0})

struct smb2_context *smb2_init_context(void) { return calloc(1, sizeof(struct smb2_context)); }
void smb2_destroy_context(struct smb2_context *c)
{
    while (c->fhs) { struct smb2fh *f = c->fhs; c->fhs = f->next; drop(f); __real_close(f->fd); memset(f, 0x5a, sizeof(*f)); free(f); }
    free(c);
}
void smb2_set_timeout(struct smb2_context *c, int s) { (void)c; (void)s; }
void smb2_set_user(struct smb2_context *c, const char *s) { snprintf(c->user, sizeof(c->user), "%s", s); }
void smb2_set_password(struct smb2_context *c, const char *s) { snprintf(c->pass, sizeof(c->pass), "%s", s); }
void smb2_set_domain(struct smb2_context *c, const char *s) { (void)c; (void)s; }
void smb2_set_workstation(struct smb2_context *c, const char *s) { (void)c; (void)s; }
const char *smb2_get_error(struct smb2_context *c) { return c->err; }
int smb2_get_nterror(struct smb2_context *c) { return c->nt; }
int nterror_to_errno(uint32_t s) { return (int)s; }
uint32_t smb2_get_max_read_size(struct smb2_context *c) { (void)c; return 1 << 20; }
uint32_t smb2_get_max_write_size(struct smb2_context *c) { (void)c; return 1 << 20; }
int smb2_connect_share(struct smb2_context *c, const char *server, const char *share, const char *user)
{
    struct stat st;
    __atomic_fetch_add(&fake_connects, 1, __ATOMIC_SEQ_CST);
    if (fake_now() < fake_down_until) { strcpy(c->err, "no route"); return -EHOSTUNREACH; }
    if (strcmp(server, "fake") || strcmp(user, "me") || strcmp(c->pass, "secret")) { strcpy(c->err, "Logon failure"); return -ECONNREFUSED; }
    snprintf(c->root, sizeof(c->root), "server/%s", share);
    if (__real_stat(c->root, &st)) { strcpy(c->err, "Bad network name"); return -ENOENT; }
    return 0;
}
int smb2_disconnect_share(struct smb2_context *c) { (void)c; return 0; }

static void conv(const struct stat *a, struct smb2_stat_64 *b)
{
    memset(b, 0, sizeof(*b));
    b->smb2_type = S_ISDIR(a->st_mode) ? SMB2_TYPE_DIRECTORY : SMB2_TYPE_FILE;
    b->smb2_size = (uint64_t)a->st_size;
}
struct smb2fh *smb2_open(struct smb2_context *c, const char *p, int flags)
{
    struct smb2fh *f = NULL;
    c->nt = 0;
    if (enter(c)) { leave(c, 0); return NULL; }
    int fd = __real_open(P(p), flags, 0644);
    if (fd < 0) c->nt = errno;
    else { f = malloc(sizeof(*f)); f->fd = fd; f->can_read = (flags & O_ACCMODE) != O_WRONLY; at(c, p, f->path); add(f); f->next = c->fhs; c->fhs = f; }
    leave(c, 0);
    return f;
}
int smb2_close(struct smb2_context *c, struct smb2fh *f)
{
    BEGIN;
    struct smb2fh **p = &c->fhs;
    while (*p && *p != f) p = &(*p)->next;
    if (!*p) abort();           /* a handle of another connection */
    *p = f->next;
    drop(f);
    __real_close(f->fd);
    free(f);
    return leave(c, 0);
}
static void known(struct smb2_context *c, struct smb2fh *f) { struct smb2fh *p = c->fhs; while (p && p != f) p = p->next; if (!p) abort(); }
int smb2_pread(struct smb2_context *c, struct smb2fh *f, uint8_t *b, uint32_t n, uint64_t off)
{
    BEGIN; known(c, f);
    if (!f->can_read) return leave(c, -EACCES);
    if (fake_short && n > 5000) n = n / 3;
    ssize_t r = __real_pread(f->fd, b, n, (off_t)off);
    return leave(c, r < 0 ? -errno : (int)r);
}
int smb2_pwrite(struct smb2_context *c, struct smb2fh *f, const uint8_t *b, uint32_t n, uint64_t off)
{
    if (enter(c)) {             /* half of it may have arrived all the same */
        struct smb2fh *p = c->fhs;
        while (p && p != f) p = p->next;
        if (p) (void)!__real_pwrite(f->fd, b, n / 2, (off_t)off);
        return leave(c, -1);
    }
    known(c, f);
    if (fake_short && n > 5000) n = n / 3;
    ssize_t r = __real_pwrite(f->fd, b, n, (off_t)off);
    return leave(c, r < 0 ? -errno : (int)r);
}
int smb2_fsync(struct smb2_context *c, struct smb2fh *f) { BEGIN; known(c, f); return leave(c, 0); }
int smb2_ftruncate(struct smb2_context *c, struct smb2fh *f, uint64_t n) { BEGIN; known(c, f); DONE(__real_ftruncate(f->fd, (off_t)n)); }
int smb2_fstat(struct smb2_context *c, struct smb2fh *f, struct smb2_stat_64 *o)
{ struct stat st; BEGIN; known(c, f); if (!f->can_read) return leave(c, -EACCES); int r = __real_fstat(f->fd, &st); conv(&st, o); DONE(r); }
int smb2_stat(struct smb2_context *c, const char *p, struct smb2_stat_64 *o)
{ struct stat st; memset(&st, 0, sizeof(st)); BEGIN; int r = __real_stat(P(p), &st); conv(&st, o); DONE(r); }
int smb2_statvfs(struct smb2_context *c, const char *p, struct smb2_statvfs *v)
{ struct stat st; BEGIN; if (__real_stat(P(p), &st)) return leave(c, -ENOENT);
  v->f_bsize = 4096; v->f_blocks = 1 << 28; v->f_bavail = v->f_bfree = 1 << 27; return leave(c, 0); }
int smb2_mkdir(struct smb2_context *c, const char *p) { BEGIN; DONE(__real_mkdir(P(p), 0755)); }
int smb2_rmdir(struct smb2_context *c, const char *p) { BEGIN; DONE(__real_rmdir(P(p))); }
int smb2_unlink(struct smb2_context *c, const char *p) { BEGIN; if (in_use(P(p))) return leave(c, -ETXTBSY); DONE(__real_unlink(P(p))); }
int smb2_rename(struct smb2_context *c, const char *a, const char *b)
{ struct stat st; BEGIN; if (in_use(P(a))) return leave(c, -ETXTBSY); if (!__real_stat(P(b), &st)) return leave(c, -EEXIST); DONE(__real_rename(P(a), P(b))); }
struct smb2dir *smb2_opendir(struct smb2_context *c, const char *p)
{
    c->nt = 0;
    if (enter(c)) { leave(c, 0); return NULL; }
    struct smb2dir *d = calloc(1, sizeof(*d));
    at(c, p, d->path);
    if (!(d->d = __real_opendir(d->path))) { c->nt = errno; free(d); d = NULL; }
    leave(c, 0);
    return d;
}
struct smb2dirent *smb2_readdir(struct smb2_context *c, struct smb2dir *d)
{
    (void)c;
    struct dirent *e = __real_readdir(d->d);
    if (!e) return NULL;
    char p[2400];
    struct stat st;
    snprintf(p, sizeof(p), "%s/%s", d->path, e->d_name);
    if (__real_stat(p, &st)) memset(&st, 0, sizeof(st));
    d->e.name = e->d_name;
    conv(&st, &d->e.st);
    return &d->e;
}
void smb2_closedir(struct smb2_context *c, struct smb2dir *d) { (void)c; __real_closedir(d->d); free(d); }

/* the drives; here, so that the calls in test.c go through the wrapper */
int target_scan(target_entry_t *o, int m) { (void)m; memset(o, 0, sizeof(*o)); strcpy(o->mount, "/data"); return 1; }
int target_is_known(const char *m) { return strcmp(m, "/data") ? -1 : 0; }
