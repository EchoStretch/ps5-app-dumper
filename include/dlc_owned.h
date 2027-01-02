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

#ifndef DLC_OWNED_H
#define DLC_OWNED_H

/* what the console's account owns */
#ifndef ENTITLEMENTS
#define ENTITLEMENTS "/system_data/priv/license/entitlement4.db"
#endif

/* The DLC of a title that hold no files and only unlock something, as far as
   the console's account owns them, installed or not: the ones the package
   writer's "owned" makes packages of. Their labels go to out. Returns how
   many, at most max, or -1 when the list cannot be read. It is only read
   again when it changed, and never written. */
int dlc_owned(const char *title_id, char (*out)[20], int max);

/* Those of a PS5 title among them that Sony's list does not call unlock-only, but
   whose package is too small to hold files: their content ids. */
int dlc_owned_small(const char *title_id, char (*out)[37], int max);

/* 1 when that list says this DLC of the title, of whatever kind, has an
   entitlement key. */
int dlc_owned_keyed(const char *title_id, const char *label);

#endif
