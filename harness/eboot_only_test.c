#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "eboot_only.h"

typedef struct {
    int copies;
    int decryptions;
    int fail_decrypt;
    int invalid_decrypt_output;
} callback_state_t;

static int write_all(int fd, const unsigned char *data, size_t size)
{
    while (size) {
        ssize_t n = write(fd, data, size);
        if (n <= 0) return -1;
        data += n;
        size -= (size_t)n;
    }
    return 0;
}

static int write_file(const char *path, const unsigned char *data, size_t size)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    int rc = write_all(fd, data, size);
    close(fd);
    return rc;
}

static int copy_plain(const char *src, const char *dst, void *opaque)
{
    callback_state_t *state = opaque;
    state->copies++;
    int in = open(src, O_RDONLY);
    int out = open(dst, O_WRONLY | O_TRUNC);
    if (in < 0 || out < 0) {
        if (in >= 0) close(in);
        if (out >= 0) close(out);
        return -1;
    }
    unsigned char buf[128];
    ssize_t n;
    int rc = 0;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        if (write_all(out, buf, (size_t)n) != 0) { rc = -1; break; }
    }
    if (n < 0) rc = -1;
    close(in);
    close(out);
    return rc;
}

static int decrypt_self(const char *src, const char *dst, void *opaque)
{
    (void)src;
    callback_state_t *state = opaque;
    state->decryptions++;
    if (state->fail_decrypt) return -1;

    unsigned char elf[64] = {0};
    if (!state->invalid_decrypt_output) {
        elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[4] = 2; elf[5] = 1; elf[6] = 1;
        elf[20] = 1; elf[52] = 64;
    }
    return write_file(dst, elf, sizeof(elf));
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
    assert(nx > 0 && nx == ny && memcmp(x, y, (size_t)nx) == 0);
}

static void test_output_path_contains_title_and_version(void)
{
    char path[128];
    assert(eboot_only_output_path("/mnt/usb0/Dumps", "PPSA38500", "01.002.001",
                                  path, sizeof(path)) == 0);
    assert(strcmp(path, "/mnt/usb0/Dumps/PPSA38500-01.002.001-eboot.bin") == 0);
}

static void test_output_path_omits_unknown_version(void)
{
    char path[128];
    assert(eboot_only_output_path("/mnt/usb0/Dumps", "PPSA38500", "",
                                  path, sizeof(path)) == 0);
    assert(strcmp(path, "/mnt/usb0/Dumps/PPSA38500-eboot.bin") == 0);
}

static void test_output_path_rejects_unsafe_components(void)
{
    char path[128];
    assert(eboot_only_output_path("/mnt/usb0/Dumps", "PPSA/8500", "01.002.001",
                                  path, sizeof(path)) != 0);
    assert(eboot_only_output_path("/mnt/usb0/Dumps", "PPSA38500", "../outside",
                                  path, sizeof(path)) != 0);
}

static void test_output_path_rejects_small_buffer(void)
{
    char path[8];
    assert(eboot_only_output_path("/mnt/usb0/Dumps", "PPSA38500", "01.002.001",
                                  path, sizeof(path)) != 0);
}

static void test_truncated_elf_is_rejected_without_overwrite(void)
{
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = ".";
    snprintf(dir, sizeof(dir), "%s/eboot-only-test-XXXXXX", tmp);
    assert(mkdtemp(dir));
    char src[640], dst[640];
    snprintf(src, sizeof(src), "%s/source-eboot.bin", dir);
    snprintf(dst, sizeof(dst), "%s/PPSA38500-01.002.001-eboot.bin", dir);
    const unsigned char truncated_elf[] = {0x7f, 'E', 'L', 'F', 2, 1};
    const unsigned char existing[] = {'k', 'e', 'e', 'p'};
    assert(write_file(src, truncated_elf, sizeof(truncated_elf)) == 0);
    assert(write_file(dst, existing, sizeof(existing)) == 0);
    callback_state_t state = {0};

    assert(eboot_only_dump_file(src, dst, copy_plain, decrypt_self, &state) != 0);
    assert(state.copies == 0 && state.decryptions == 0);
    int fd = open(dst, O_RDONLY);
    assert(fd >= 0);
    unsigned char actual[sizeof(existing)];
    assert(read(fd, actual, sizeof(actual)) == (ssize_t)sizeof(actual));
    close(fd);
    assert(memcmp(actual, existing, sizeof(existing)) == 0);
    unlink(src); unlink(dst); rmdir(dir);
}

