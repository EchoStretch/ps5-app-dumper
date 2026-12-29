/* The dumper's own copy and checksum code over source/smbfs.c, with a fake
   libsmb2 behind it. Run by "make -C tests/smbfs". */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include "fake_smb2.h"
#include "smbfs.h"
#include "sums.h"
#include "utils.h"

int g_enable_logging = 1;
char g_log_path[512] = "log.txt";
static int busy, failed;
static int is_busy(void) { return busy; }
int write_log(const char *p, const char *fmt, ...)
{ va_list a; FILE *f = fopen(p, "a"); va_start(a, fmt); if (f) { vfprintf(f, fmt, a); fputc('\n', f); fclose(f); } va_end(a); return 0; }
void printf_notification(const char *f, ...) { (void)f; }
void printf_notification_quiet(const char *f, ...) { (void)f; }
const char *get_app_data_path(void) { return ""; }
int playgo_skip(const char *p) { (void)p; return 0; }
void mkdirs(const char *path)
{ char t[512]; snprintf(t, sizeof(t), "%s", path); for (char *p = t + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(t, 0777); *p = '/'; } mkdir(t, 0777); }

#define OK(x) do { int ok_ = !!(x); if (!ok_) { failed++; printf("FAILED line %d: %s (errno %d)\n", __LINE__, #x, errno); } } while (0)
static void step(const char *w, int a, int b) { (void)w; (void)a; (void)b; }
static int sh(const char *c) { return system(c); }
static void put(const char *p, const char *t) { int f = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644); OK(f >= 0 && write(f, t, strlen(t)) == (ssize_t)strlen(t)); OK(close(f) == 0); }
static int has(const char *p, const char *t)
{ char b[256] = ""; int f = open(p, O_RDONLY); if (f < 0) return 0; ssize_t n = read(f, b, 255); close(f); return n == (ssize_t)strlen(t) && !memcmp(b, t, (size_t)n); }

static void dump(const char *name, int expect)
{
    char dst[128], cmd[400];
    snprintf(dst, sizeof(dst), "/mnt/smb2/homebrew/%s", name);
    copy_failed_count = copy_stalled = 0;
    clear_abort();
    sums_reset(1);
    double t = fake_now();
    copy_dir_recursive_tracked("src", dst);
    int n = sums_write("/mnt/smb2/homebrew", step);
    snprintf(cmd, sizeof(cmd), "diff -r src server/Games/sub/homebrew/%s >/dev/null", name);
    int same = sh(cmd) == 0;
    printf("%-22s %.1f s, %d listed, %d failed, stalled %d, %s\n", name, fake_now() - t, n, copy_failed_count, copy_stalled, same ? "identical" : "different");
    OK(!copy_stalled);
    OK(same == expect);
    OK((copy_failed_count == 0) == expect);
    if (expect) {
        snprintf(cmd, sizeof(cmd), "cd server/Games/sub/homebrew/%s && grep -v '^#' ../%s*sha256* | sha256sum -c --quiet", name, name);
        OK(sh(cmd) == 0);
    }
}

