#ifndef DLC_INSTALLED_H
#define DLC_INSTALLED_H

#include <stdint.h>
#include "app_scan.h"

/* A DLC that is on the console: <root>/addcont/<title id>/<label>/ac.pkg. */
typedef struct {
    char     label[20];
    char     name[DLC_NAME_MAX];    /* as pfsmnt would call it, "" when the package does not tell */
    uint64_t room;                  /* bytes of its image as stored, what its files take at most */
    int      empty;                 /* no larger than one without any file */
} dlc_installed_t;

/* What the package says in the clear. 0, or -1 when it is no DLC's. */
int dlc_installed_read(const char *pkg, dlc_installed_t *out);

/* The content id of any package, 36 characters. 0, or -1 when it tells none. */
int dlc_package_id(const char *pkg, char out[37]);

/* The DLC installed for a title, at most max. */
int dlc_installed(const char *title_id, dlc_installed_t *out, int max);

/* 1 when it is one of the mounted ones. */
int dlc_installed_mounted(const dlc_installed_t *dlc, const app_entry_t *app);

#endif
