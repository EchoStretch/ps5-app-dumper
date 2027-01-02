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

/* The entitlement keys of the DLC of a running game, asked for the way a PS5
   game would, which the console answers for a PS4 one too: a payload of its own, which source/dlc_keys.c hands to elfldr.

   How to ask in the game's place is from MangoScango's ps5-entitlement-dumper
   (https://github.com/MangoScango/ps5-entitlement-dumper, GPL-3.0). Only this
   process is made to look like the game, the game itself is not touched, and
   nothing gets mounted unless that is asked for.

   The title id comes from a file, on its first line. A second line may be
   "mount <label>" or "unmount <mount point>": one DLC is mounted for the game, or
   one that was mounted this way is put away. "MOUNTED <mount point>" and "OK 1"
   answer that. Else: the answer is a line for each DLC,
   "KEY <label> <package type> <download status> <32 hex digits>", with "-" for
   a key that is refused, then "OK <count>", or "ERR <why>". */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <ps5/kernel.h>

#include "dlc_keys.h"

#define MODULE_IPMI          0x8000001d
#define ENTITLEMENT_ACCESS   "/system/common/lib/libSceNpEntitlementAccess.sprx"
#define APP_CONTENT          "/system/common/lib/libSceAppContent.sprx"
#define ALREADY_INITIALIZED  0x817d0003u
#define INFO_SIZE            0x88
#define INFO_TITLE           16      /* app id (4), unknown (8), app type (4) */

typedef struct { char data[17], padding[3]; } label_t;
typedef struct { label_t label; int32_t package_type, download_status; } addcont_t;
_Static_assert(sizeof(addcont_t) == 28, "as the library fills it");

extern int     sceKernelLoadStartModule(const char *path, size_t argc, const void *argv, uint32_t flags, void *opt, int *res);
extern int     sceKernelStopUnloadModule(int handle, size_t argc, const void *argv, uint32_t flags, void *opt, int *res);
extern int32_t sceKernelGetAppInfo(pid_t pid, void *info);
extern int32_t sceSysmoduleLoadModuleInternal(uint32_t id);
extern int32_t sceSysmoduleUnloadModuleInternal(uint32_t id);

/* What the libraries are started with, all zero, and what they say back. They
   refuse what is not zero and look at more than 32 bytes, so there is plenty. */
typedef struct { _Alignas(16) uint8_t param[256], boot[256]; } start_t;

static intptr_t g_ours;                 /* our app info in the kernel, once it is changed */
static uint8_t  g_saved[INFO_SIZE];
static int      g_module = -1, g_content = -1, g_ipmi;

static int end(const char *why, unsigned code)
{
    int res = 0;
    if (g_content >= 0) sceKernelStopUnloadModule(g_content, 0, NULL, 0, NULL, &res);
    if (g_ours) kernel_copyin(g_saved, g_ours, sizeof(g_saved));
    if (g_module >= 0) sceKernelStopUnloadModule(g_module, 0, NULL, 0, NULL, &res);
    if (g_ipmi) sceSysmoduleUnloadModuleInternal(MODULE_IPMI);
    if (why) printf("ERR %s (0x%08x)\n", why, code);
    fflush(stdout);
    return why ? 1 : 0;
}

/* The game's process: an eboot.bin with this title id. */
static pid_t find_game(const char *title_id, uint8_t *info)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t size = 0;
    pid_t found = -1;
    if (sysctl(mib, 4, NULL, &size, NULL, 0)) return -1;
    size += size / 4;       /* there may be more by then */
    uint8_t *b = malloc(size);
    if (!b || sysctl(mib, 4, b, &size, NULL, 0)) { free(b); return -1; }
    for (uint8_t *p = b; p + 464 <= b + size && found < 0; ) {
        const int len = *(int *)p;
        const pid_t pid = *(pid_t *)(p + 72);
        if (len <= 0) break;
        if (!strncmp((const char *)p + 447, "eboot.bin", 9) && pid != getpid()) {
            memset(info, 0, INFO_SIZE);
            if (sceKernelGetAppInfo(pid, info) >= 0 && !memcmp(info + INFO_TITLE, title_id, 9)) found = pid;
        }
        p += len;
    }
    free(b);
    return found;
}

/* Gives our process the game's app info, all but the app id: the IPMI module
   has to register us under our own first. */
static int look_like(pid_t game, const uint8_t *info)
{
    static uint8_t proc[0x1000];
    uint8_t ours[INFO_SIZE];
    const intptr_t theirs = kernel_get_proc(game), self = kernel_get_proc(getpid());
    if (!theirs || !self || kernel_copyout(theirs, proc, sizeof(proc))) return -1;
    for (size_t at = 0; at + INFO_SIZE <= sizeof(proc); at++) {
        if (memcmp(proc + at + INFO_TITLE, info + INFO_TITLE, 9)) continue;
        if (kernel_copyout(self + (intptr_t)at, g_saved, sizeof(g_saved))) return -1;
        memcpy(ours, g_saved, sizeof(ours));
        memcpy(ours + 4, info + 4, sizeof(ours) - 4);
        g_ours = self + (intptr_t)at;
        return kernel_copyin(ours, g_ours, sizeof(ours)) ? -1 : 0;
    }
    return -1;
}

