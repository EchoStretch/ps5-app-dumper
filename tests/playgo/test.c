/* PS4 games with parts that never arrived: what is left out, what is refused,
   and that nothing is read where the console has no data - there it can hang.
   The packages are made up, laid out like real ones: parts are whole blocks of
   64 KiB, and most share their last block with the next. Run by
   "make -C tests/playgo". */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "app_scan.h"
#include "gpudec.h"
#undef  SANDBOX_PATH
#define SANDBOX_PATH "./sbx"
#undef  GPUDEC_WORK
#define GPUDEC_WORK "work"
#define PS4_PARTS_ROOTS "drive1", "user"
static int g_firmware = 0x1400;
static int firmware(void) { return g_firmware; }
static long boot_time(void) { return 1000; }
#define ELFLDR_PORT 19021
#define QUIET_MAX 5
#include "../../source/gpudec.c"
#include "../../source/ps4_parts.c"
#include "decrypt.h"
#include "ps4_backport.h"
#include "ps4_dumper.h"
#include "ps5_backport.h"
#include "ps5_dumper.h"
#include "selfpager.h"
#include "sums.h"

const unsigned char gpudec_elf[4] = "abc"; const size_t gpudec_elf_len = 4;
int g_enable_logging = 1; char g_log_path[512] = "log.txt";
static int failed;
static const char *g_case = "";
static int g_left_out_lines;
int write_log(const char *p, const char *f, ...) { (void)p; g_left_out_lines += !strncmp(f, "Not installed", 13); return 0; }
void printf_notification(const char *f, ...) { (void)f; }
void printf_notification_quiet(const char *f, ...) { (void)f; }
const char *get_app_data_path(void) { return ""; }
int playgo_skip(const char *p) { (void)p; return 0; }
int app_running_id(void) { return 0; }
int app_close_running(char *a, size_t b) { (void)a; (void)b; return -1; }
int elf2fself(const char *a, const char *b) { (void)a; (void)b; return -1; }
int dump_remove_tree(const char *p) { (void)p; return 0; }
int selfpager_blocked(void) { return 0; }
int ps4_backport_recursive(const char *p) { (void)p; return 0; }
int ps4_backport_param_sfo(const char *p) { (void)p; return 0; }
int ps5_backport_recursive(const char *p) { (void)p; return 0; }
int ps5_backport_param_json(const char *p) { (void)p; return 0; }
/* below 14.00: counts the executables that are opened, and those that are not here */
static int g_decrypted, g_decrypted_gone;
int decrypt_self(int fd, char **data, uint64_t *size)
{
    struct stat st, gone;
    (void)data; (void)size;
    g_decrypted++;
    if (!fstat(fd, &st) && !stat("sbx/CUSA00001-app0/lang/de.prx", &gone) && st.st_ino == gone.st_ino) g_decrypted_gone++;
    return DECRYPT_ERROR_INPUT_NOT_SELF;
}
int dir_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
int file_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISREG(s.st_mode); }
void mkdirs(const char *p) { char t[512]; snprintf(t, sizeof(t), "%s", p); for (char *s = t + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(t, 0777); *s = '/'; } mkdir(t, 0777); }
static void step(const char *w, int a, int b) { (void)w; (void)a; (void)b; }
#define OK(x) do { if (!(x)) { failed++; printf("FAILED %s, line %d: %s\n", g_case, __LINE__, #x); } } while (0)

/* ----------------------------------------------------------------- */
/*  Every read of the code under test comes through here              */
/* ----------------------------------------------------------------- */
#define B 0x10000u
static struct { ino_t ino; uint64_t from, to; } g_forbidden[16];
static int g_forbidden_count, g_reads_in_holes;
#undef pread
ssize_t pread(int, void *, size_t, off_t);
ssize_t watched_pread(int fd, void *buf, size_t n, off_t at)
{
    struct stat st;
    if (fstat(fd, &st) == 0)
        for (int i = 0; i < g_forbidden_count; i++)
            if (st.st_ino == g_forbidden[i].ino && (uint64_t)at < g_forbidden[i].to && (uint64_t)at + n > g_forbidden[i].from) g_reads_in_holes++;
    return pread(fd, buf, n, at);
}

