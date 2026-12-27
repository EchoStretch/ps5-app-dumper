/* A PS4 game and its update in one folder, where the update spells a file and
   a folder differently (Firewatch does). Run by "make -C tests/merge" on a
   file system that tells upper from lower case. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "app_scan.h"
#include "gpudec.h"
#undef  SANDBOX_PATH
#define SANDBOX_PATH "sbx"
#undef  GPUDEC_WORK
#define GPUDEC_WORK "work"
static int firmware(void) { return 0x1400; }
static long boot_time(void) { return 1000; }
#define ELFLDR_PORT 19021
#define QUIET_MAX 5
#include "../../source/gpudec.c"
#include "pfs.h"
#include "sums.h"
#include "utils.h"

const unsigned char gpudec_elf[4] = "abc"; const size_t gpudec_elf_len = 4;
int g_enable_logging = 1; char g_log_path[512] = "log.txt";
static int failed;
int write_log(const char *p, const char *f, ...)
{ va_list a; (void)p; va_start(a, f); printf("   log: "); vprintf(f, a); puts(""); va_end(a); return 0; }
void printf_notification(const char *f, ...) { (void)f; }
void printf_notification_quiet(const char *f, ...) { (void)f; }
const char *get_app_data_path(void) { return ""; }
int playgo_skip(const char *p) { (void)p; return 0; }
int app_running_id(void) { return 0; }
int app_close_running(char *a, size_t b) { (void)a; (void)b; return -1; }
int elf2fself(const char *a, const char *b) { (void)a; (void)b; return -1; }
int dump_remove_tree(const char *p) { (void)p; return 0; }
int dir_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
int file_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISREG(s.st_mode); }
void mkdirs(const char *p) { char t[512]; snprintf(t, sizeof(t), "%s", p); for (char *s = t + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(t, 0777); *s = '/'; } mkdir(t, 0777); }
static void step(const char *w, int a, int b) { (void)w; (void)a; (void)b; }
#define OK(x) do { if (!(x)) { failed++; printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

#define SELF "\x4f\x15\x3d\x1d"
/* An image: blocks of 64 KB; block 0 the header, 1 the inodes, then one per
   file or folder. "a/b" needs "a/" before it. */
typedef struct { const char *path, *data; } item_t;
static void put(const char *path, const void *b, size_t n) { FILE *f = fopen(path, "wb"); fwrite(b, 1, n, f); fclose(f); }
static void image(const char *out, const item_t *it, int n)
{
    enum { B = 0x10000 };
    uint8_t *m = calloc((size_t)n + 4, B);
    struct pfs_header_t *h = (void *)m;
    struct di_d32 *ino = (void *)(m + B);
    size_t used[8200] = {0};
    h->blocksz = B; h->ndinode = (uint64_t)n + 2; h->ndinodeblock = 1; h->superroot_ino = 0;
    for (int i = 0; i < n + 2; i++) { ino[i].blocks = 1; ino[i].db[0] = (uint32_t)i + 2; ino[i].size = B; }
    #define ENTRY(dir, no, ty, nm) do { struct dirent_t e = { (uint32_t)(no), ty, (uint32_t)strlen(nm), (uint32_t)((sizeof(e) + strlen(nm) + 8) & ~7ul) }; \
        uint8_t *at = m + (size_t)((dir) + 2) * B + used[dir]; memcpy(at, &e, sizeof(e)); memcpy(at + sizeof(e), nm, strlen(nm)); used[dir] += e.entsize; } while (0)
    ENTRY(0, 1, 3, "uroot");
    for (int i = 0; i < n; i++) {
        char p[256]; snprintf(p, sizeof(p), "%s", it[i].path);
        int is_dir = p[strlen(p) - 1] == '/', dir = 1;
        if (is_dir) p[strlen(p) - 1] = 0;
        char *name = strrchr(p, '/');
        if (name) { *name++ = 0; for (int k = 0; k < i; k++) if (!strncmp(it[k].path, p, strlen(p)) && !strcmp(it[k].path + strlen(p), "/")) dir = k + 2; }
        else name = p;
        ENTRY(dir, i + 2, is_dir ? 3 : 2, name);
        if (!is_dir) { ino[i + 2].size = strlen(it[i].data); memcpy(m + (size_t)(i + 4) * B, it[i].data, strlen(it[i].data)); }
        char s[400]; snprintf(s, sizeof(s), "sbx/%s/%s", strstr(out, "patch") ? "G-patch0" : "G-app0", it[i].path);
        if (is_dir) mkdirs(s); else put(s, it[i].data, strlen(it[i].data));
    }
    put(out, m, (size_t)(n + 4) * B);
    free(m);
}
static int has(const char *path, const char *data)
{ char b[256] = ""; FILE *f = fopen(path, "rb"); if (!f) return 0; size_t n = fread(b, 1, 255, f); fclose(f); return n == strlen(data) && !memcmp(b, data, n); }

