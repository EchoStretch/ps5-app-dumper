#include <stdio.h>
#include <string.h>
#include "app_scan.h"
#include "dlc_mount.h"

int dlc_name_fits(const char *name, const char *mark)
{
    size_t len = strlen(name);
    if (len < 20 || len >= DLC_NAME_MAX) return 0;
    if (!strstr(name, mark)) return 0;
    return strcmp(name + len - 3, "-ac") == 0;
}

int dlc_is_picked(const char *name, const char *pick)
{
    if (!strcmp(name, pick)) return 1;
    const char *label = strstr(name, "_00-");
    const size_t len = strlen(pick);
    return label && len && !strncmp(label + 4, pick, len) && !strcmp(label + 4 + len, "-ac");
}

int dlc_split_picks(char *text, const char **out, int count, int max)
{
    for (char *p = text; *p; ) {
        char *dot = strchr(p, '.');
        if (dot) *dot = '\0';
        if (*p) {
            if (count >= max) return -1;
            out[count++] = p;
        }
        if (!dot) break;
        p = dot + 1;
    }
    return count;
}

/* The part of path below pfsmnt, when path is a folder right there. */
static const char *in_pfsmnt(const char *path)
{
    const size_t plen = strlen(SANDBOX_PATH "/");
    if (strncmp(path, SANDBOX_PATH "/", plen) != 0 || strchr(path + plen, '/')) return NULL;
    return path + plen;
}

const char *dlc_of_mount(const char *title_id, const char *from, const char *on)
{
    char mark[24], box[48];
    snprintf(mark, sizeof(mark), "-%s_00-", title_id);
    snprintf(box, sizeof(box), "/mnt/sandbox/%s_", title_id);
    const size_t blen = strlen(box);

    const char *name = in_pfsmnt(on);
    if (name && dlc_name_fits(name, mark)) return name;

    name = in_pfsmnt(from);
    if (name && !strncmp(on, box, blen) && strstr(on + blen, "/addcont") && dlc_name_fits(name, "_00-")) return name;
    return NULL;
}
