/* Replacing a package that was made under another name leaves one, not two. */
#include "../../source/fpkg.c"

int g_enable_logging = 1; char g_log_path[512] = "log.txt";
int write_log(const char *p, const char *f, ...) { return 0; }
int dir_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
int file_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISREG(s.st_mode); }
void mkdirs(const char *p)
{
    char t[1100];
    snprintf(t, sizeof(t), "%s", p);
    for (char *s = t + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(t, 0777); *s = '/'; }
    mkdir(t, 0777);
}

/* not used here */
const unsigned char fpkg_elf[1] = {0}; const size_t fpkg_elf_len = 0;
int abort_requested(void) { return 0; }
int dlc_installed(const char *title_id, dlc_installed_t *out, int max) { return 0; }
void dump_dlc_metadata(const char *title_id, const char *dlc_name, const char *dst) {}
int elfldr_start(const unsigned char *elf, size_t len, char *err, size_t err_size) { return -1; }
int gpudec_partial(void) { return 0; }
void printf_notification_quiet(const char *f, ...) {}
void size_walker(const char *path, size_t *acc) {}

static int failed;
static void put(const char *path, const char *text)
{
    char dir[600];
    snprintf(dir, sizeof(dir), "%.*s", (int)(strrchr(path, '/') - path), path);
    mkdirs(dir);
    FILE *f = fopen(path, "wb");
    fputs(text, f);
    fclose(f);
}
static void want(const char *path, const char *text)
{
    char got[16] = "";
    FILE *f = fopen(path, "rb");
    if (f) { got[fread(got, 1, 15, f)] = '\0'; fclose(f); }
    if (text ? !f || strcmp(got, text) : !!f) { failed = 1; printf("FAIL %s: \"%s\"\n", path, f ? got : "(none)"); }
}

#define OLD "[FINAL FANTASY Ⅻ]-[CUSA00001]"
#define NEW "[FINAL FANTASY XII]-[CUSA00001]"
static void placed(const char *work, const char *dest)
{
    char made[1000];
    snprintf(made, sizeof(made), "%s/" NEW ".pkg", work);
    put(made, "new");
    if (place(work, dest, "CUSA00001", made, sizeof(made)) != 0) { failed = 1; printf("FAIL place %s\n", dest); }
}

int main(void)
{
    /* a loose package, and another game's beside it */
    put("a/" OLD ".pkg", "old");
    put("a/[Other Ⅻ]-[CUSA00002].pkg", "other");
    placed("wa", "a");
    want("a/" NEW ".pkg", "new");
    want("a/" OLD ".pkg", NULL);
    want("a/[Other Ⅻ]-[CUSA00002].pkg", "other");

    /* one in its folder: the DLC stay, the update of the old one goes */
    put("b/" OLD "/" OLD ".pkg", "old");
    put("b/" OLD "/DLC/X.pkg", "dlc");
    put("b/" OLD "/Updates/" OLD "-[v01.01].pkg", "up");
    placed("wb", "b");
    want("b/" NEW "/" NEW ".pkg", "new");
    want("b/" NEW "/DLC/X.pkg", "dlc");
    want("b/" NEW "/" OLD ".pkg", NULL);
    want("b/" NEW "/Updates/" OLD "-[v01.01].pkg", NULL);
    if (dir_exists("b/" OLD)) { failed = 1; puts("FAIL the old folder is still there"); }

    /* nothing there, and the same name again */
    mkdirs("c");
    placed("wc", "c");
    placed("wc", "c");
    want("c/" NEW ".pkg", "new");

    /* the DLC alone, for a game not dumped before */
    char dlc[1000];
    fpkg_dlc_dir("d", "CUSA00001", "FINAL FANTASY™ Ⅻ: ", 0, dlc, sizeof(dlc));
    if (strcmp(dlc, "d/" NEW "/DLC")) { failed = 1; printf("FAIL %s\n", dlc); }

    puts(failed ? "FAILED" : "names good");
    return failed;
}
