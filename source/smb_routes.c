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

/* The shares, as the web page sets them up. A password goes in and never
   comes out again. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "routes.h"
#include "smbfs.h"
#include "utils.h"

static void handle_shares(whb_req_t *req)
{
    sb_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"shares\":[");
    for (int i = 0; i < SMB_SHARES; i++) {
        smb_share_info_t s;
        smbfs_info(i, &s);
        sb_printf(&sb, "%s{\"slot\":%d,\"mount\":", i ? "," : "", i);
        sb_json_str(&sb, s.mount);
        sb_puts(&sb, ",\"address\":");
        sb_json_str(&sb, s.address);
        sb_puts(&sb, ",\"user\":");
        sb_json_str(&sb, s.user);
        sb_puts(&sb, ",\"error\":");
        sb_json_str(&sb, s.error);
        sb_printf(&sb, ",\"used\":%s,\"hasPassword\":%s,\"checked\":%s,\"online\":%s,\"totalBytes\":%llu,\"freeBytes\":%llu}",
                  s.used ? "true" : "false", s.has_password ? "true" : "false", s.checked ? "true" : "false",
                  s.online ? "true" : "false", (unsigned long long)s.total_bytes, (unsigned long long)s.free_bytes);
    }
    sb_puts(&sb, "]}");
    whb_send_sb(req, 200, &sb);
}

/* keep=1: the page has no password to show, and the one stored is meant */
static int read_form(whb_req_t *req, int slot, smb_share_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    const char *address = whb_param(req, "address", ""), *user = whb_param(req, "user", "");
    const char *password = whb_param(req, "password", "");
    if (strlen(address) >= sizeof(cfg->address) || strlen(user) >= sizeof(cfg->user) ||
        strlen(password) >= sizeof(cfg->password)) {
        whb_send_error(req, 400, "the address, user or password is too long");
        return -1;
    }
    strcpy(cfg->address, address);
    strcpy(cfg->user, user);
    strcpy(cfg->password, password);
    if (whb_param_int(req, "keep", 0) && !smbfs_kept_password(slot, cfg, cfg->password, sizeof(cfg->password))) {
        whb_send_error(req, 400, "the server or user changed - enter the password again");
        return -1;
    }
    return 0;
}

static void handle_test(whb_req_t *req)
{
    smb_share_cfg_t cfg;
    char err[200] = "";
    if (read_form(req, whb_param_int(req, "slot", -1), &cfg)) return;
    int rc = smbfs_test(&cfg, err, sizeof(err));
    memset(&cfg, 0, sizeof(cfg));
    if (rc) whb_send_error(req, 409, err);
    else    whb_send_json(req, 200, "{\"ok\":true}");
}

static void handle_save(whb_req_t *req)
{
    smb_share_cfg_t cfg;
    char err[320] = "";
    const int slot = whb_param_int(req, "slot", -1);
    if (read_form(req, slot, &cfg)) return;
    int rc = smbfs_set(slot, &cfg, err, sizeof(err));
    memset(&cfg, 0, sizeof(cfg));
    if (rc) { whb_send_error(req, 409, err); return; }
    handle_shares(req);
}

static void handle_remove(whb_req_t *req)
{
    char err[320] = "";
    if (smbfs_set(whb_param_int(req, "slot", -1), NULL, err, sizeof(err))) { whb_send_error(req, 409, err); return; }
    handle_shares(req);
}

void smb_routes_init(void)
{
    whb_route("GET",  "/api/smb",        handle_shares);
    whb_route("POST", "/api/smb/test",   handle_test);
    whb_route("POST", "/api/smb/save",   handle_save);
    whb_route("POST", "/api/smb/remove", handle_remove);
}
