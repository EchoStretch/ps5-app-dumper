#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ps5_dumper.h"
#include "selfpager.h"
#include "utils.h"

size_t folder_size_current;
size_t total_bytes_copied;
char current_copied[256];
time_t copy_start_time;
char g_log_path[512] = "/dev/null";

static int decrypt_calls;
static int decrypt_mode;

int abort_requested(void) { return 0; }

int write_log(const char *path, const char *fmt, ...)
{
    (void)path;
    (void)fmt;
    return 0;
}

static int copy_bytes(const char *src, const char *dst)
{
    int in = open(src, O_RDONLY);
    int out = open(dst, O_WRONLY | O_TRUNC);
    if (in < 0 || out < 0) {
        if (in >= 0) close(in);
        if (out >= 0) close(out);
        return -1;
    }
    char buf[128];
    ssize_t n;
    int rc = 0;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t w = write(out, buf + off, (size_t)n - off);
            if (w <= 0) { rc = -1; break; }
            off += (size_t)w;
            total_bytes_copied += (size_t)w;
        }
        if (rc != 0) break;
    }
    if (n < 0) rc = -1;
    if (fsync(out) != 0) rc = -1;
    close(in);
    close(out);
    return rc;
}

int copy_file_track(const char *src, const char *dst)
{
    return copy_bytes(src, dst);
}

int decrypt_self(int input_file_fd, char **out_data, uint64_t *out_size)
{
    (void)input_file_fd;
    decrypt_calls++;
    *out_data = NULL;
    *out_size = 0;
    if (decrypt_mode == 1) return DECRYPT_ERROR_INTERNAL;

    size_t size = 64;
    unsigned char *elf = mmap(NULL, size, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (elf == MAP_FAILED) return DECRYPT_ERROR_INTERNAL;
    memset(elf, 0, size);
    if (decrypt_mode != 2) {
        elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[4] = 2; elf[5] = 1; elf[6] = 1;
        elf[20] = 1; elf[52] = 64;
    }
    *out_data = (char *)elf;
    *out_size = size;
    return 0;
}

static int write_file(const char *path, const void *bytes, size_t size)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    const unsigned char *p = bytes;
    size_t left = size;
    while (left) {
        ssize_t n = write(fd, p, left);
        if (n <= 0) { close(fd); return -1; }
        p += n;
        left -= (size_t)n;
    }
    int rc = fsync(fd);
    if (close(fd) != 0) rc = -1;
    return rc;
}

static void make_elf(unsigned char elf[64])
{
    memset(elf, 0, 64);
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 2; elf[5] = 1; elf[6] = 1;
    elf[20] = 1; elf[52] = 64;
}

static void assert_same_file(const char *a, const char *b)
{
    unsigned char x[128], y[128];
    int fx = open(a, O_RDONLY), fy = open(b, O_RDONLY);
    assert(fx >= 0 && fy >= 0);
    ssize_t nx = read(fx, x, sizeof(x)), ny = read(fy, y, sizeof(y));
    close(fx); close(fy);
    assert(nx == 64 && ny == nx && memcmp(x, y, (size_t)nx) == 0);
}

int main(void)
{
    char root[] = "/tmp/ps5-eboot-test-XXXXXX";
    assert(mkdtemp(root));
    char sandbox[512], app[640], src[768], plain[768], self[768], bad[768], expected[768];
    snprintf(sandbox, sizeof(sandbox), "%s/sandbox", root);
    snprintf(app, sizeof(app), "%s/PPSA38500-app0", sandbox);
    assert(mkdir(sandbox, 0700) == 0);
    assert(mkdir(app, 0700) == 0);
    snprintf(src, sizeof(src), "%s/eboot.bin", app);
    snprintf(plain, sizeof(plain), "%s/plain-output.bin", root);
    snprintf(self, sizeof(self), "%s/self-output.bin", root);
    snprintf(bad, sizeof(bad), "%s/bad-output.bin", root);
    snprintf(expected, sizeof(expected), "%s/expected-elf.bin", root);

    unsigned char elf[64];
    make_elf(elf);
    assert(write_file(expected, elf, sizeof(elf)) == 0);
    assert(write_file(src, elf, sizeof(elf)) == 0);
    uint64_t size = 0;
    assert(ps5_eboot_source_size(sandbox, "PPSA38500-app0", &size) == 0);
    assert(size == sizeof(elf));
    assert(dump_ps5_ppsa_eboot_file(sandbox, "PPSA38500-app0", plain) == 0);
    assert_same_file(src, plain);
    assert(total_bytes_copied == sizeof(elf));

    const unsigned char self_blob[] = {'S', 'C', 'E', 0, 1, 2, 3, 4};
    assert(write_file(src, self_blob, sizeof(self_blob)) == 0);
    decrypt_mode = 0;
    assert(dump_ps5_ppsa_eboot_file(sandbox, "PPSA38500-app0", self) == 0);
    assert(decrypt_calls == 1);
    assert_same_file(self, expected);

    const unsigned char sentinel[] = {'k', 'e', 'e', 'p'};
    assert(write_file(bad, sentinel, sizeof(sentinel)) == 0);
    decrypt_mode = 1;
    assert(dump_ps5_ppsa_eboot_file(sandbox, "PPSA38500-app0", bad) != 0);
    int fd = open(bad, O_RDONLY);
    assert(fd >= 0);
    unsigned char actual[sizeof(sentinel)];
    assert(read(fd, actual, sizeof(actual)) == (ssize_t)sizeof(actual));
    close(fd);
    assert(memcmp(actual, sentinel, sizeof(sentinel)) == 0);
    assert(decrypt_calls == 2);

    decrypt_mode = 2;
    assert(dump_ps5_ppsa_eboot_file(sandbox, "PPSA38500-app0", bad) != 0);
    fd = open(bad, O_RDONLY);
    assert(fd >= 0);
    assert(read(fd, actual, sizeof(actual)) == (ssize_t)sizeof(actual));
    close(fd);
    assert(memcmp(actual, sentinel, sizeof(sentinel)) == 0);
    assert(decrypt_calls == 3);

    unlink(src); unlink(plain); unlink(self); unlink(bad); unlink(expected);
    rmdir(app); rmdir(sandbox); rmdir(root);
    puts("PS5 EBOOT integration tests passed (decrypt_self mocked)");
    return 0;
}