/* Mounts one DLC for the game, or unmounts it. */
static int mount_one(const char *what, const char *which)
{
    static start_t start;
    char point[32] = "";
    int res = 0, rc;
    g_content = sceKernelLoadStartModule(APP_CONTENT, 0, NULL, 0, NULL, &res);
    if (g_content < 0) return end("the content library does not load", (unsigned)g_content);
    int32_t (*init)(const void *, void *) = (void *)kernel_dynlib_dlsym(-1, (uint32_t)g_content, "sceAppContentInitialize");
    int32_t (*mount)(uint32_t, const label_t *, char *) =
        (void *)kernel_dynlib_dlsym(-1, (uint32_t)g_content, "sceAppContentAddcontMount");
    int32_t (*unmount)(const char *) = (void *)kernel_dynlib_dlsym(-1, (uint32_t)g_content, "sceAppContentAddcontUnmount");
    if (!init || !mount || !unmount) return end("the content library lacks a function", 0);
    const int started = init(start.param, start.boot);
    if (started < 0) return end("the content library does not start", (unsigned)started);
    if (!strcmp(what, "mount")) {
        label_t label = {{0}, {0}};
        snprintf(label.data, sizeof(label.data), "%s", which);
        if ((rc = mount(0, &label, point)) < 0) return end("the DLC does not mount", (unsigned)rc);
        printf("MOUNTED %.15s\n", point);
    } else {
        snprintf(point, sizeof(point), "%s", which);
        if ((rc = unmount(point)) < 0) return end("the DLC does not unmount", (unsigned)rc);
    }
    end(NULL, 0);
    printf("OK 1\n");
    fflush(stdout);
    return 0;
}

int main(void)
{
    char title_id[16] = "", what[8] = "", which[20] = "";
    static start_t start;
    uint8_t info[INFO_SIZE];
    int res = 0, rc;
    uint32_t count = 0, got = 0;

    FILE *f = fopen(DLC_KEYS_ARGS, "r");
    if (f) {
        if (fscanf(f, "%9[A-Z0-9]", title_id) != 1) title_id[0] = '\0';
        if (fscanf(f, " %7s %19s", what, which) != 2) what[0] = '\0';
        fclose(f);
        unlink(DLC_KEYS_ARGS);
    }
    if (strlen(title_id) != 9) return end("no title id", 0);

    const pid_t game = find_game(title_id, info);
    if (game < 0) return end("the game is not running", 0);
    if (look_like(game, info)) return end("the game's app info was not found", 0);
    if ((rc = sceSysmoduleLoadModuleInternal(MODULE_IPMI)) < 0) return end("IPMI does not load", (unsigned)rc);
    g_ipmi = 1;
    if (kernel_copyin(info, g_ours, 4)) return end("the app id could not be set", 0);

    g_module = sceKernelLoadStartModule(ENTITLEMENT_ACCESS, 0, NULL, 0, NULL, &res);
    if (g_module < 0) return end("the entitlement library does not load", (unsigned)g_module);
    int32_t (*init)(const void *, void *) =
        (void *)kernel_dynlib_dlsym(-1, (uint32_t)g_module, "sceNpEntitlementAccessInitialize");
    int32_t (*list_all)(uint32_t, addcont_t *, uint32_t, uint32_t *) =
        (void *)kernel_dynlib_dlsym(-1, (uint32_t)g_module, "sceNpEntitlementAccessGetAddcontEntitlementInfoList");
    int32_t (*get_key)(uint32_t, const label_t *, uint8_t *) =
        (void *)kernel_dynlib_dlsym(-1, (uint32_t)g_module, "sceNpEntitlementAccessGetEntitlementKey");
    if (!init || !list_all || !get_key) return end("the entitlement library lacks a function", 0);

    rc = init(start.param, start.boot);
    if (rc < 0 && (uint32_t)rc != ALREADY_INITIALIZED) return end("the entitlement library does not start", (unsigned)rc);
    if (what[0]) return mount_one(what, which);
    if ((rc = list_all(0, NULL, 0, &count)) < 0) return end("the DLC are not told", (unsigned)rc);
    addcont_t *list = count ? calloc(count, sizeof(*list)) : NULL;
    if (count && !list) return end("out of memory", 0);
    if (count && (rc = list_all(0, list, count, &got)) < 0) return end("the DLC are not told", (unsigned)rc);
    if (got > count) got = count;
    for (uint32_t i = 0; i < got; i++) {
        uint8_t key[16] = {0};
        list[i].label.data[16] = '\0';
        printf("KEY %s %d %d ", list[i].label.data, list[i].package_type, list[i].download_status);
        if (get_key(0, &list[i].label, key) < 0) printf("-");
        else for (int k = 0; k < 16; k++) printf("%02x", key[k]);
        printf("\n");
    }
    end(NULL, 0);
    printf("OK %u\n", got);
    fflush(stdout);
    return 0;
}