int main(void)
{
    char err[200];
    struct stat st;
    smb_share_cfg_t c = { "\\\\fake\\Games\\sub\\", "me", "secret" };
    smb_share_info_t in;
    int fd;
    target_entry_t t[16];

    setvbuf(stdout, NULL, _IONBF, 0);
    smbfs_init("conf/smb.ini", is_busy);
    copy_target_gone = smbfs_gone;
    OK(smbfs_slot("/mnt/smb") == 0 && smbfs_slot("/mnt/smb0/x") == 1 && smbfs_slot("/mnt/smb6") == 7);
    OK(smbfs_slot("/mnt/smb7") < 0 && smbfs_slot("/mnt/smbx") < 0 && smbfs_slot("/mnt/usb0") < 0 && smbfs_slot("/mnt/smb00") < 0);
    OK(mkdir("/mnt/smb2/x", 0777) < 0 && errno == ENOENT);      /* not set up: never on the console instead */
    OK(open("/mnt/smb2/x", O_WRONLY | O_CREAT, 0644) < 0);

    /* settings */
    OK(smbfs_test(&c, err, sizeof(err)) == 0);
    OK(access("server/Games/sub/.ps5-app-dumper.test", F_OK) < 0);
    strcpy(c.password, "wrong"); OK(smbfs_test(&c, err, sizeof(err)) < 0 && strstr(err, "Logon")); strcpy(c.password, "secret");
    strcpy(c.address, "fake"); OK(smbfs_set(3, &c, err, sizeof(err)) < 0);
    strcpy(c.address, "//fake/Games/../x"); OK(smbfs_set(3, &c, err, sizeof(err)) < 0);
    strcpy(c.address, "smb://fake/Games/none"); OK(smbfs_test(&c, err, sizeof(err)) < 0 && strstr(err, "no folder"));
    strcpy(c.address, "smb://fake/Games/sub"); OK(smbfs_set(3, &c, err, sizeof(err)) == 0);
    smbfs_settle(5);
    smbfs_info(3, &in);
    OK(in.online && in.has_password && !strcmp(in.mount, "/mnt/smb2") && !strcmp(in.address, "//fake/Games/sub"));
    OK(stat("conf/smb.ini", &st) == 0 && (st.st_mode & 0777) == 0600);
    OK(target_scan(t, 16) == 2 && !strcmp(t[1].mount, "/mnt/smb2") && !strcmp(t[1].fs, "smb") && t[1].free_bytes == 1ull << 39);
    OK(target_scan(t, 1) == 1);
    OK(target_is_known("/mnt/smb2") == 0 && target_is_known("/mnt/smb") < 0 && target_is_known("/mnt/smb2/") < 0 && target_is_known("/data") == 0);
    char kept[130];
    OK(smbfs_kept_password(3, &c, kept, sizeof(kept)) && !strcmp(kept, "secret"));
    smb_share_cfg_t evil = c; strcpy(evil.address, "//evil/Games/sub"); evil.password[0] = 0;
    OK(!smbfs_kept_password(3, &evil, kept, sizeof(kept)) && !kept[0]);

    /* file calls */
    OK(mkdir("/mnt/smb2/d", 0777) == 0);
    OK(mkdir("/mnt/smb2/d", 0777) < 0 && errno == EEXIST);
    put("/mnt/smb2/d/a", "one"); put("/mnt/smb2/d/b", "two!");
    OK(rename("/mnt/smb2/d/a", "/mnt/smb2//d/b") == 0 && has("/mnt/smb2/d/b", "one") && has("server/Games/sub/d/b", "one"));
    OK(stat("/mnt/smb2/d/a", &st) < 0 && errno == ENOENT);
    OK(rename("/mnt/smb2/d/b", "local") < 0 && errno == EXDEV);
    OK(stat("/mnt/smb2/d/b", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 3);
    OK(stat("/mnt/smb2/d/../../x", &st) < 0);
    DIR *d = opendir("/mnt/smb2/d"), *local = opendir("src"); struct dirent *e; int n = 0;
    while (d && (e = readdir(d))) { n++; OK(!strcmp(e->d_name, "b") && e->d_type == DT_REG); }
    OK(n == 1 && local && readdir(local)); OK(closedir(d) == 0 && closedir(local) == 0);
    FILE *f = fopen("/mnt/smb2/d/i.json", "w"); OK(f != NULL); if (!f) return 1;
    fprintf(f, "{\"a\": %d}\n", 7);
    OK(fflush(f) == 0 && fsync(fileno(f)) == 0 && fclose(f) == 0);
    char line[64] = ""; f = fopen("/mnt/smb2/d/i.json", "r"); OK(f && fgets(line, 64, f) && !strcmp(line, "{\"a\": 7}\n")); if (f) fclose(f);
    for (int i = 0; i < 3; i++) { f = fopen("/mnt/smb2/d/log", "a"); OK(f != NULL); if (f) { fprintf(f, "%d\n", i); OK(fclose(f) == 0); } }
    OK(has("/mnt/smb2/d/log", "0\n1\n2\n") && unlink("/mnt/smb2/d/log") == 0);
    fd = open("/mnt/smb2/d/u", O_WRONLY | O_CREAT, 0644); OK(fd >= 0 && fstat(fd, &st) == 0 && unlink("/mnt/smb2/d/u") < 0);
    OK(close(fd) == 0 && unlink("/mnt/smb2/d/u") == 0);
    OK(!fopen("/mnt/smb2/d/none", "r") && errno == ENOENT);
    fd = open("/mnt/smb2/d/map", O_RDWR | O_CREAT, 0644);
    char *z = calloc(1, 200000); memset(z, 'x', 200000); OK(write(fd, z, 200000) == 200000); free(z);
    OK(lseek(fd, 0, SEEK_END) == 200000 && fstat(fd, &st) == 0 && st.st_size == 200000);
    char *m = mmap(NULL, 200000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); OK(m != MAP_FAILED && m[150000] == 'x');
    m[150000] = 'Y'; OK(munmap(m, 200000) == 0); char y = 0; OK(pread(fd, &y, 1, 150000) == 1 && y == 'Y');
    OK(ftruncate(fd, 10) == 0 && lseek(fd, 0, SEEK_END) == 10); close(fd); OK(close(fd) < 0);
    struct statfs sf; OK(statfs("/mnt/smb2/d", &sf) == 0 && (uint64_t)sf.f_bavail * sf.f_bsize == 1ull << 39);
    OK(unlink("/mnt/smb2/d/map") == 0 && unlink("/mnt/smb2/d/b") == 0 && unlink("/mnt/smb2/d/i.json") == 0 && rmdir("/mnt/smb2/d") == 0);

    /* whole dumps */
    busy = 1;
    OK(smbfs_set(3, NULL, err, sizeof(err)) < 0);
    dump("plain", 1);
    fake_short = 1; dump("short-transfers", 1); fake_short = 0;
    fake_break_every = 37; dump("breaks-often", 1); fake_break_every = 0;
    fake_down_until = fake_now() + 4; dump("away-for-4s", 1);
    copy_dir_recursive_tracked("/mnt/smb2/homebrew/plain", "back"); OK(sh("diff -r src back") == 0);     /* a move to a drive */
    fake_down_until = fake_now() + 1000; dump("gone-for-good", 0); OK(smbfs_gone("/mnt/smb2/x"));
    fake_down_until = 0; sleep(3); OK(!smbfs_gone("/mnt/smb2/x"));     /* the watcher found it again */
    dump("after-that", 1);
    busy = 0;
    OK(fake_overlaps == 0);
    OK(smbfs_set(3, NULL, err, sizeof(err)) == 0 && target_is_known("/mnt/smb2") < 0);
    OK(sh("ls -A conf | grep -v '^smb.ini$'") != 0);       /* no temporary files left */
    printf("%d connections, %d requests, %s\n", fake_connects, fake_ops, failed ? "FAILED" : "all good");
    return failed != 0;
}