/* what the helper on the console does: decrypted files in work/, and its report */
static pid_t helper(const char *const *good, int n)
{
    pid_t pid;
    int ready[2]; char c;
    (void)!pipe(ready);
    if ((pid = fork())) { close(ready[1]); (void)!read(ready[0], &c, 1); close(ready[0]); return pid; }
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(ELFLDR_PORT), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(l, (void *)&a, sizeof(a)) || listen(l, 1)) _exit(1);
    (void)!write(ready[1], "x", 1);
    int s = accept(l, NULL, NULL);
    while (read(s, &c, 1) > 0) ;
    dprintf(s, "> STEP A executables of G-app0\n> %d files, 1 MB\n", n);
    for (int i = 0; i < n; i++) {
        char p[300], d[300]; snprintf(p, sizeof(p), "work/%s", good[i]); snprintf(d, sizeof(d), "%s", p); *strrchr(d, '/') = 0; mkdirs(d);
        snprintf(d, sizeof(d), "\x7f" "ELF %s", good[i]); put(p, d, strlen(d));
        dprintf(s, "> GOOD %s, %zu bytes, saved\n", good[i], strlen(d));
    }
    dprintf(s, "> END %d of %d\n", n, n);
    _exit(0);
}

int main(void)
{
    static const item_t app[] = { {"eboot.bin", SELF "old eboot"}, {"Media/", ""}, {"Media/Modules/", ""},
        {"Media/Modules/il2Cpp.prx", SELF "old il2cpp"}, {"Media/Modules/only_game.prx", SELF "game"}, {"Media/data", "old data"} };
    static const item_t patch[] = { {"eboot.bin", SELF "new eboot"}, {"media/", ""}, {"media/Modules/", ""},
        {"media/Modules/Il2Cpp.prx", SELF "new il2cpp, longer"}, {"media/Modules/New.prx", SELF "new"}, {"media/data", "new data"}, {"media/Extra/", ""}, {"media/Extra/x", "x"} };
    static const char *const good[] = { "G-app0/eboot.bin", "G-app0/Media/Modules/il2Cpp.prx", "G-app0/Media/Modules/only_game.prx",
        "G-patch0/eboot.bin", "G-patch0/media/Modules/Il2Cpp.prx", "G-patch0/media/Modules/New.prx" };
    gpudec_result_t r;
    char err[200];
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdirs("sbx/G-app0"); mkdirs("sbx/G-patch0"); mkdirs("work");
    image("app.pfs", app, 6);
    image("patch.pfs", patch, 8);

    selflist_reset(); sums_reset(1);
    OK(unpfs("app.pfs", "d/G", NULL) == 0);
    spelling_begin("d/G");
    OK(unpfs("patch.pfs", "d/G", NULL) == 0);
    spelling_end();
    (void)!system("cd d/G && find . -type f | sort | sed 's/^/   /'");
    OK(!dir_exists("d/G/media") && !file_exists("d/G/Media/Modules/Il2Cpp.prx"));
    OK(has("d/G/Media/Modules/il2Cpp.prx", SELF "new il2cpp, longer") && has("d/G/Media/data", "new data") && has("d/G/Media/Extra/x", "x"));
    (void)!system("rm -rf d2 && cp -r d d2");

    /* the list a crash while decrypting leaves behind is enough to go on */
    OK(sums_write("d", step) == 6);
    OK(system("cd d/G && grep -v '^#' ../G.sha256 | sha256sum -c --quiet && cp ../G.sha256 ../../d2/") == 0);

    pid_t pid = helper(good, 6);
    OK(gpudec_run("G-app0", "d/G", "G-patch0", "d/G", 0, step, &r, err, sizeof(err)) == 0);
    waitpid(pid, NULL, 0);
    printf("   %d files, %d good, %d still encrypted\n", r.files, r.good, r.encrypted);
    OK(r.files == 4 && r.good == 4 && r.encrypted == 0);
    OK(has("d/G/Media/Modules/il2Cpp.prx", "\x7f" "ELF G-patch0/media/Modules/Il2Cpp.prx") && has("d/G/eboot.bin", "\x7f" "ELF G-patch0/eboot.bin"));
    OK(has("d/G/Media/Modules/only_game.prx", "\x7f" "ELF G-app0/Media/Modules/only_game.prx"));
    OK(sums_write("d", step) == 6);
    OK(system("cd d/G && grep -v '^#' ../G.sha256 | sha256sum -c --quiet") == 0);

    /* all of it still encrypted: a resume takes each from where it comes from */
    selflist_reset(); sums_reset(1);
    OK(sums_load("d2/G") == 0);
    int todo = gpudec_resume("G-app0", "d2/G", "G-patch0", "d2/G", step, err, sizeof(err));
    if (todo < 0) printf("   resume: %s\n", err);
    OK(todo == 4);
    OK(system("sort " GPUDEC_ONLY " | tr '\\n' ' ' | grep -qx 'G-app0/Media/Modules/only_game.prx G-patch0/eboot.bin G-patch0/media/Modules/Il2Cpp.prx G-patch0/media/Modules/New.prx '") == 0);
    printf("%s\n", failed ? "FAILED" : "all good");
    return failed != 0;
}
