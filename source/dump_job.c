/* Copyright (C) 2025 EchoStretch
   Copyright (C) 2026 slopmaster33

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

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/param.h>
#include <sys/mount.h>

#include "dlc_keys.h"
#include "dlc_owned.h"
#include "dlc_installed.h"
#include "dlc_mount.h"
#include "dump_job.h"
#include "dump_library.h"
#include "app_scan.h"
#include "dump_store.h"
#include "fpkg.h"
#include "gpudec.h"
#include "pfs.h"
#include "ps4_dumper.h"
#include "ps5_dumper.h"
#include "playgo_skip.h"
#include "ps4_parts.h"
#include "selflist.h"
#include "sums.h"
#include "utils.h"

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
/* serialises job_start() so two requests cannot both pass the active check */
static pthread_mutex_t g_start_mtx = PTHREAD_MUTEX_INITIALIZER;
static job_status_t    g_status;
static pthread_t       g_worker;
static int             g_worker_valid = 0;
/* the mounted DLC that go along with the dump; the copy routines only
   measure the app itself, so this is added to their total */
static uint64_t        g_dlc_bytes = 0;

/* Snapshot of the job request, owned by the worker thread. */
typedef struct {
    app_entry_t     app;
    char            dest[384];
    char            out[384];       /* dest, but for a package: dest is its working folder then */
    dumper_config_t cfg;
    int             resume;         /* only decrypt what is still missing */
    char            folders[DUMP_FOLDERS_MAX][64];  /* of the dump that is resumed */
    int             dlc_fpkg;       /* a DLC becomes a package too */
    int             remove_first;   /* something of this title is in the way */
    int             dlc_only;       /* the DLC alone, the game stays as it is */
    int             picked;         /* only the DLC in dlc_pick, not all of them */
    char            dlc_pick[DLC_MAX];  /* 1: app.dlc[i] was picked */
    int             pick_unlock;    /* with picked: those that only unlock something too */
    int             keys_only;      /* the DLC's entitlement keys, nothing is dumped */
    time_t          started;
} job_request_t;

const char *job_state_name(job_state_t state)
{
    switch (state) {
        case JOB_IDLE:      return "idle";
        case JOB_PREPARING: return "preparing";
        case JOB_RUNNING:   return "running";
        case JOB_DONE:      return "done";
        case JOB_FAILED:    return "failed";
        case JOB_ABORTED:   return "aborted";
    }
    return "unknown";
}

static void set_stage(const char *stage)
{
    pthread_mutex_lock(&g_mtx);
    strncpy(g_status.stage, stage, sizeof(g_status.stage) - 1);
    g_status.stage[sizeof(g_status.stage) - 1] = '\0';
    pthread_mutex_unlock(&g_mtx);
}

/* The part after the copy, which counts files instead of bytes. */
static void set_step(const char *what, int done, int total)
{
    pthread_mutex_lock(&g_mtx);
    if (!g_status.step || strncmp(g_status.stage, what, sizeof(g_status.stage) - 1))
        g_status.step_started = time(NULL);
    snprintf(g_status.stage, sizeof(g_status.stage), "%s", what);
    g_status.step = 1;
    g_status.step_done = done;
    g_status.step_total = total;
    pthread_mutex_unlock(&g_mtx);
}

static void finish(job_state_t state, const char *fmt, ...)
{
    char msg[sizeof(g_status.message)];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&g_mtx);
    g_status.state = state;
    g_status.finished = time(NULL);
    strncpy(g_status.message, msg, sizeof(g_status.message) - 1);
    g_status.message[sizeof(g_status.message) - 1] = '\0';
    strncpy(g_status.stage, job_state_name(state), sizeof(g_status.stage) - 1);
    g_status.stage[sizeof(g_status.stage) - 1] = '\0';
    pthread_mutex_unlock(&g_mtx);
}

/* Space left for the dump. Returns -1 when the drive will not say, which is
   no reason to refuse - the copy reports the real error then. */
/* what a dump to the console's own storage has to leave free */
#ifndef INTERNAL_RESERVE       /* the host harness makes this small */
#define INTERNAL_RESERVE (10ull << 30)
#endif

static int free_bytes(const char *path, uint64_t *out)
{
    struct statfs sf;
    if (statfs(path, &sf) != 0) return -1;

    *out = (uint64_t)sf.f_bavail * sf.f_bsize;
    return 0;
}

/* A DLC whose folder holds a finished dump already is not copied again. */
static int dlc_dumped(const char *dest, const char *name)
{
    char state[16] = {0};
    return dump_info_string(dest, name, "state", state, sizeof(state)) == 0 && strcmp(state, "done") == 0;
}

/* The PS5 DLC whose package needs a key that no earlier run saved. Most PS4 games
   never ask for one. */
static int keys_lacking(const job_request_t *req)
{
    static char own[DLC_MAX][20];
    int n = 0;
    if (req->app.is_ps4) return 0;
    const int count = req->cfg.unlock_dlc ? dlc_owned(req->app.title_id, own, DLC_MAX) : 0;
    for (int i = 0; i < count; i++) n += !dlc_keys_of(own[i]);
    for (int i = 0; i < req->app.dlc_count; i++) {
        char label[17] = "";
        if (strlen(req->app.dlc[i]) >= 36) snprintf(label, sizeof(label), "%.16s", req->app.dlc[i] + 20);
        n += !dlc_keys_of(label);
    }
    return n;
}

/* The DLC's entitlement keys go to a file of their own beside the dumps, and
   into the packages made of the DLC. missing: DLC that have a key nobody knows.
   why gets what went wrong. */
static int read_dlc_keys(const job_request_t *req, dlc_keys_t *k, int *missing, char *why, size_t why_size)
{
    char dir[440], path[480];
    const char *id = req->app.title_id;
    why[0] = '\0';
    *missing = 0;
    memset(k, 0, sizeof(*k));
    dlc_keys_reset();
    snprintf(dir, sizeof(dir), "%s/DLC-keys", req->out);
    snprintf(path, sizeof(path), "%s/%s.txt", dir, id);
    const unsigned fw = (unsigned)console_firmware();
    if (!req->keys_only && (!req->cfg.dlc_keys || (req->cfg.dlc_keys == 2 && !dlc_keys_proven(fw)))) {
        dlc_keys_load(path);
        *missing = keys_lacking(req);
        write_log(g_log_path, "DLC: their entitlement keys are not read, %s%s",
                  req->cfg.dlc_keys ? "as that is not proven on this firmware" : "that is switched off (dlc_keys = 0)",
                  *missing ? ". \"Save DLC keys\" does it, then dump the DLC again" : "");
        k->unread = 1;
        return 0;
    }
    if (!dlc_keys_proven(fw)) write_log(g_log_path, "TEST: reading DLC keys was only proven on 14.10, not on %x.%02x", fw >> 8, fw & 0xff);
    set_stage("Reading DLC keys");
    const int rc = dlc_keys_read(id, k, why, why_size);
    if (rc != 0) write_log(g_log_path, "WARNING: the DLC's entitlement keys could not be read: %s", why);
    dlc_keys_load(path);        /* what an earlier run had and this one has not */
    *missing = dlc_keys_missing(id);
    if (k->real || k->zero) {
        mkdirs(dir);
        if (dlc_keys_save(path) < 0) {
            write_log(g_log_path, "WARNING: the DLC's entitlement keys could not be written to %s, errno %d", path, errno);
            snprintf(why, why_size, "they could not be written to %s", path);
            return -1;
        }
        write_log(g_log_path, "DLC: %d entitlement keys saved to %s", k->real + k->zero, path);
    }
    if (k->fake)
        write_log(g_log_path, "%s%d DLC have the licence of a package that is not Sony's (" DLC_KEYS_LICENCES "/fake*%s*.rif), "
                              "which hides Sony's key. %s", *missing ? "WARNING: " : "DLC: ", k->fake, id,
                  *missing ? "It is not taken for the real one" : "No key is lacking for them");
    if (k->zero)
        write_log(g_log_path, "DLC: the console tells %d of the keys as all zeros. That can be right; if the game does not take "
                              "the package of one, the console lacks its licence", k->zero);
    if (*missing) write_log(g_log_path, "WARNING: %d DLC have an entitlement key that is not known", *missing);
    return rc;
}

