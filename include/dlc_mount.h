#ifndef DLC_MOUNT_H
#define DLC_MOUNT_H

/* A running title's DLC are mounted next to it under pfsmnt, one folder per
   content id: <region>-<TITLEID>_00-<LABEL>-ac, with a -nest twin that is
   the same package seen another way. Seen on FW 12.00 and 10.60 (Horizon
   Forbidden West, Burning Shores). */

/* 1 when name looks like such a folder and has mark in it. */
int dlc_name_fits(const char *name, const char *mark);

/* The DLC (its folder name below pfsmnt) that one line of the mount table,
   from mounted on on, shows to belong to the game title_id, or NULL:
   - a DLC folder of the game's own title id, mounted below pfsmnt;
   - a DLC folder of any title id, mounted into the game's own sandbox. A PS4
     game's DLC may carry the title id of another edition of the game, so the
     name alone does not tell they belong to it; that place does. */
const char *dlc_of_mount(const char *title_id, const char *from, const char *on);

/* 1 when pick, a DLC's folder name or only its label, means the DLC name. */
int dlc_is_picked(const char *name, const char *pick);

/* Adds what text lists, separated by dots, to the count there are in out; text
   is cut up for it. The new count, or -1 when it is more than max. */
int dlc_split_picks(char *text, const char **out, int count, int max);

#endif /* DLC_MOUNT_H */
