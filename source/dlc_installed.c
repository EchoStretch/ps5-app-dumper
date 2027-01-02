/* The DLC a console has, mounted or not. A game mounts those with files only
   when it wants to read them, some in one part of it alone, and never one
   without. Which of the two a DLC is shows in the size of its image, that the
   package names in the clear: the image of one without files is as small as
   they get. Seen with World of Final Fantasy, Saints Row (without) and Kingdom
   Hearts, Megadimension Neptunia VII, Sonic Origins, Fallout 4 (with). */
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "dlc_installed.h"
#include "dlc_mount.h"

#ifndef ADDCONT_ROOTS       /* the tests have their own */
#define ADDCONT_ROOTS "/user/addcont", "/mnt/ext0/user/addcont", "/mnt/ext1/user/addcont"
#endif
#define PS4_NO_FILES 0x80000    /* bytes */
#define PS5_NO_FILES 3          /* blocks of 64 KB */

static uint64_t num(const unsigned char *b, int size, int big)
{
    uint64_t v = 0;
    for (int i = 0; i < size; i++) v = v << 8 | b[big ? i : size - 1 - i];
    return v;
}

int dlc_installed_read(const char *pkg, dlc_installed_t *out)
{
    unsigned char head[0x430], cnt[0x80];
    const unsigned char *c = head;
    int ok = 0;
    int fd = open(pkg, O_RDONLY);
    if (fd < 0) return -1;
    if (pread(fd, head, sizeof(head), 0) == (ssize_t)sizeof(head)) {
        if (!memcmp(head, "\x7f" "CNT", 4)) {
            out->room = num(head + 0x418, 8, 1);
            out->empty = out->room <= PS4_NO_FILES;
            ok = num(head + 0x74, 4, 1) == 0x1B;
        } else if (!memcmp(head, "\x7f" "FIH", 4)) {
            const uint64_t blocks = num(head + 0x90, 4, 0);
            out->room = blocks << 16;
            out->empty = blocks <= PS5_NO_FILES;
            c = cnt;
            ok = pread(fd, cnt, sizeof(cnt), (off_t)num(head + 0x58, 8, 0)) == (ssize_t)sizeof(cnt) &&
                 !memcmp(cnt, "\x7f" "CNT", 4) && num(cnt + 0x74, 4, 1) == 0x21;
        }
    }
    close(fd);
    if (!ok) return -1;
    snprintf(out->name, sizeof(out->name), "%.36s-ac", (const char *)c + 0x40);
    if (strlen(out->name) != 39 || !dlc_name_fits(out->name, "_00-") || strchr(out->name, '/')) out->name[0] = '\0';
    return 0;
}

int dlc_package_id(const char *pkg, char out[37])
{
    unsigned char head[0x64];
    int fd = open(pkg, O_RDONLY);
    if (fd < 0) return -1;
    int ok = pread(fd, head, sizeof(head), 0) == (ssize_t)sizeof(head);
    if (ok && !memcmp(head, "\x7f" "FIH", 4))
        ok = pread(fd, head, sizeof(head), (off_t)num(head + 0x58, 8, 0)) == (ssize_t)sizeof(head);
    close(fd);
    if (!ok || memcmp(head, "\x7f" "CNT", 4) || memchr(head + 0x40, 0, 36) || memchr(head + 0x40, '/', 36)) return -1;
    memcpy(out, head + 0x40, 36);
    out[36] = '\0';
    return 0;
}

int dlc_installed(const char *title_id, dlc_installed_t *out, int max)
{
    static const char *const roots[] = { ADDCONT_ROOTS };
    int n = 0;
    for (size_t r = 0; r < sizeof(roots) / sizeof(roots[0]); r++) {
        char dir[160], pkg[256];
        snprintf(dir, sizeof(dir), "%s/%s", roots[r], title_id);
        DIR *d = opendir(dir);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d)) && n < max) {
            char label[17];
            int seen = strlen(e->d_name) != sizeof(label) - 1;
            snprintf(label, sizeof(label), "%.16s", e->d_name);
            for (int i = 0; i < n && !seen; i++) seen = !strcmp(out[i].label, label);
            if (seen) continue;
            memset(&out[n], 0, sizeof(out[n]));
            snprintf(pkg, sizeof(pkg), "%s/%s/ac.pkg", dir, label);
            if (dlc_installed_read(pkg, &out[n]) != 0) continue;
            snprintf(out[n].label, sizeof(out[n].label), "%s", label);
            n++;
        }
        closedir(d);
    }
    return n;
}

int dlc_installed_mounted(const dlc_installed_t *dlc, const app_entry_t *app)
{
    for (int i = 0; i < app->dlc_count; i++)
        if (dlc_is_picked(app->dlc[i], dlc->label)) return 1;
    return 0;
}