/* What is wrong with the keys, for the end of a result; "" when nothing is. */
static void say_missing(const dlc_keys_t *k, int missing, char *out, size_t size)
{
    out[0] = '\0';
    if (!missing) return;
    snprintf(out, size, ". WARNING: %d DLC %s a key that is not known%s", missing, missing > 1 ? "have" : "has",
             k->unread ? ", press Save DLC keys" : k->fake ? ", as a package that is not Sony's hides it" : "");
}

static void worker_keys_only(const job_request_t *req)
{
    dlc_keys_t k;
    int missing;
    char why[160], more[200];
    if (read_dlc_keys(req, &k, &missing, why, sizeof(why)) != 0) { finish(JOB_FAILED, "No DLC keys saved: %s", why); return; }
    say_missing(&k, missing, more, sizeof(more));
    if (!k.listed)     finish(JOB_DONE, "Nothing saved, %s has no DLC on this account", req->app.title_id);
    else if (k.real || k.zero) {
        char zero[64] = "";
        if (k.zero) snprintf(zero, sizeof(zero), ", %d of them all zeros, see the log", k.zero);
        finish(JOB_DONE, "%d DLC keys of %s saved to %s/DLC-keys%s%s", k.real + k.zero, req->app.title_id, req->out, zero, more);
    }
    else if (missing)  finish(JOB_FAILED, "NO DLC keys saved%s", more);
    else if (k.fake)   finish(JOB_DONE, "Nothing new saved: packages that are not Sony's hide the keys, and none is lacking");
    else               finish(JOB_DONE, "Nothing saved, the console tells no key for the %d DLC of %s", k.listed, req->app.title_id);
}

/* One mounted DLC, as a package if that is wanted and works out, else a folder. */
static int dump_dlc(const job_request_t *req, const char *name, const char *dlc)
{
    char why[240] = "";
    if (req->dlc_fpkg) {
        write_log(g_log_path, "DLC: packing %s", name);
        if (fpkg_dlc(req->out, req->app.title_id, name, dlc, set_step, why, sizeof(why)) == 0) return 0;
        if (abort_requested()) return -1;
        write_log(g_log_path, "DLC: no package of %s (%s), it is dumped as a folder", name, why);
        pthread_mutex_lock(&g_mtx);
        g_status.step = 0;
        pthread_mutex_unlock(&g_mtx);
        set_stage("Dumping DLC");
    }
    const int rc = dump_dlc_folder(SANDBOX_PATH, name, req->app.title_id, req->out);
    char label[17] = "", path[600];
    if (strlen(name) >= 36) snprintf(label, sizeof(label), "%.16s", name + 20);
    const char *key = req->app.is_ps4 ? NULL : dlc_keys_of(label);
    if (rc == 0 && key) {
        /* where Dump Forge looks for it when it makes a package of the folder */
        snprintf(path, sizeof(path), "%s/%s/entitlement_key.dat", req->out, name);
        FILE *f = fopen(path, "w");
        const int bad = !f || fputs(key, f) < 0;
        if ((f && fclose(f)) || bad) write_log(g_log_path, "WARNING: the key of DLC %s could not be written, errno %d", name, errno);
    }
    return rc;
}

/* The packages for a dump into folders are made on the console first. */
static const char *unlock_dir(const job_request_t *req, const char *dlc, char *stage, size_t size)
{
    if (req->dlc_fpkg) return dlc;
    fpkg_stage(req->app.title_id, stage, size);
    return stage;
}

static int unlock_done(const job_request_t *req, const char *stage, const char *dlc, int made)
{
    if (req->dlc_fpkg) return made;
    made = fpkg_deliver(req->app.title_id, stage, dlc);
    pthread_mutex_lock(&g_mtx);
    g_status.step = 0;      /* folders are copied next, which counts bytes */
    pthread_mutex_unlock(&g_mtx);
    return made;
}

/* The DLC that only unlock something, which nothing is mounted for. They become
   packages, whatever the game is dumped as: there is nothing for a folder. */
static int dump_owned_dlc(const job_request_t *req, const char *dlc)
{
    char why[240] = "", stage[600];
    if (!req->cfg.unlock_dlc) {
        write_log(g_log_path, "DLC: those without files are left out (unlock_dlc = 0)");
        return 0;
    }
    const char *at = unlock_dir(req, dlc, stage, sizeof(stage));
    const int n = fpkg_owned(at, dlc, req->app.title_id, set_step, why, sizeof(why));
    if (n < 0) write_log(g_log_path, "DLC: those without files are left out, %s", why);
    return unlock_done(req, at, dlc, n > 0 ? n : 0);
}

/* One with files that the game has not mounted: mounted for it, dumped and put
   away. 0 when it is dumped. *stuck: it stays mounted, so no more of these. */
static int dump_by_mounting(const job_request_t *req, const dlc_installed_t *d, const char *dlc, int *stuck)
{
    char point[20], path[320], why[160];
    uint64_t avail = 0;
    if (req->cfg.check_free_space && free_bytes(req->out, &avail) == 0 && d->room > avail) {
        write_log(g_log_path, "DLC: %s needs up to %.1f GB, the drive has %.1f GB free", d->label, d->room / 1073741824.0, avail / 1073741824.0);
        return -1;
    }
    set_stage("Mounting DLC");
    if (dlc_mount(req->app.title_id, d->label, point, sizeof(point), why, sizeof(why)) != 0) {
        write_log(g_log_path, "DLC: %s could not be mounted for the game: %s", d->label, why);
        return -1;
    }
    write_log(g_log_path, "DLC: %s is mounted for the game at %s (mount_dlc = 1)", d->label, point);
    snprintf(path, sizeof(path), "%s/%s", SANDBOX_PATH, d->name);
    for (int i = 0; i < 50 && !dir_exists(path); i++) usleep(100000);
    int rc = -1;
    if (!dir_exists(path)) write_log(g_log_path, "DLC: %s does not show up as %s", d->label, path);
    else rc = dump_dlc(req, d->name, dlc);
    if (dlc_unmount(req->app.title_id, point, why, sizeof(why)) != 0) {
        *stuck = 1;
        write_log(g_log_path, "WARNING: DLC %s stays mounted, %s. No more are mounted, close the game to be rid of it", d->label, why);
    }
    else write_log(g_log_path, "DLC: %s is unmounted again%s", d->label, dir_exists(path) ? ", but is still there" : "");
    write_log(g_log_path, "DLC: the game was not asked about that and may crash, close it before you play on");
    return rc;
}