/* ----------------------------------------------------------------- */
/*  A package, its bitmap, its image and the mounted folder           */
/* ----------------------------------------------------------------- */
#define SELF "\x4f\x15\x3d\x1d"
#define META 4      /* blocks of an image before its first item: header, inodes, two folders */
typedef struct { const char *path; char fill; uint32_t size; } item_t;   /* "lang/" is a folder */
enum { WHOLE, NEVER, HALF, ONE_BLOCK };       /* the last: only its first block is here */
typedef struct { int image_blocks, package_blocks, state, apart; } layout_t;   /* apart: shares no block with the one before */
typedef void (*tweak_t)(uint8_t *playgo, uint8_t *bitmap);

static void put(const char *path, const void *b, size_t n)
{ char d[512]; snprintf(d, sizeof(d), "%s", path); *strrchr(d, '/') = 0; mkdirs(d); FILE *f = fopen(path, "wb"); fwrite(b, 1, n, f); fclose(f); }
static void le(uint8_t *p, uint64_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void be(uint8_t *p, uint64_t v, int n) { for (int i = 0; i < n; i++) p[n - 1 - i] = (uint8_t)(v >> (8 * i)); }

static void entry(uint8_t *dir, size_t *used, uint32_t ino, uint32_t type, const char *name)
{
    struct dirent_t e = { ino, type, (uint32_t)strlen(name), (uint32_t)((sizeof(e) + strlen(name) + 8) & ~7ul) };
    memcpy(dir + *used, &e, sizeof(e));
    memcpy(dir + *used + sizeof(e), name, strlen(name));
    *used += e.entsize;
}

static void make_image(const char *kind, const item_t *it, int n)
{
    uint8_t *m = calloc(64, B);
    struct pfs_header_t *h = (void *)m;
    struct di_d32 *ino = (void *)(m + B);
    size_t used[32] = {0};
    char path[300];
    uint32_t at = META;
    h->blocksz = B; h->ndinode = (uint64_t)n + 2; h->ndinodeblock = 1;
    for (int i = 0; i < 2; i++) { ino[i].blocks = 1; ino[i].db[0] = (uint32_t)i + 2; ino[i].size = B; }
    entry(m + 2 * B, &used[0], 1, 3, "uroot");
    for (int i = 0; i < n; i++) {
        char p[128]; snprintf(p, sizeof(p), "%s", it[i].path);
        const int is_dir = p[strlen(p) - 1] == '/';
        int dir = 1;
        if (is_dir) p[strlen(p) - 1] = 0;
        char *name = strrchr(p, '/');
        if (name) { *name++ = 0; for (int k = 0; k < i; k++) if (!strncmp(it[k].path, p, strlen(p)) && !strcmp(it[k].path + strlen(p), "/")) dir = k + 2; }
        else name = p;
        ino[i + 2].blocks = is_dir ? 1 : (it[i].size + B - 1) / B;
        ino[i + 2].db[0] = at;
        ino[i + 2].size = is_dir ? B : it[i].size;
        entry(m + (size_t)ino[dir].db[0] * B, &used[dir], (uint32_t)i + 2, is_dir ? 3 : 2, name);
        snprintf(path, sizeof(path), "sbx/CUSA00001-%s0/%s", kind, it[i].path);
        if (is_dir) mkdirs(path);
        else {
            memset(m + (size_t)at * B, it[i].fill, it[i].size);
            if (it[i].size >= 4 && strstr(it[i].path, ".prx")) memcpy(m + (size_t)at * B, SELF, 4);
            put(path, m + (size_t)at * B, it[i].size);
        }
        at += ino[i + 2].blocks;
    }
    snprintf(path, sizeof(path), "sbx/CUSA00001-%s0-nest/pfs_image.dat", kind);
    put(path, m, (size_t)at * B);
    free(m);
}

/* Marks what is not here in the bitmap, and as not to be read in the image. */
static void make_package(const char *kind, const layout_t *l, int n, tweak_t tweak)
{
    uint8_t *pkg = calloc(1, B), bitmap[256 + 64 + 32] = "pdbm", *playgo = pkg + 0x3000;
    char path[300];
    struct stat st = {0};
    const uint32_t outer = 0x100, inner = outer + 16 * (uint32_t)n, size = inner + 16 * (uint32_t)n;
    be(pkg, 0x7F434E54, 4); be(pkg + 0x12, 1, 2); be(pkg + 0x18, 0x2000, 4);
    be(pkg + 0x2000, 0x1001, 4); be(pkg + 0x2010, 0x3000, 4); be(pkg + 0x2014, size, 4);
    memcpy(playgo, "plgo", 4); le(playgo + 0x0c, (uint64_t)n, 2);
    le(playgo + 0xd8, outer, 4); le(playgo + 0xdc, 16 * (uint32_t)n, 4);
    le(playgo + 0xf8, inner, 4); le(playgo + 0xfc, 16 * (uint32_t)n, 4);

    snprintf(path, sizeof(path), "sbx/CUSA00001-%s0-nest/pfs_image.dat", !strcmp(kind, "app") ? "app" : "patch");
    stat(path, &st);
    uint64_t in = 0;
    int out = 0;
    memset(bitmap + 256, 0xff, 64);
    for (int i = 0; i < n; i++) {
        if (l[i].apart) out++;
        le(playgo + outer + 16 * i, (uint64_t)out * B, 8); le(playgo + outer + 16 * i + 8, (uint64_t)l[i].package_blocks * B, 8);
        le(playgo + inner + 16 * i, in, 8); le(playgo + inner + 16 * i + 8, (uint64_t)l[i].image_blocks * B, 8);
        const uint64_t to = in + (uint64_t)l[i].image_blocks * B;
        if (l[i].state == NEVER) { g_forbidden[g_forbidden_count].ino = st.st_ino; g_forbidden[g_forbidden_count].from = in; g_forbidden[g_forbidden_count++].to = to; }
        for (int b = out; b < out + l[i].package_blocks; b++) {
            const int shared = (i && !l[i].apart && b == out && l[i - 1].state == WHOLE) ||
                               (i + 1 < n && !l[i + 1].apart && b == out + l[i].package_blocks - 1 && l[i + 1].state == WHOLE);
            const int here = l[i].state == WHOLE || (l[i].state == HALF && b <= out + 1) || (l[i].state == ONE_BLOCK && b == out);
            if (!shared && !here) bitmap[256 + b / 8] &= (uint8_t)~(0x80 >> (b % 8));
        }
        in = to;
        out += l[i].package_blocks - 1;
    }
    le(bitmap + 0x22, (uint64_t)out + 1, 4);
    if (tweak) tweak(playgo, bitmap);
    snprintf(path, sizeof(path), "user/%s/CUSA00001/%s.pkg", kind, kind);
    put(path, pkg, B);
    snprintf(path, sizeof(path), "user/%s/CUSA00001/%s.pbm", kind, kind);
    put(path, bitmap, sizeof(bitmap));
    free(pkg);
}

/* ----------------------------------------------------------------- */
/*  The titles                                                        */
/* ----------------------------------------------------------------- */
#define APP   "CUSA00001-app0"
#define PATCH "CUSA00001-patch0"
#define N(a) ((int)(sizeof(a) / sizeof(*(a))))
/* one block each, from block 4 on */
static const item_t game[] = { {"eboot.prx", 'e', 5000}, {"data", 'd', 6000}, {"lang/", 0, 0}, {"lang/de.prx", 'g', 7000}, {"lang/fr", 'f', 8000}, {"lang/it", 'i', 9000} };
static const item_t update[] = { {"eboot.prx", 'E', 5100}, {"lang/", 0, 0}, {"lang/de.prx", 'G', 7100}, {"lang/fr", 'F', 8100} };
enum { ALL = 5000 + 6000 + 7000 + 8000 + 9000 };

static void game_with(int de, int fr, int it, tweak_t tweak)
{ const layout_t l[] = { {META + 3, 5, WHOLE}, {1, 6, de}, {1, 6, fr}, {1, 6, it} }; make_image("app", game, N(game)); make_package("app", l, N(l), tweak); }
static void update_with(int de, int fr)
{ const layout_t l[] = { {META + 2, 5, WHOLE}, {1, 6, de}, {1, 6, fr} }; make_image("patch", update, N(update)); make_package("patch", l, N(l), NULL); }

static int dump(const char *patch, int split)
{
    selflist_reset(); sums_reset(1);
    g_split_mode = split;
    return dump_ps4_cusa_app("./sbx", APP, patch, "d", 1, 0, 0);
}
/* 1: the dump has the file, whole and with this content */
static int has(const char *path, char fill, uint32_t size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *b = malloc(B);
    const size_t n = fread(b, 1, B, f);
    const int ok = n == size && b[4] == fill && b[n - 1] == fill;
    fclose(f); free(b);
    return ok;
}
static int only_game(void) { return has("d/CUSA00001/eboot.prx", 'e', 5000) && has("d/CUSA00001/data", 'd', 6000); }
static int everything(void)
{ return only_game() && has("d/CUSA00001/lang/de.prx", 'g', 7000) && has("d/CUSA00001/lang/fr", 'f', 8000) && has("d/CUSA00001/lang/it", 'i', 9000); }

static void one_language_missing(void)
{
    game_with(NEVER, WHOLE, WHOLE, NULL);
    OK(dump("", 0) == 0);
    OK(only_game() && has("d/CUSA00001/lang/fr", 'f', 8000) && has("d/CUSA00001/lang/it", 'i', 9000));
    OK(!file_exists("d/CUSA00001/lang/de.prx") && g_reads_in_holes == 0);
    OK(ps4_parts_incomplete() && ps4_parts_left_out() == 1 && ps4_parts_bytes() == ALL - 7000);
    OK(ps4_parts_has_holes("./sbx/" APP "/lang/de.prx") && !ps4_parts_has_holes("./sbx/" PATCH "/lang/de.prx"));
    /* a list of what was copied, for the helper */
    char err[200] = "";
    OK(gpudec_resume(APP, "d/CUSA00001", "", "", step, err, sizeof(err)) == 1);
    OK(system("grep -qx '" APP "/eboot.prx' " GPUDEC_ONLY) == 0 && selflist_count() == 1);
    OK(sums_write("d", step) == 4 && system("grep -qx '# NOT INSTALLED lang/de.prx' d/CUSA00001.sha256") == 0);
}
static void neighbours_missing(void)
{
    game_with(NEVER, NEVER, WHOLE, NULL);
    OK(ps4_parts_load(APP, "", 0) == 0);
    const pfs_holes_t *h = ps4_parts_holes(0);
    OK(h && h->count == 1 && h->at[0].from == 7 * B && h->at[0].to == 9 * B && h->end == 10 * B);
    OK(ps4_parts_left_out() == 2 && g_reads_in_holes == 0);
}
/* each line of the log is written out to the drive on its own */
static void one_line_for_a_folder(void)
{
    game_with(NEVER, NEVER, WHOLE, NULL);
    OK(dump("", 0) == 0 && g_left_out_lines == 1);
    OK(sums_write("d", step) == 3 && system("grep -c '^# NOT INSTALLED lang/' d/CUSA00001.sha256 | grep -qx 2") == 0);
}
/* a part that has no block for itself is gone with the one it shares */
static void small_part_missing(void)
{
    const layout_t l[] = { {META + 3, 5, WHOLE}, {1, 2, NEVER}, {1, 6, NEVER}, {1, 6, WHOLE} };
    make_image("app", game, N(game)); make_package("app", l, N(l), NULL);
    OK(ps4_parts_load(APP, "", 0) == 0);
    const pfs_holes_t *h = ps4_parts_holes(0);
    OK(h && h->count == 1 && h->at[0].from == 7 * B && h->at[0].to == 9 * B);
}
/* a first block that no neighbour wants is the part's own */
static void one_own_block_arrived(void)
{
    const layout_t l[] = { {META + 3, 5, WHOLE}, {1, 6, ONE_BLOCK, 1}, {1, 6, WHOLE}, {1, 6, WHOLE} };
    make_image("app", game, N(game)); make_package("app", l, N(l), NULL);
    OK(ps4_parts_load(APP, "", 0) == -1);
    const layout_t gone[] = { {META + 3, 5, WHOLE}, {1, 6, NEVER, 1}, {1, 6, WHOLE}, {1, 6, WHOLE} };
    make_package("app", gone, N(gone), NULL);
    OK(ps4_parts_load(APP, "", 0) == 0 && ps4_parts_left_out() == 1);
}
/* below 14.00 the executables are opened one by one, those that are here */
static void old_firmware_decrypts_what_is_here(void)
{
    g_firmware = 0x1200;
    game_with(NEVER, WHOLE, WHOLE, NULL);
    OK(dump("", 0) == 0 && !file_exists("d/CUSA00001/lang/de.prx"));
    OK(g_decrypted == 1 && g_decrypted_gone == 0);
    game_with(WHOLE, WHOLE, WHOLE, NULL);
    OK(dump("", 0) == 0 && g_decrypted == 3 && g_decrypted_gone == 1);
}
static void half_arrived(void)
{
    game_with(HALF, WHOLE, WHOLE, NULL);
    OK(dump("", 0) == DUMP_PARTS_UNKNOWN && !dir_exists("d"));
    OK(ps4_parts_incomplete() && !ps4_parts_holes(0) && ps4_parts_bytes() == 0);
}
/* older firmware dumps it as it is, as it always did */
static void half_arrived_old_firmware(void)
{
    g_firmware = 0x1200;
    game_with(HALF, WHOLE, WHOLE, NULL);
    OK(dump("", 0) == 0 && everything());
}
static void file_across_the_edge_title(void)
{
    static const item_t it[] = { {"eboot.prx", 'e', 5000}, {"big", 'b', 2 * B}, {"c", 'c', 100} };
    const layout_t l[] = { {META + 2, 5, WHOLE}, {1, 6, NEVER}, {1, 6, WHOLE} };
    make_image("app", it, N(it)); make_package("app", l, N(l), NULL);
}
static void file_across_the_edge(void)
{
    file_across_the_edge_title();
    OK(dump("", 0) == DUMP_PARTS_UNKNOWN && !dir_exists("d"));
}
/* holes that are not understood are none: nothing is left out */
static void file_across_the_edge_old_firmware(void)
{
    struct stat st;
    g_firmware = 0x1200;
    file_across_the_edge_title();
    OK(dump("", 0) == 0 && has("d/CUSA00001/eboot.prx", 'e', 5000) && has("d/CUSA00001/c", 'c', 100));
    OK(stat("d/CUSA00001/big", &st) == 0 && st.st_size == 2 * B);
}
static void image_longer_than_the_tables(void)
{
    const layout_t l[] = { {META + 3, 5, WHOLE}, {1, 6, NEVER}, {1, 6, WHOLE} };    /* nothing on lang/it */
    make_image("app", game, N(game)); make_package("app", l, N(l), NULL);
    OK(ps4_parts_load(APP, "", 0) == -1);
}
static void folder_missing(void)
{
    const layout_t l[] = { {META + 2, 5, WHOLE}, {4, 6, NEVER} };
    make_image("app", game, N(game)); make_package("app", l, N(l), NULL);
    OK(ps4_parts_load(APP, "", 0) == -1 && g_reads_in_holes == 0);
}
/* an entry at the end of a block, its name in the next one, which is not here */
static void name_missing(void)
{
    game_with(NEVER, WHOLE, WHOLE, NULL);
    FILE *f = fopen("sbx/" APP "-nest/pfs_image.dat", "r+b");
    const struct dirent_t first = { 6, 2, 2, B - sizeof(first) }, second = { 5, 2, 6, 24 };
    fseek(f, 6 * B, SEEK_SET); fwrite(&first, sizeof(first), 1, f); fwrite("fr", 1, 2, f);
    fseek(f, 7 * B - (long)sizeof(second), SEEK_SET); fwrite(&second, sizeof(second), 1, f);
    fclose(f);
    OK(ps4_parts_load(APP, "", 0) == -1 && g_reads_in_holes == 0);
}
/* a list that fills its blocks to the end: what follows is not part of it */
static void two_block_folder(uint64_t size)
{
    static const item_t it[] = { {"eboot.prx", 'e', 5000}, {"lang/", 0, 0}, {"pad", 'p', 100}, {"lang/de", 'g', 7000}, {"lang/fr", 'f', 8000} };
    const layout_t l[] = { {META + 3, 5, WHOLE}, {1, 6, NEVER}, {1, 6, WHOLE} };
    make_image("app", it, N(it)); make_package("app", l, N(l), NULL);
    FILE *f = fopen("sbx/" APP "-nest/pfs_image.dat", "r+b");
    const struct dirent_t de = { 5, 2, 2, B }, fr = { 6, 2, 2, B };
    struct di_d32 node;
    fseek(f, B + 3 * (long)sizeof(node), SEEK_SET); OK(fread(&node, sizeof(node), 1, f) == 1 && node.db[0] == 5);
    node.blocks = 2; node.size = size;
    fseek(f, B + 3 * (long)sizeof(node), SEEK_SET); fwrite(&node, sizeof(node), 1, f);
    fseek(f, 5 * B, SEEK_SET); fwrite(&de, sizeof(de), 1, f); fwrite("de", 1, 2, f);
    fseek(f, 6 * B, SEEK_SET); fwrite(&fr, sizeof(fr), 1, f); fwrite("fr", 1, 2, f);
    fclose(f);
}
static void full_folder(void)
{
    two_block_folder(2 * B);
    OK(ps4_parts_load(APP, "", 0) == 0 && ps4_parts_left_out() == 1 && g_reads_in_holes == 0);
}
/* all blocks of a folder are read, also when its size speaks of one */
static void folder_with_size_of_one_block(void)
{
    two_block_folder(B);
    OK(dump("", 0) == 0 && has("d/CUSA00001/lang/fr", 'f', 8000) && !file_exists("d/CUSA00001/lang/de"));
}
static void header_missing(void)
{
    const layout_t l[] = { {0, 5, WHOLE}, {META + 3, 6, NEVER}, {3, 6, WHOLE} };
    make_image("app", game, N(game)); make_package("app", l, N(l), NULL);
    OK(ps4_parts_load(APP, "", 0) == -1 && g_reads_in_holes == 0);
}
static void inodes_missing(void)
{
    const layout_t l[] = { {1, 5, WHOLE}, {1, 6, NEVER}, {8, 6, WHOLE} };
    make_image("app", game, N(game)); make_package("app", l, N(l), NULL);
    OK(ps4_parts_load(APP, "", 0) == -1 && g_reads_in_holes == 0);
}

static void bad_magic(uint8_t *p, uint8_t *b)     { (void)b; p[3] = 'x'; }
static void bad_count(uint8_t *p, uint8_t *b)     { (void)b; le(p + 0x0c, 0xffff, 2); }
static void huge_count(uint8_t *p, uint8_t *b)    { (void)b; le(p + 0x0c, 0xffff, 2); le(p + 0xdc, 0xffff0, 4); le(p + 0xfc, 0xffff0, 4); }
static void short_outer(uint8_t *p, uint8_t *b)   { (void)b; le(p + 0xdc, 3 * 16, 4); }
static void part_outside(uint8_t *p, uint8_t *b)  { (void)b; le(p + 0x100 + 3 * 16, ~0ull - B + 1, 8); }
static void no_parts(uint8_t *p, uint8_t *b)      { (void)b; le(p + 0x0c, 0, 2); le(p + 0xdc, 0, 4); le(p + 0xfc, 0, 4); }
static void bad_outer(uint8_t *p, uint8_t *b)     { (void)b; le(p + 0xd8, 0xfffffff0u, 4); }
static void bad_inner(uint8_t *p, uint8_t *b)     { (void)b; le(p + 0xf8, 0x100 + 8 * 16 - 8, 4); }
static void short_inner(uint8_t *p, uint8_t *b)   { (void)b; le(p + 0xfc, 3 * 16, 4); }
static void past_package(uint8_t *p, uint8_t *b)  { (void)b; le(p + 0x100 + 3 * 16 + 8, 99 * B, 8); }
static void huge_part(uint8_t *p, uint8_t *b)     { (void)b; le(p + 0x100 + 3 * 16 + 8, ~0ull, 8); }
static void gap_in_image(uint8_t *p, uint8_t *b)  { (void)b; le(p + 0x100 + 4 * 16 + 3 * 16, 10 * B, 8); }
static void overlap(uint8_t *p, uint8_t *b)       { (void)b; le(p + 0x100 + 4 * 16 + 3 * 16, 8 * B, 8); }
static void nobodys_block(uint8_t *p, uint8_t *b) { (void)p; const uint32_t n = u32(b + 0x22); le(b + 0x22, n + 1, 4); b[256 + n / 8] &= (uint8_t)~(0x80 >> (n % 8)); }
static void broken_tables(void)
{
    static const tweak_t broken[] = { bad_magic, bad_count, huge_count, short_outer, part_outside, no_parts, bad_outer, bad_inner, short_inner, past_package,
                                      huge_part, gap_in_image, overlap, nobodys_block };
    for (int i = 0; i < N(broken); i++) {
        game_with(NEVER, WHOLE, WHOLE, broken[i]);
        const int rc = ps4_parts_load(APP, "", 0);
        if (rc != -1) printf("   broken table %d was believed\n", i);
        OK(rc == -1 && ps4_parts_incomplete() && !ps4_parts_holes(0));
    }
}
/* the table itself lies in the package's first block */
static void table_missing(void)
{
    struct stat st;
    uint8_t first;
    game_with(NEVER, WHOLE, WHOLE, NULL);
    FILE *f = fopen("user/app/CUSA00001/app.pbm", "r+b");
    fseek(f, 256, SEEK_SET); first = (uint8_t)fgetc(f) & 0x7f;
    fseek(f, 256, SEEK_SET); fputc(first, f);
    fclose(f);
    OK(stat("user/app/CUSA00001/app.pkg", &st) == 0);
    g_forbidden[g_forbidden_count].ino = st.st_ino;
    g_forbidden[g_forbidden_count++].to = B;
    OK(ps4_parts_load(APP, "", 0) == -1 && g_reads_in_holes == 0);
}
/* or it lies further back, in a block of its own that is not here */
static void far_table_missing(void)
{
    uint8_t at[4], *b = calloc(1, 0x200);
    struct stat st;
    game_with(NEVER, WHOLE, WHOLE, NULL);
    FILE *f = fopen("user/app/CUSA00001/app.pkg", "r+b");
    fseek(f, 0x3000, SEEK_SET); OK(fread(b, 1, 0x200, f) == 0x200);
    fseek(f, 7 * B, SEEK_SET); fwrite(b, 1, 0x200, f);
    be(at, 7 * B, 4); fseek(f, 0x2010, SEEK_SET); fwrite(at, 1, 4, f);
    fclose(f); free(b);
    OK(stat("user/app/CUSA00001/app.pkg", &st) == 0);
    g_forbidden[g_forbidden_count].ino = st.st_ino;
    g_forbidden[g_forbidden_count].from = 7 * B;
    g_forbidden[g_forbidden_count++].to = 8 * B;
    OK(ps4_parts_load(APP, "", 0) == -1 && g_reads_in_holes == 0);
}
/* a bitmap that is there but says nothing: not taken for complete */
static void broken_bitmaps(void)
{
    static const struct { long at; uint8_t with[4]; int cut; } broken[] = { {0, "xdbm", 0}, {0x22, {0}, 0}, {0x22, {0, 1, 0, 0}, 266}, {0, "pdbm", 100} };
    for (int i = 0; i < N(broken); i++) {
        game_with(NEVER, WHOLE, WHOLE, NULL);
        FILE *f = fopen("user/app/CUSA00001/app.pbm", "r+b");
        fseek(f, broken[i].at, SEEK_SET); fwrite(broken[i].with, 1, 4, f);
        fclose(f);
        if (broken[i].cut) OK(truncate("user/app/CUSA00001/app.pbm", broken[i].cut) == 0);
        const int rc = ps4_parts_load(APP, "", 0);
        if (rc != -1) printf("   broken bitmap %d was believed\n", i);
        OK(rc == -1 && ps4_parts_incomplete());
    }
    game_with(NEVER, WHOLE, WHOLE, NULL);
    unlink("user/app/CUSA00001/app.pkg");
    OK(ps4_parts_load(APP, "", 0) == -1 && ps4_parts_incomplete());
}
static void copy(const char *from, const char *to)
{ char b[1024]; FILE *f = fopen(from, "rb"); const size_t n = fread(b, 1, sizeof(b), f); fclose(f); put(to, b, n); }
/* a bitmap left behind on the drive the title was moved from */
static void leftover_bitmaps(void)
{
    game_with(WHOLE, WHOLE, WHOLE, NULL);
    copy("user/app/CUSA00001/app.pbm", "drive1/app/CUSA00001/app.pbm");
    game_with(NEVER, WHOLE, WHOLE, NULL);
    OK(ps4_parts_load(APP, "", 0) == 0 && ps4_parts_incomplete() && ps4_parts_left_out() == 1);
    copy("user/app/CUSA00001/app.pbm", "drive1/app/CUSA00001/app.pbm");
    game_with(WHOLE, WHOLE, WHOLE, NULL);
    OK(ps4_parts_load(APP, "", 0) == 0 && !ps4_parts_incomplete());
}
/* what is all here is dumped whatever its tables say */
static void complete_with_broken_table(void)
{
    game_with(WHOLE, WHOLE, WHOLE, bad_magic);
    OK(dump("", 0) == 0 && everything() && !ps4_parts_incomplete() && ps4_parts_left_out() == 0);
    update_with(WHOLE, NEVER);
    OK(ps4_parts_load(APP, PATCH, 3) == 0 && !ps4_parts_holes(0) && ps4_parts_left_out() == 1);
}
static void no_bitmap(void)
{
    game_with(NEVER, WHOLE, WHOLE, NULL);
    unlink("user/app/CUSA00001/app.pbm");
    OK(dump("", 0) == 0 && everything() && !ps4_parts_incomplete());
}

static void update_alone(void)
{
    game_with(NEVER, WHOLE, WHOLE, NULL);
    update_with(WHOLE, WHOLE);
    OK(ps4_parts_load(APP, PATCH, 2) == 0);
    OK(ps4_parts_incomplete() && ps4_parts_bytes() == 5100 + 7100 + 8100 && ps4_parts_left_out() == 0);
    OK(ps4_parts_load(APP, PATCH, 3) == 0 && ps4_parts_bytes() == ALL - 7000 + 5100 + 7100 + 8100);
}
static void update_alone_game_half_arrived(void)
{
    game_with(HALF, WHOLE, WHOLE, NULL);
    update_with(WHOLE, WHOLE);
    OK(ps4_parts_load(APP, PATCH, 2) == 0 && ps4_parts_incomplete());
    OK(ps4_parts_load(APP, PATCH, 1) == -1 && ps4_parts_load(APP, PATCH, 0) == -1);
}
/* only the update's bitmap tells that something is missing */
static void update_missing_parts(void)
{
    game_with(WHOLE, WHOLE, WHOLE, NULL);
    update_with(WHOLE, NEVER);
    OK(dump(PATCH, 3) == 0 && g_reads_in_holes == 0);
    OK(has("d/CUSA00001-app0/lang/fr", 'f', 8000) && !file_exists("d/CUSA00001-patch0/lang/fr") && has("d/CUSA00001-patch0/lang/de.prx", 'G', 7100));
    OK(ps4_parts_left_out() == 1 && !ps4_parts_holes(0) && ps4_parts_holes(1));
}
static void update_not_mounted(void)
{
    game_with(WHOLE, WHOLE, WHOLE, NULL);
    update_with(HALF, WHOLE);
    OK(ps4_parts_load(APP, "", 3) == 0 && !ps4_parts_incomplete());
    OK(ps4_parts_load(APP, PATCH, 3) == -1);
}
/* the game's old file must not pass for the update's that is not here */
static void one_folder_outdated_file(void)
{
    char err[200] = "";
    game_with(WHOLE, WHOLE, NEVER, NULL);
    update_with(NEVER, WHOLE);
    OK(dump(PATCH, 0) == 0 && g_reads_in_holes == 0);
    OK(has("d/CUSA00001/eboot.prx", 'E', 5100) && has("d/CUSA00001/lang/fr", 'F', 8100));
    OK(!file_exists("d/CUSA00001/lang/de.prx") && !file_exists("d/CUSA00001/lang/it"));
    OK(selflist_count() == 1 && !strcmp(selflist_at(0), "d/CUSA00001/eboot.prx"));
    const int todo = gpudec_resume(APP, "d/CUSA00001", PATCH, "d/CUSA00001", step, err, sizeof(err));
    if (todo < 0) printf("   resume: %s\n", err);
    OK(todo == 1);
}

int main(void)
{
    static const struct { const char *name; void (*run)(void); } cases[] = {
        #define CASE(f) { #f, f }
        CASE(one_language_missing), CASE(neighbours_missing), CASE(one_line_for_a_folder), CASE(small_part_missing), CASE(one_own_block_arrived), CASE(old_firmware_decrypts_what_is_here), CASE(half_arrived), CASE(half_arrived_old_firmware),
        CASE(file_across_the_edge), CASE(file_across_the_edge_old_firmware), CASE(image_longer_than_the_tables), CASE(folder_missing), CASE(inodes_missing), CASE(name_missing), CASE(full_folder), CASE(folder_with_size_of_one_block), CASE(header_missing),
        CASE(broken_tables), CASE(table_missing), CASE(far_table_missing), CASE(broken_bitmaps), CASE(leftover_bitmaps),
        CASE(complete_with_broken_table), CASE(no_bitmap), CASE(update_alone), CASE(update_alone_game_half_arrived),
        CASE(update_missing_parts), CASE(update_not_mounted), CASE(one_folder_outdated_file),
    };
    /* side by side: a dump waits seconds for its progress thread */
    int bad = 0, status;
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = 0; i < N(cases); i++) {
        if (fork()) continue;
        g_case = cases[i].name;
        mkdirs(g_case);
        if (chdir(g_case)) _exit(1);
        cases[i].run();
        fflush(stdout);
        _exit(failed != 0);
    }
    while (wait(&status) > 0) if (status) bad++;
    if (bad) printf("%d of %d cases FAILED\n", bad, N(cases));
    else printf("all good, %d cases\n", N(cases));
    return bad != 0;
}