static void test_plain_elf_copies_only_eboot(void)
{
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = ".";
    snprintf(dir, sizeof(dir), "%s/eboot-only-test-XXXXXX", tmp);
    assert(mkdtemp(dir));
    char src[640], dst[640];
    snprintf(src, sizeof(src), "%s/source-eboot.bin", dir);
    snprintf(dst, sizeof(dst), "%s/PPSA38500-01.002.001-eboot.bin", dir);
    unsigned char elf[64];
    make_elf(elf);
    assert(write_file(src, elf, sizeof(elf)) == 0);
    callback_state_t state = {0};

    assert(eboot_only_dump_file(src, dst, copy_plain, decrypt_self, &state) == 0);
    assert(state.copies == 1 && state.decryptions == 0);
    assert_same_file(src, dst);
    unlink(src); unlink(dst); rmdir(dir);
}

static void test_self_is_decrypted_to_plain_elf(void)
{
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = ".";
    snprintf(dir, sizeof(dir), "%s/eboot-only-test-XXXXXX", tmp);
    assert(mkdtemp(dir));
    char src[640], dst[640];
    snprintf(src, sizeof(src), "%s/source-eboot.bin", dir);
    snprintf(dst, sizeof(dst), "%s/PPSA38500-01.002.001-eboot.bin", dir);
    const unsigned char self[] = { 'S', 'C', 'E', 0, 1, 2, 3, 4 };
    assert(write_file(src, self, sizeof(self)) == 0);
    callback_state_t state = {0};

    assert(eboot_only_dump_file(src, dst, copy_plain, decrypt_self, &state) == 0);
    assert(state.copies == 0 && state.decryptions == 1);
    int fd = open(dst, O_RDONLY);
    assert(fd >= 0);
    unsigned char elf[6];
    assert(read(fd, elf, sizeof(elf)) == (ssize_t)sizeof(elf));
    close(fd);
    assert(elf[0] == 0x7f && elf[1] == 'E' && elf[2] == 'L' && elf[3] == 'F');
    assert(elf[4] == 2 && elf[5] == 1);
    unlink(src); unlink(dst); rmdir(dir);
}

static void test_decryption_failure_leaves_no_output(void)
{
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = ".";
    snprintf(dir, sizeof(dir), "%s/eboot-only-test-XXXXXX", tmp);
    assert(mkdtemp(dir));
    char src[640], dst[640];
    snprintf(src, sizeof(src), "%s/source-eboot.bin", dir);
    snprintf(dst, sizeof(dst), "%s/PPSA38500-01.002.001-eboot.bin", dir);
    const unsigned char self[] = { 'S', 'C', 'E', 0, 1, 2, 3, 4 };
    assert(write_file(src, self, sizeof(self)) == 0);
    callback_state_t state = {.fail_decrypt = 1};

    assert(eboot_only_dump_file(src, dst, copy_plain, decrypt_self, &state) != 0);
    assert(state.copies == 0 && state.decryptions == 1);
    assert(access(dst, F_OK) != 0 && errno == ENOENT);
    unlink(src); rmdir(dir);
}

static void test_non_elf_decryption_output_is_rejected(void)
{
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = ".";
    snprintf(dir, sizeof(dir), "%s/eboot-only-test-XXXXXX", tmp);
    assert(mkdtemp(dir));
    char src[640], dst[640];
    snprintf(src, sizeof(src), "%s/source-eboot.bin", dir);
    snprintf(dst, sizeof(dst), "%s/PPSA38500-01.002.001-eboot.bin", dir);
    const unsigned char self[] = { 'S', 'C', 'E', 0, 1, 2, 3, 4 };
    assert(write_file(src, self, sizeof(self)) == 0);
    callback_state_t state = {.invalid_decrypt_output = 1};

    assert(eboot_only_dump_file(src, dst, copy_plain, decrypt_self, &state) != 0);
    assert(access(dst, F_OK) != 0 && errno == ENOENT);
    unlink(src); rmdir(dir);
}

int main(void)
{
    test_output_path_contains_title_and_version();
    test_output_path_omits_unknown_version();
    test_output_path_rejects_unsafe_components();
    test_output_path_rejects_small_buffer();
    test_truncated_elf_is_rejected_without_overwrite();
    test_plain_elf_copies_only_eboot();
    test_self_is_decrypted_to_plain_elf();
    test_decryption_failure_leaves_no_output();
    test_non_elf_decryption_output_is_rejected();
    puts("eboot-only tests passed");
    return 0;
}