/* The installed DLC that are not mounted. One without files never is: it gets
   a package all the same. One with files is out of reach
   until the game mounts it, which has to be said: it would be missed later.
   note gets that for the result. Returns how many packages were made. */
static int dump_unmounted_dlc(const job_request_t *req, const char *dlc, char *note, size_t note_size)
{
    int made = 0, away = 0, dumped = 0, stuck = 0;
    char which[24] = "", why[240], stage[600];
    const char *at = unlock_dir(req, dlc, stage, sizeof(stage));
    note[0] = '\0';
    dlc_installed_t *have = calloc(DLC_MAX, sizeof(*have));
    const int n = have ? dlc_installed(req->app.title_id, have, DLC_MAX) : 0;
    for (int i = 0; i < n && !abort_requested(); i++) {
        const dlc_installed_t *d = &have[i];
        if (dlc_installed_mounted(d, &req->app)) continue;
        if (!d->empty) {
            if (req->dlc_fpkg && d->name[0] && fpkg_dlc_there(dlc, d->name)) continue;
            if (!req->dlc_fpkg && d->name[0] && dlc_dumped(req->out, d->name)) continue;
            if (req->cfg.mount_dlc && d->name[0] && !stuck && dump_by_mounting(req, d, dlc, &stuck) == 0) { dumped++; continue; }
            if (abort_requested()) break;
            write_log(g_log_path, "WARNING: DLC %s has files (%.1f MB) and is not mounted, it is LEFT OUT. "
                                  "Open the part of the game that uses it, then use Dump DLC", d->label, d->room / 1048576.0);
            if (!away++) snprintf(which, sizeof(which), "%s", d->label);
        } else if (!req->cfg.unlock_dlc) {
            write_log(g_log_path, "DLC: %s looks empty and is left out (unlock_dlc = 0)", d->label);
        } else if (!d->name[0]) {
            write_log(g_log_path, "DLC: %s does not tell its content id, it is left out", d->label);
        } else {
            /* the finished one gives way only to a new one */
            if (fpkg_dlc_there(dlc, d->name)) continue;
            if (!req->app.is_ps4 && !dlc_keys_of(d->label) && dlc_owned_keyed(req->app.title_id, d->label)) {
                write_log(g_log_path, "WARNING: DLC %s has an entitlement key, which is not known: LEFT OUT, the game would not take its package", d->label);
                continue;
            }
            write_log(g_log_path, "DLC: %s looks empty and is never mounted, its package only unlocks something", d->label);
            if (fpkg_dlc_empty(req->dlc_fpkg ? req->out : GPUDEC_WORK, req->app.title_id, d->name, at, set_step, why, sizeof(why)) == 0) made++;
            else write_log(g_log_path, "WARNING: DLC %s is LEFT OUT, no package could be made: %s", d->label, why);
        }
    }
    free(have);
    made = unlock_done(req, at, dlc, made) + dumped;
    if (away) {
        snprintf(note, note_size, ". WARNING: %d DLC with files not mounted and LEFT OUT (%s%s), see the log", away, which, away > 1 ? ", ..." : "");
        printf_notification("%d DLC with files LEFT OUT:\n%s%s\nOpen it in the game, then use Dump DLC.", away, which, away > 1 ? ", ..." : "");
    }
    return made;
}

static void dlc_over_said(const job_request_t *req)
{
    if (!req->app.dlc_over) return;
    write_log(g_log_path, "WARNING: %s has more than %d DLC mounted, the others are LEFT OUT", req->app.title_id, DLC_MAX);
    printf_notification("More than %d DLC: the others are left out", DLC_MAX);
}

static void worker_dlc_only(job_request_t *req)
{
    dlc_over_said(req);
    char dlc[1000] = "", said[160], locked[200];
    dlc_keys_t keys;
    int missing;
    read_dlc_keys(req, &keys, &missing, said, sizeof(said));
    say_missing(&keys, missing, locked, sizeof(locked));
    fpkg_dlc_dir(req->out, req->app.title_id, req->app.title, 0, dlc, sizeof(dlc));
    char away[160] = "";
    int todo[DLC_MAX], n = 0, had = 0, more = 0;
    uint64_t estimate = 0;

    set_stage("Measuring");
    for (int i = 0; i < req->app.dlc_count; i++) {
        if (req->picked && !req->dlc_pick[i]) continue;
        if (req->dlc_fpkg ? fpkg_dlc_there(dlc, req->app.dlc[i]) : dlc_dumped(req->dest, req->app.dlc[i])) {
            if (!req->picked) {
                write_log(g_log_path, "DLC: %s is dumped already, left as it is", req->app.dlc[i]);
                had++;
                continue;
            }
            /* picked by hand: dumped anew, without what the old copy left */
            char old[512];
            snprintf(old, sizeof(old), "%s/%s", req->dest, req->app.dlc[i]);
            write_log(g_log_path, "DLC: %s is dumped already and was picked - replacing it", req->app.dlc[i]);
            if (!req->dlc_fpkg) dump_remove_tree(old);     /* a package is replaced by the new one */
        }
        char path[320];
        size_t bytes = 0;
        snprintf(path, sizeof(path), "%s/%s", SANDBOX_PATH, req->app.dlc[i]);
        size_walker(path, &bytes);
        estimate += bytes;
        todo[n++] = i;
    }

    pthread_mutex_lock(&g_mtx);
    g_status.total_bytes = estimate;
    g_dlc_bytes = estimate;
    g_status.state = JOB_RUNNING;
    pthread_mutex_unlock(&g_mtx);

    uint64_t avail = 0;
    if (req->cfg.check_free_space && free_bytes(req->dest, &avail) == 0 && estimate > avail) {
        finish(JOB_FAILED, "Not enough space: the DLC need %.1f GB, the drive has %.1f GB free",
               estimate / 1073741824.0, avail / 1073741824.0);
        return;
    }

    write_log(g_log_path, "Web UI: dumping %d DLC of %s to %s", n, req->app.title_id, req->dest);
    copy_start_time = time(NULL);

    int rc = 0;
    const int unlock = !req->picked || req->pick_unlock;
    if (req->dlc_fpkg) fpkg_dlc_dir(req->out, req->app.title_id, req->app.title, 1, dlc, sizeof(dlc));
    if (unlock) more = dump_owned_dlc(req, dlc);
    if (unlock && !abort_requested()) more += dump_unmounted_dlc(req, dlc, away, sizeof(away));
    set_stage("Dumping DLC");
    for (int k = 0; k < n && rc == 0 && !abort_requested(); k++)
        rc = dump_dlc(req, req->app.dlc[todo[k]], dlc);

    if (req->dlc_fpkg) fpkg_dlc_dir_drop(dlc);
    if (abort_requested()) {
        finish(JOB_ABORTED, "DLC dump stopped, the last one is incomplete");
        printf_notification("Dump stopped by user");
    } else if (rc != 0) {
        finish(JOB_FAILED, "DLC dump failed with code %d", rc);
    } else {
        char unlock[64] = "";
        if (more) snprintf(unlock, sizeof(unlock), req->cfg.mount_dlc ? ", %d that were not mounted" : ", %d that only unlock something", more);
        if (!n && !more && had)
            finish(JOB_DONE, "All %d DLC of %s are dumped already%s%s", had, req->app.title_id, away, locked);
        else if (!n && !more)
            finish(away[0] || locked[0] ? JOB_FAILED : JOB_DONE, "Nothing was dumped, no DLC is mounted%s%s", away, locked);
        else
            finish(JOB_DONE, "%d DLC dumped to %s%s%s%s%s", n + more, req->dest, unlock, had ? ", the others were there already" : "", away, locked);
    }
}

