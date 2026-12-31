/* The size in a dump's info file: each folder of a PS4 dump has its own,
   whatever the copy counter says (it only has the update's bytes). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "dump_store.h"
#include "utils.h"

static int failed;
static dumper_config_t cfg;

static void put(const char *path, size_t size)
{
    char dir[600];
    snprintf(dir, sizeof(dir), "%s", path);
    *strrchr(dir, '/') = '\0';
    mkdirs(dir);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    while (size--) fputc('x', f);
    fclose(f);
}

/* -1: there must be no info file */
static void want(const char *folder, long long bytes)
{
    char path[600], text[2048] = "";
    long long got = -1;
    snprintf(path, sizeof(path), "%s" DUMP_INFO_SUFFIX, folder);
    FILE *f = fopen(path, "rb");
    if (f) {
        text[fread(text, 1, sizeof(text) - 1, f)] = '\0';
        fclose(f);
        const char *p = strstr(text, "\"bytes\": ");
        got = p ? atoll(p + 9) : -2;
    }
    if (got != bytes) { failed = 1; printf("FAIL %s: %lld bytes, expected %lld\n", folder, got, bytes); }
}

static void note(const char *dest, const char *id, int is_ps4, int split, const char *state)
{
    dump_info_t info = { .title_id = id, .title = "Game", .state = state, .bytes = 30, .cfg = &cfg };
    dump_info_write(dest, is_ps4, split, &info);
}

int g_enable_logging = 1; char g_log_path[512] = "log.txt";
int write_log(const char *p, const char *f, ...) { return 0; }
void printf_notification(const char *f, ...) {}
void printf_notification_quiet(const char *f, ...) {}
int dir_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
int file_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISREG(s.st_mode); }
void mkdirs(const char *p)
{
    char t[1100];
    snprintf(t, sizeof(t), "%s", p);
    for (char *s = t + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(t, 0777); *s = '/'; }
    mkdir(t, 0777);
}
int gpudec_partial(void) { return 0; }
const char *get_app_data_path(void) { return ""; }
int playgo_skip(const char *path) { return 0; }

static void ascii(const char *title, const char *plain, const char *suffix)
{
    char got[512], tail[64];
    title_ascii(title, got, sizeof(got));
    dump_title_suffix(title, tail, sizeof(tail));
    if (strcmp(got, plain) || strcmp(tail, suffix)) {
        failed = 1;
        printf("FAIL %s: \"%s\" and \"%s\", expected \"%s\" and \"%s\"\n", title, got, tail, plain, suffix);
    }
}

int main(void)
{
    /* the packer's test titles_in_ascii has the same */
    ascii("FINAL FANTASY Ⅻ THE ZODIAC AGE", "FINAL FANTASY XII THE ZODIAC AGE", "_FINAL_FANTASY_XII_THE_ZODIAC_AGE");
    ascii("ⅷ", "viii", "_viii");
    ascii("Pokémon™ Ünï", "Pokemon Uni", "_Pokemon_Uni");
    ascii("ASTRO’s “Bot”", "ASTRO's \"Bot\"", "_ASTRO's_Bot");
    ascii("A – B…", "A - B...", "_A_-_B");
    ascii("ＡＢ１：", "AB1:", "_AB1");
    ascii("Eden² ½", "Eden2 1-2", "_Eden2_1-2");
    ascii("Æon Straße Łódź", "AEon Strasse Lodz", "_AEon_Strasse_Lodz");
    ascii("Tales★Star", "Tales Star", "_Tales_Star");
    ascii("ゼルダ Ⅱ", "", "");
    ascii("428", "428", "_428");
    ascii("Broken \xE2\x85", "Broken   ", "_Broken");

    /* accented letters */
    ascii("ÀÁÂÃÄÅÇÈÉÊËÌÍÎÏÑÒÓÔÕÖØÙÚÛÜÝàáâãäåçèéêëìíîïñòóôõöøùúûüýÿ",
          "AAAAAACEEEEIIIINOOOOOOUUUUYaaaaaaceeeeiiiinoooooouuuuyy", "_AAAAAACEEEEIIIINOOOOOOUUUUYaaaaaaceeeeii");
    ascii("ĀāĆćČčĎďĒēĚěĞğĪīİŁłŃńŇňŌōŐőŘřŚśŞşŠšŤťŪūŮůŰűŴŵŶŷŸŹźŻżŽžſ",
          "AaCcCcDdEeEeGgIiILlNnNnOoOoRrSsSsSsTtUuUuUuWwYyYZzZzZzs", "_AaCcCcDdEeEeGgIiILlNnNnOoOoRrSsSsSsTtUuU");

    /* separate: 100 + 7 of the game, 30 of the update */
    put("s/CUSA00001-app0/eboot.bin", 100);
    put("s/CUSA00001-app0/data/deep/a.bin", 7);
    put("s/CUSA00001-patch0/eboot.bin", 30);
    note("s", "CUSA00001", 1, 3, "done");
    want("s/CUSA00001-app0", 107);
    want("s/CUSA00001-patch0", 30);
    note("s", "CUSA00001", 1, 3, "incomplete");
    want("s/CUSA00001-app0", 107);

    /* broken off: not known */
    note("s", "CUSA00001", 1, 3, "failed");
    want("s/CUSA00001-app0", 0);
    want("s/CUSA00001-patch0", 0);

    /* merged: the update's eboot.bin replaced the game's */
    put("m/CUSA00002/eboot.bin", 100);
    put("m/CUSA00002/data/a.bin", 7);
    put("m/CUSA00002/eboot.bin", 30);
    note("m", "CUSA00002", 1, 0, "done");
    want("m/CUSA00002", 37);

    /* no update: one info file */
    put("n/CUSA00003-app0/eboot.bin", 5);
    note("n", "CUSA00003", 1, 3, "done");
    want("n/CUSA00003-app0", 5);
    want("n/CUSA00003-patch0", -1);

    /* PS5: one copy, the counter is right */
    put("p/PPSA00001-app0/eboot.bin", 5);
    note("p", "PPSA00001", 0, 3, "done");
    want("p/PPSA00001-app0", 30);

    puts(failed ? "FAILED" : "all good");
    return failed;
}