/* The folders ps4_dumper.c makes below dest; "" for one this dump has not got. */
static void ps4_dump_dirs(const job_request_t *req, char *dump, char *patch, size_t size)
{
    const int split = req->cfg.split;
    dump[0] = patch[0] = '\0';
    if (!split || (split & 1))
        snprintf(dump, size, "%s/%s%s%s", req->dest, req->app.title_id, split ? "-app0" : "", g_folder_suffix);
    if (req->app.patch_dir[0] && (!split || (split & 2)))
        snprintf(patch, size, "%s/%s%s%s", req->dest, req->app.title_id, split ? "-patch0" : "", g_folder_suffix);
}

/* Everything is decrypted: the package gets it. The working folder goes once
   the package is there and checked. 0, or -1 with the job ended. */
static int finish_package(job_request_t *req, const char *dump, const char *patch, const char *note)
{
    char made[1100] = "", why[240] = "";
    /* again for a dump that was begun without them */
    if (!req->app.is_ps4) ps5_copy_appmeta(req->app.title_id, dump, g_log_path);
    if (fpkg_finish(req->dest, req->out, req->app.title_id, dump, patch, set_step, made, sizeof(made), why, sizeof(why)) != 0) {
        const int again = fpkg_begun(req->dest);
        if (abort_requested())
            finish(JOB_ABORTED, "Stopped, the package is unfinished%s", again ? ". Start the dump again to resume" : "");
        else
            finish(JOB_FAILED, "INCOMPLETE, the package could not be finished: %s%s", why,
                   again ? ". Start the dump again to resume" : ". Dump the game anew");
        printf_notification("The package could not be finished, see the log.%s", gpudec_used() ? "\nRestart the PS5 now." : "");
        return -1;
    }
    set_stage("Cleaning up");
    if (fpkg_discard(req->out, req->app.title_id) != 0)
        write_log(g_log_path, "Warning: %s could not be removed completely, it is not needed any more", req->dest);
    finish(JOB_DONE, "Package complete: %s%s", made, note);
    printf_notification("Package finished:\n%s%s", strrchr(made, '/') ? strrchr(made, '/') + 1 : made,
                        gpudec_used() ? "\nRestart the PS5 now." : "");
    return 0;
}

/* The files are all there; only the executables that did not come out are done
   again. Until that worked the dump stays "incomplete" on the drive, so it can
   be tried as often as it takes. */
static void worker_resume(job_request_t *req)
{
    char dirs[DUMP_FOLDERS_MAX][512] = {{0}}, why[160] = "";
    const char *dump, *patch;
    int fself = req->cfg.enable_elf2fself;
    gpudec_result_t dec = {0};

    write_log(g_log_path, "Resuming the dump of %s in %s", req->app.title_id, req->dest);
    set_stage("Looking for what is missing");
    for (int i = 0; i < DUMP_FOLDERS_MAX; i++) {
        if (!req->folders[i][0]) continue;
        snprintf(dirs[i], sizeof(dirs[i]), "%s/%s", req->dest, req->folders[i]);
        dump_info_int(req->dest, req->folders[i], "fself", &fself);     /* as the rest of it */
        if (sums_load(dirs[i]) != 0) {
            finish(JOB_FAILED, "INCOMPLETE, and it cannot be resumed: files are missing from %s, or its checksum list is. "
                               "Delete it under \"Unfinished dumps\" to dump the game anew", req->folders[i]);
            return;
        }
    }
    /* the order dump_folders() has */
    if (req->app.is_ps4 && req->cfg.split == 2) { dump = ""; patch = dirs[0]; }
    else {
        dump = dirs[0];
        patch = !req->app.is_ps4 || !req->app.patch_dir[0] ? "" : req->cfg.split ? dirs[1] : dirs[0];
    }

    pthread_mutex_lock(&g_mtx);
    g_status.state = JOB_RUNNING;
    pthread_mutex_unlock(&g_mtx);

    int todo = gpudec_resume(req->app.dir, dump, req->app.patch_dir, patch, set_step, why, sizeof(why));
    if (todo < 0) {
        if (abort_requested()) finish(JOB_ABORTED, "Stopped, the dump is as it was: %s", req->dest);
        else finish(JOB_FAILED, "INCOMPLETE, and it cannot be resumed: %s. The dump is as it was", why);
        return;
    }
    int bad = todo ? gpudec_run(req->app.dir, dump, req->app.patch_dir, patch, fself, set_step, &dec, why, sizeof(why)) : 0;
    int undone = dec.encrypted > dec.misplaced ? dec.encrypted : dec.misplaced;
    const char *restart = gpudec_used() ? ". Restart the PS5" : "";
    write_log(g_log_path, "Resume: %d of %d good, %d cannot be checked, %d not verified, %d encrypted files left in the dump%s%s",
              dec.good, todo, dec.uncheckable, dec.unverified, dec.encrypted, bad ? ", stopped: " : "", bad ? why : "");

    if (sums_write(req->dest, set_step) < 0) {
        write_log(g_log_path, "Checksums: the list of this dump could not be brought up to date");
        if (!undone) undone = -1;
    }
    for (int i = 0; i < DUMP_FOLDERS_MAX; i++)
        if (req->folders[i][0]) dump_info_set_int(req->dest, req->folders[i], "leftOut", gpudec_all_it_can(&dec));
    /* a package is not done before finish_package() */
    for (int i = 0; undone == 0 && !req->cfg.fpkg && i < DUMP_FOLDERS_MAX; i++) {
        if (!req->folders[i][0]) continue;
        dump_info_set_string(req->dest, req->folders[i], "state", "done");
        dump_info_set_int(req->dest, req->folders[i], "finished", (int)time(NULL));
    }

    if (undone == 0 && req->cfg.fpkg) {
        printf_notification("%d of %d missing executables decrypted.\nFinishing the package, please wait...", gpudec_placed(&dec), todo);
        finish_package(req, dump, patch, restart);
        return;
    }
    if (undone < 0)
        finish(JOB_FAILED, "INCOMPLETE, everything is decrypted but the checksum list could not be written: %s%s", req->dest, restart);
    else if (gpudec_all_it_can(&dec))
        finish(JOB_FAILED, "INCOMPLETE, %d executables stay encrypted, they cannot be decrypted on this firmware: %s - %d of %d decrypted%s",
               undone, req->dest, gpudec_placed(&dec), todo, restart);
    else if (undone)
        finish(JOB_FAILED, "INCOMPLETE, %d executables are not usable, start the dump again to resume: %s - %d of %d decrypted%s%s%s%s",
               undone, req->dest, gpudec_placed(&dec), todo, bad ? " (" : "", bad ? why : "", bad ? ")" : "", restart);
    else
        finish(JOB_DONE, "Dump complete: %s - %d more executables decrypted%s", req->dest, gpudec_placed(&dec), restart);
    printf_notification("Dump %s, %d of %d missing executables decrypted.%s", undone ? "INCOMPLETE" : "finished",
                        gpudec_placed(&dec), todo, gpudec_used() ? "\nRestart the PS5 now." : "");
}

/* The helper opens every executable of the game, also one that never arrived.
   When there are such files it gets a list of what was copied instead.
   Returns 0 when all was tried, else -1 with the reason in why. */
static int decrypt_dump(const job_request_t *req, const char *dump, const char *patch,
                        gpudec_result_t *dec, char *why, size_t why_size)
{
    const int partial = req->app.is_ps4 ? ps4_parts_incomplete() : playgo_skip_count() > 0;
    const int todo = partial ? gpudec_resume(req->app.dir, dump, req->app.patch_dir, patch, set_step, why, why_size) : 1;
    memset(dec, 0, sizeof(*dec));
    if (todo > 0)
        return gpudec_run(req->app.dir, dump, req->app.patch_dir, patch, req->cfg.enable_elf2fself, set_step, dec, why, why_size);
    if (todo < 0) dec->encrypted = selflist_count() ? selflist_count() : 1;
    return todo;
}

static void finish_parts_unknown(void)
{
    finish(JOB_FAILED, "Parts of this game were never installed, usually other languages, and the dumper cannot tell "
                       "which files those are. Nothing was copied: reading them can hang the PS5");
}

static void *worker(void *arg)
{
    job_request_t *req = (job_request_t *)arg;
    int rc;

    /* The backport modules read their levels straight from config.ini, so
       the only global left to propagate is the PS4 split mode. */
    g_split_mode = req->cfg.split;
    if (req->cfg.folder_titles) dump_title_suffix(req->app.title, g_folder_suffix, sizeof(g_folder_suffix));
    else g_folder_suffix[0] = '\0';
    fpkg_dlc_titles(req->cfg.dlc_titles);
    g_enable_logging = req->cfg.enable_logging;
    g_ps4_backport_level = req->cfg.ps4_backport_level;
    g_ps5_backport_level = req->cfg.ps5_backport_level;

    /* every dump writes a log of its own; without a drive for our folder
       it falls back to one next to the dump */
    log_use_job(req->app.title_id);
    if (!get_app_data_path()[0])
        snprintf(g_log_path, sizeof(g_log_path), "%s/log.txt", req->dest);

    if (req->dlc_only) {
        if (req->keys_only) worker_keys_only(req);
        else                worker_dlc_only(req);
        log_use_general();
        free(req);
        return NULL;
    }

    dump_info_t info = {
        .title_id = req->app.title_id,
        .suffix   = g_folder_suffix,
        .title    = req->app.title[0] ? req->app.title : req->app.title_id,
        .state    = "running",
        .cfg      = &req->cfg,
        .started  = req->started,
    };

    int gpudec = req->cfg.enable_decrypter && gpudec_available();
    if (gpudec && gpudec_used()) {
        finish(JOB_FAILED, "Restart the PS5 first: no more games can be decrypted until then");
        log_use_general();
        free(req);
        return NULL;
    }

    if (req->resume) {
        worker_resume(req);
        sums_reset(0);
        log_use_general();
        free(req);
        return NULL;
    }

    /* before the old dump goes: there may be nothing to put in its place */
    const int parts_known = !req->app.is_ps4 || ps4_parts_load(req->app.dir, req->app.patch_dir, req->cfg.split) == 0;
    if (abort_requested() || (!parts_known && gpudec_available())) {
        if (abort_requested()) finish(JOB_ABORTED, "Dump stopped, nothing was changed");
        else finish_parts_unknown();
        log_use_general();
        free(req);
        return NULL;
    }

    /* The package's writer reads the whole image, and what never arrived can hang it. */
    if (req->cfg.fpkg && req->app.is_ps4 && ps4_parts_incomplete()) {
        finish(JOB_FAILED, "Only a part of this game is installed, usually without other languages, and a package needs all of it. "
                           "Install the rest, or choose folders as PS4 output");
        fpkg_discard(req->out, req->app.title_id);
        log_use_general();
        free(req);
        return NULL;
    }

    if (req->remove_first) {
        set_stage("Removing old dump");
        write_log(g_log_path, "Removing the existing dump of %s in %s", req->app.title_id, req->dest);
        if (dump_remove_title(req->dest, req->app.title_id, req->app.is_ps4, req->cfg.split) != 0)
            write_log(g_log_path, "Warning: the old dump could not be removed completely");
    }

    /* from here on the drive says that a dump of this title is under way */
    dump_info_write(req->dest, req->app.is_ps4, req->cfg.split, &info);

    set_stage("Measuring");
    uint64_t estimate = req->cfg.fpkg ? fpkg_installed_size(req->app.title_id) : 0;
    if (estimate) estimate += estimate / (req->app.is_ps4 ? 50 : 10) + (256ull << 20);   /* packed alike, and the executables beside it */
    else if (req->app.is_ps4 && ps4_parts_incomplete()) estimate = ps4_parts_bytes();
    if (!estimate) estimate = app_size(&req->app);

    uint64_t dlc_bytes = 0;
    for (int i = 0; req->cfg.dump_dlc && i < req->app.dlc_count; i++) {
        char path[320];
        size_t n = 0;
        snprintf(path, sizeof(path), "%s/%s", SANDBOX_PATH, req->app.dlc[i]);
        size_walker(path, &n);
        dlc_bytes += n;
    }
    estimate += dlc_bytes;

    pthread_mutex_lock(&g_mtx);
    g_status.total_bytes = estimate;
    g_dlc_bytes = dlc_bytes;
    g_status.state = JOB_RUNNING;
    pthread_mutex_unlock(&g_mtx);

    /* Found out now rather than hours in: a dump that runs the drive full
       leaves nothing usable behind. */
    uint64_t avail = 0;
    /* The console's storage is shared with its games and the system; it is
       never filled to the brim. */
    int on_console = strncmp(req->dest, storage_internal_root(), strlen(storage_internal_root())) == 0;
    uint64_t reserve = on_console ? INTERNAL_RESERVE : 0;

    /* Not all of the game is here: how much there is to copy is known once its
       tables were read, so dump_ps5_ppsa_app() decides then. */
    dump_room = 0;
    const int known_space = req->cfg.check_free_space && estimate && free_bytes(req->dest, &avail) == 0;
    if (!req->cfg.check_free_space)
        write_log(g_log_path, "The free space is not checked (check_free_space = 0): the dump needs up to %.1f GB",
                  estimate / 1073741824.0);
    const int installed = req->app.is_ps4 ? 100 : title_installed_percent(req->app.title_id);
    if (known_space && installed >= 0 && installed < 100 && avail > reserve + dlc_bytes)
        dump_room = avail - reserve - dlc_bytes;

    if (known_space && !dump_room && estimate + reserve > avail) {
        write_log(g_log_path, "Web UI: %s needs %llu MB, %s has %llu MB free",
                  req->app.dir, (unsigned long long)(estimate >> 20),
                  req->dest, (unsigned long long)(avail >> 20));
        if (on_console)
            finish(JOB_FAILED, "Not enough space on the console: the dump needs %.1f GB and %d GB have to "
                               "stay free, but only %.1f GB are left", estimate / 1073741824.0,
                   (int)(INTERNAL_RESERVE >> 30), avail / 1073741824.0);
        else
            finish(JOB_FAILED, "Not enough space: the dump needs %.1f GB, the drive has %.1f GB free",
                   estimate / 1073741824.0, avail / 1073741824.0);
        info.state = "failed";
        info.finished = time(NULL);
        dump_info_write(req->dest, req->app.is_ps4, req->cfg.split, &info);
        log_use_general();
        free(req);
        return NULL;
    }

    if (req->cfg.dump_dlc) {        /* while the game runs for sure */
        dlc_keys_t keys;
        char said[160];
        int missing;
        read_dlc_keys(req, &keys, &missing, said, sizeof(said));
    }
    set_stage("Dumping");
    write_log(g_log_path, "Web UI: dumping %s to %s", req->app.dir, req->dest);
    write_log(g_log_path, "Settings: decrypt=%d fself=%d backport=%d (ps4 level %d, ps5 level %d) split=%d",
              req->cfg.enable_decrypter, req->cfg.enable_elf2fself, req->cfg.enable_backport,
              req->cfg.ps4_backport_level, req->cfg.ps5_backport_level, req->cfg.split);

    if (req->app.is_ps4) {
        unpfs_loose = req->cfg.fpkg;
        rc = dump_ps4_cusa_app(SANDBOX_PATH, req->app.dir, req->app.patch_dir,
                               req->dest, req->cfg.enable_decrypter,
                               req->cfg.enable_elf2fself, req->cfg.enable_backport);
        unpfs_loose = 0;
    } else {
        char root[400], skip[600];
        copy_loose_t loose = { NULL, root };
        snprintf(root, sizeof(root), "%s/%s", SANDBOX_PATH, req->app.dir);
        fpkg_skip_path(req->dest, skip, sizeof(skip));
        if (req->cfg.fpkg) {
            loose.skipped = fopen(skip, "w");
            copy_loose = &loose;
        }
        rc = req->cfg.fpkg && !loose.skipped ? -1
           : dump_ps5_ppsa_app(SANDBOX_PATH, req->app.dir, req->dest,
                               req->cfg.enable_decrypter,
                               req->cfg.enable_elf2fself, req->cfg.enable_backport);
        copy_loose = NULL;
        /* the helper reads what is not on it, and that can hang the console */
        if (loose.skipped) {
            const int bad = ferror(loose.skipped);
            if ((fclose(loose.skipped) || bad) && rc == 0) {
                write_log(g_log_path, "The list of files to leave out could not be written, errno %d", errno);
                rc = -1;
            }
        }
    }

    /* the app's info file counts the app alone, each DLC gets its own */
    uint64_t app_bytes = (uint64_t)total_bytes_copied;

    /* the DLC mounted with the title go next to it, each as a folder of its own */
    if (!req->cfg.dump_dlc && req->app.dlc_count)
        write_log(g_log_path, "DLC: %d mounted, left out (dump_dlc = 0)", req->app.dlc_count);
    char waiting[1000], away[160] = "";
    if (req->dlc_fpkg) fpkg_dlc_waiting(req->dest, waiting, sizeof(waiting));
    else               fpkg_dlc_dir(req->dest, req->app.title_id, req->app.title, 0, waiting, sizeof(waiting));
    if (req->cfg.dump_dlc) dlc_over_said(req);
    if (req->cfg.dump_dlc && rc == 0 && !abort_requested()) dump_owned_dlc(req, waiting);
    for (int i = 0; req->cfg.dump_dlc && rc == 0 && !abort_requested() && i < req->app.dlc_count; i++) {
        set_stage("Dumping DLC");
        rc = dump_dlc(req, req->app.dlc[i], waiting);
    }
    if (req->cfg.dump_dlc && rc == 0 && !abort_requested()) dump_unmounted_dlc(req, waiting, away, sizeof(away));

    char dump[1024] = "", patch[1024] = "", pack_why[240] = "";
    if (req->app.is_ps4) ps4_dump_dirs(req, dump, patch, sizeof(dump));
    else                 snprintf(dump, sizeof(dump), "%s/%s%s", req->dest, req->app.dir, g_folder_suffix);
    if (req->cfg.fpkg && rc == 0 && !abort_requested() && !copy_stalled && !copy_failed_count &&
        fpkg_begin(req->dest, req->app.dir, dump, req->app.patch_dir, patch, req->cfg.ps4_update_apart,
                   set_step, pack_why, sizeof(pack_why)) != 0)
        rc = -1;

    /* Last of all, as the game gets closed for it. */
    char note[480] = "";
    int undone = 0;     /* executables that are still encrypted or were damaged on the way */
    if (copy_stalled) rc = -1;
    if (gpudec && rc == 0 && !abort_requested() && !copy_failed_count) {
        /* Decrypting can take the console down. What was copied is kept then:
           with its list and as "incomplete", the dump goes on from there. */
        if (sums_write(req->dest, set_step) >= 0) {
            info.state = "incomplete";
            info.finished = time(NULL);
            info.bytes = app_bytes;
            dump_info_write(req->dest, req->app.is_ps4, req->cfg.split, &info);
        }
        set_stage("Writing everything to the drive");
        sync();
    }
    snprintf(note, sizeof(note), "%s", away);
    if (req->app.is_ps4 && ps4_trophies_locked)
        snprintf(note + strlen(away), sizeof(note) - strlen(away), ". WARNING: %d trophy set%s still encrypted, a console that has not got %s closes the game: "
                                     "start every part of the original once, then dump it again",
                 ps4_trophies_locked, ps4_trophies_locked > 1 ? "s are" : " is", ps4_trophies_locked > 1 ? "them" : "it");
    if (gpudec && rc == 0 && !abort_requested() && copy_failed_count)
        /* it has to be dumped again anyway: no reason to close the game */
        write_log(g_log_path, "Decryption skipped: %d files could not be copied", copy_failed_count);
    else if (gpudec && rc == 0 && !abort_requested()) {
        gpudec_result_t dec;
        char why[160] = "";
        if (req->cfg.enable_backport)
            write_log(g_log_path, "Backport is not done with this decryption method");
        int bad = decrypt_dump(req, dump, patch, &dec, why, sizeof(why));
        const size_t used = strlen(note);
        snprintf(note + used, sizeof(note) - used, " - %d of %d executables decrypted%s%s%s%s",
                 gpudec_placed(&dec), dec.files, bad ? " (" : "", bad ? why : "", bad ? ")" : "",
                 gpudec_used() ? ". Restart the PS5" : "");
        write_log(g_log_path, "Decryption: %d of %d good, %d cannot be checked, %d not verified, %d encrypted files left in the dump%s%s",
                  dec.good, dec.files, dec.uncheckable, dec.unverified, dec.encrypted, bad ? ", stopped: " : "", bad ? why : "");
        if (dec.misplaced)
            write_log(g_log_path, "INCOMPLETE: %d executables read back wrong, check the drive", dec.misplaced);
        undone = dec.encrypted > dec.misplaced ? dec.encrypted : dec.misplaced;    /* one file can be both */
        info.left_out = gpudec_all_it_can(&dec);
        if (dec.encrypted)
            write_log(g_log_path, "INCOMPLETE: %d executables are still encrypted, %s", dec.encrypted,
                      info.left_out ? "they cannot be decrypted on this firmware" : "start the dump again to resume");
        if (dec.encrypted)
            write_log(g_log_path, "Do not fetch this dump with an FTP server that decrypts: it would crash the console");
        if (req->cfg.fpkg && !undone)
            printf_notification("%d of %d executables decrypted.\nFinishing the package, please wait...", gpudec_placed(&dec), dec.files);
        else
            printf_notification("Dump %s, %d of %d executables decrypted.%s", undone ? "INCOMPLETE" : "finished",
                                gpudec_placed(&dec), dec.files, gpudec_used() ? "\nRestart the PS5 now." : "");
    }

    /* after everything that still changes a file */
    if (rc == 0 && !abort_requested() && sums_write(req->dest, set_step) < 0 && !abort_requested())
        write_log(g_log_path, "Checksums: no complete list for this dump");
    if (req->cfg.fpkg && req->cfg.dump_dlc && req->app.dlc_count && rc == 0 && !abort_requested()) {
        sums_forget(req->dest);         /* the DLC beside the package have lists of their own */
        if (sums_write(req->out, set_step) < 0)
            write_log(g_log_path, "Checksums: no complete list for the DLC");
    }
    sums_reset(0);
    const int left_out = req->app.is_ps4 ? ps4_parts_left_out() : playgo_skip_count();
    if (left_out)
        snprintf(note + strlen(note), sizeof(note) - strlen(note), " - left out %d files this console never installed", left_out);
    playgo_skip_reset();

    if (copy_stalled) {
        info.state = "failed";
        write_log(g_log_path, "STALLED: %s", current_copied);
        finish(JOB_FAILED, "The PS5 stopped answering while copying a file. Restart it now, from its own menu");
        printf_notification("Dump failed: a file could not be read.\nRestart the PS5 now.");
    } else if (rc == DUMP_NO_ROOM) {
        info.state = "failed";
        const double needs = (folder_size_current + dlc_bytes) / 1073741824.0;
        write_log(g_log_path, "Not enough space: the files that are here take %.1f GB, %.1f GB are free", needs, avail / 1073741824.0);
        if (on_console)
            finish(JOB_FAILED, "Not enough space on the console: the dump needs %.1f GB and %d GB have to "
                               "stay free, but only %.1f GB are left", needs, (int)(INTERNAL_RESERVE >> 30), avail / 1073741824.0);
        else
            finish(JOB_FAILED, "Not enough space: the dump needs %.1f GB, the drive has %.1f GB free", needs, avail / 1073741824.0);
    } else if (rc == DUMP_PARTS_UNKNOWN && !abort_requested()) {
        info.state = "failed";
        finish_parts_unknown();
    } else if (abort_requested()) {
        info.state = "aborted";
        finish(JOB_ABORTED, "Dump stopped, %s is incomplete", req->dest);
        printf_notification("Dump stopped by user");
    } else if (pack_why[0]) {
        info.state = "failed";
        finish(JOB_FAILED, "The package could not be made: %s", pack_why);
    } else if (rc != 0) {
        info.state = "failed";
        finish(JOB_FAILED, "Dump failed with code %d", rc);
    } else {
        /* anything but "done" shows as unfinished and is dumped again by the queue */
        /* "incomplete" can be resumed, which does the executables alone: a dump
           that lacks files is not one of those */
        info.state = copy_failed_count ? "failed" : undone ? "incomplete" : "done";
        if (copy_failed_count) {
            write_log(g_log_path, "INCOMPLETE: %d files could not be copied, see \"Copy FAILED\" above", copy_failed_count);
            printf_notification("Dump INCOMPLETE:\n%d files could not be copied, see the log.", copy_failed_count);
            finish(JOB_FAILED, "INCOMPLETE, %d files could not be copied: %s%s", copy_failed_count, req->dest, note);
        } else if (undone) {
            finish(JOB_FAILED, "INCOMPLETE, %d executables %s: %s%s", undone,
                   info.left_out ? "stay encrypted, they cannot be decrypted on this firmware" : "are not usable, start the dump again to resume",
                   req->dest, note);
        } else if (req->cfg.fpkg) {
            /* until the package is there, this is a dump that can be resumed */
            info.state = "incomplete";
            info.finished = time(NULL);
            info.bytes = app_bytes;
            dump_info_write(req->dest, req->app.is_ps4, req->cfg.split, &info);
            finish_package(req, dump, patch, note);
            log_use_general();
            free(req);
            return NULL;
        } else
            finish(JOB_DONE, "Dump complete: %s%s", req->dest, note);
    }

    info.finished = time(NULL);
    info.bytes = app_bytes;
    dump_info_write(req->dest, req->app.is_ps4, req->cfg.split, &info);

    log_use_general();
    free(req);
    return NULL;
}

int job_is_active(void)
{
    pthread_mutex_lock(&g_mtx);
    int active = (g_status.state == JOB_PREPARING || g_status.state == JOB_RUNNING);
    pthread_mutex_unlock(&g_mtx);
    return active;
}

void job_dest_path(const char *mount, const dumper_config_t *cfg, char *out, size_t out_size)
{
    /* each kind of destination remembers a folder of its own */
    const char *subdir = strcmp(mount, storage_internal_root()) == 0
                       ? cfg->dump_subdir_console : cfg->dump_subdir;
    if (subdir[0]) snprintf(out, out_size, "%s/%s", mount, subdir);
    else           snprintf(out, out_size, "%s", mount);
}

#define DLC_KEYS_ONLY 2         /* for dlc_only */

static int job_start_ex(const char *app_dir, const char *mount,
                        const dumper_config_t *cfg, int overwrite, int dlc_only,
                        const char *const *names, int count, int pick_unlock,
                        char *err, size_t err_size)
{
    #define FAIL(msg) do { if (err && err_size) snprintf(err, err_size, "%s", msg); \
                           pthread_mutex_unlock(&g_start_mtx); return -1; } while (0)

    pthread_mutex_lock(&g_start_mtx);

    if (!app_dir || !mount || !cfg) FAIL("missing parameters");
    if (job_is_active())            FAIL("a dump is already running");
    if (dumplib_move_active())      FAIL("a dump is being moved - wait for that to finish");
    if (copy_stalled)               FAIL("the PS5 stopped answering during the last copy - restart it first");
    if (target_is_known(mount) != 0) FAIL("unknown destination");

    /* A title can be played long before all of it is on the console; a dump
       made while blocks still arrive would have holes nobody sees until the
       game is rebuilt from it. Refused for the web UI, the queue and
       auto_start alike. A title that stands below 100 % for good - PlayGo
       chunks the console never fetches - is dumped as it is, and the log
       says so. */
    if (!dlc_only) {
        char id[16] = {0};
        snprintf(id, sizeof(id), "%.9s", app_dir);
        int installed = title_installed_percent(id);
        if (installed >= 0 && installed < 100) {
            if (title_install_pending(id)) {
                char why[160];
                snprintf(why, sizeof(why), "%s is still installing (%d %%) - the dump would be "
                                           "incomplete, wait until it is done", id, installed);
                FAIL(why);
            }
            playgo_status_t pg;
            if (title_playgo_status(id, &pg) == 0 && pg.wanted < pg.chunks)
                write_log(g_log_path, "%s: %d %% here, the install is over; this console wants %d of %d chunks, "
                                      "the other %d (other languages or regions) were never fetched - dumping what is there",
                          id, installed, pg.wanted, pg.chunks, pg.chunks - pg.wanted);
            else
                write_log(g_log_path, "%s has %d %% of its package on the console and the rest never arrived "
                                      "(content the console did not fetch) - dumping what is there", id, installed);
        }
    }

    app_entry_t app;
    if (app_find(app_dir, &app) != 0)
        FAIL("app is no longer mounted, start the game first");

    if (!dir_exists(mount)) FAIL("destination is not mounted");

    job_request_t *req = calloc(1, sizeof(*req));
    if (!req) FAIL("out of memory");

    req->app = app;
    req->cfg = *cfg;
    req->dlc_only = dlc_only != 0;
    req->keys_only = dlc_only == DLC_KEYS_ONLY;
    req->started = time(NULL);
    job_dest_path(mount, cfg, req->out, sizeof(req->out));
    fpkg_settings(&req->cfg, app.is_ps4);
    req->dlc_fpkg = req->cfg.fpkg;
    if (dlc_only) req->cfg.fpkg = 0;    /* nothing of the game itself is packed */
    cfg = &req->cfg;
    if (cfg->fpkg && !cfg->enable_decrypter) {
        free(req);
        FAIL("a package needs decrypted executables - switch on Decrypt executables, or choose folders as output");
    }
    if (!req->keys_only && req->dlc_fpkg && !strncmp(mount, "/mnt/smb", 8)) {     /* only this process sees a share */
        free(req);
        FAIL("a package cannot be written to a network share - pick a drive, or choose folders as output");
    }
    if (cfg->fpkg) fpkg_work_dir(req->out, app.title_id, req->dest, sizeof(req->dest));
    else               snprintf(req->dest, sizeof(req->dest), "%s", req->out);

    if (dlc_only && !req->keys_only && !app.dlc_count && !req->dlc_fpkg && !cfg->unlock_dlc) {
        free(req);
        FAIL("no DLC is mounted with this title - some are only in a certain part of the game, those that only unlock content never");
    }
    for (int k = 0; k < count; k++) {
        int i = 0;
        while (i < app.dlc_count && !dlc_is_picked(app.dlc[i], names[k])) i++;
        if (i == app.dlc_count) {
            free(req);
            FAIL("a picked DLC is not mounted any more - start the game again");
        }
        req->picked = req->dlc_pick[i] = 1;
    }
    if (pick_unlock) req->picked = req->pick_unlock = 1;

    /* the game's dump is none of a DLC-only job's business */
    dump_presence_t there = dlc_only ? DUMP_ABSENT
                                     : fpkg_presence(req->out, app.title_id, app.is_ps4, cfg);
    if ((there == DUMP_PRESENT || there == DUMP_LEFT_OUT) && !overwrite) {
        if (err && err_size)
            snprintf(err, err_size, there == DUMP_PRESENT ? "%s is already dumped in %s" :
                     "%s has an incomplete dump in %s, and the rest cannot be decrypted on this firmware", app.title_id, req->out);
        free(req);
        pthread_mutex_unlock(&g_start_mtx);
        return JOB_ERR_EXISTS;
    }
    /* without what was packed there is nothing to go on from */
    const int lost = cfg->fpkg && !fpkg_begun(req->dest);
    req->resume = there == DUMP_INCOMPLETE && !lost && !overwrite && cfg->enable_decrypter && gpudec_available() &&
                  dump_resumable(req->dest, app.title_id, app.is_ps4, cfg->split, req->folders);
    if (there == DUMP_INCOMPLETE && !req->resume && !overwrite && !lost &&
        dump_worth_keeping(req->dest, app.title_id, app.is_ps4, cfg->split)) {
        if (err && err_size)
            snprintf(err, err_size, "%s has a dump in %s that was copied whole or renamed", app.title_id, req->dest);
        free(req);
        pthread_mutex_unlock(&g_start_mtx);
        return JOB_ERR_EXISTS;
    }
    req->remove_first = (there != DUMP_ABSENT) && !req->resume;

    if (req->remove_first && cfg->fpkg) {
        /* a finished package stays until the new one takes its name */
        write_log(g_log_path, "Removing the unfinished package of %s in %s", app.title_id, req->out);
        fpkg_discard(req->out, app.title_id);
        req->remove_first = 0;
    }

    mkdirs(req->dest);
    if (!dir_exists(req->dest)) {
        free(req);
        FAIL("cannot create the destination folder");
    }

    /* A finished worker is joined here so its resources are released before
       the next one starts. */
    if (g_worker_valid) {
        pthread_join(g_worker, NULL);
        g_worker_valid = 0;
    }

    clear_abort();

    /* the copy routines report progress through these globals */
    folder_size_current = 0;
    total_bytes_copied  = 0;
    folder_files = files_copied = 0;
    copy_failed_count   = 0;
    selflist_reset();
    playgo_skip_reset();
    sums_reset(1);
    copy_start_time     = 0;
    current_copied[0]   = '\0';

    pthread_mutex_lock(&g_mtx);
    memset(&g_status, 0, sizeof(g_status));
    g_dlc_bytes = 0;
    g_status.state = JOB_PREPARING;
    g_status.started = time(NULL);
    strncpy(g_status.app_dir,  app.dir,      sizeof(g_status.app_dir) - 1);
    strncpy(g_status.title,    app.title,    sizeof(g_status.title) - 1);
    strncpy(g_status.title_id, app.title_id, sizeof(g_status.title_id) - 1);
    strncpy(g_status.dest,     req->out,     sizeof(g_status.dest) - 1);
    strncpy(g_status.stage,    "Preparing",  sizeof(g_status.stage) - 1);
    pthread_mutex_unlock(&g_mtx);

    if (pthread_create(&g_worker, NULL, worker, req) != 0) {
        free(req);
        finish(JOB_FAILED, "could not start the worker thread");
        FAIL("could not start the worker thread");
    }

    g_worker_valid = 1;
    pthread_mutex_unlock(&g_start_mtx);
    return 0;

    #undef FAIL
}

int job_start(const char *app_dir, const char *mount,
              const dumper_config_t *cfg, int overwrite,
              char *err, size_t err_size)
{
    return job_start_ex(app_dir, mount, cfg, overwrite, 0, NULL, 0, 0, err, err_size);
}

int job_start_dlc(const char *app_dir, const char *mount,
                  const dumper_config_t *cfg, const char *const *names, int count, int unlock,
                  char *err, size_t err_size)
{
    return job_start_ex(app_dir, mount, cfg, 0, 1, names, count, unlock, err, err_size);
}

int job_start_keys(const char *app_dir, const char *mount, const dumper_config_t *cfg, char *err, size_t err_size)
{
    return job_start_ex(app_dir, mount, cfg, 0, DLC_KEYS_ONLY, NULL, 0, 0, err, err_size);
}

void job_abort(void)
{
    if (!job_is_active()) return;

    request_abort();
    set_stage("Stopping");
    write_log(g_log_path, "Web UI: stop requested");
}

void job_get_status(job_status_t *out)
{
    if (!out) return;

    pthread_mutex_lock(&g_mtx);
    *out = g_status;
    uint64_t dlc_bytes = g_dlc_bytes;
    pthread_mutex_unlock(&g_mtx);

    if (out->state == JOB_RUNNING || out->state == JOB_PREPARING) {
        /* live figures kept by the copy routines */
        if (folder_size_current > 0)
            out->total_bytes = (uint64_t)folder_size_current + dlc_bytes;
        out->copied_bytes = (uint64_t)total_bytes_copied;
        out->copy_started = copy_start_time;
        out->eta = copy_eta(out->total_bytes);

        strncpy(out->current_file, current_copied, sizeof(out->current_file) - 1);
        out->current_file[sizeof(out->current_file) - 1] = '\0';
        if (out->step) out->current_file[0] = '\0';   /* the last one copied, long done */
    }
}
