/* Prints what is needed to tell which files of the running game belong to
   parts this console never installed: the names and sizes of its files, the
   PlayGo tables and the install record. Only names and sizes of the game's
   files are asked for, none of them is opened - reading one that was never
   installed can hang the console.
   nc -N <ps5> 9021 < listparts.elf > parts.txt */
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#ifndef ROOT
#define ROOT ""
#endif

static int g_files;

static void walk(const char *dir, size_t base, int depth)
{
    DIR *d = depth < 24 ? opendir(dir) : NULL;
    struct dirent *e;
    if (!d) { printf("NODIR %s\n", dir + base); return; }
    while ((e = readdir(d))) {
        char p[1024];
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p)) { printf("LONG %s\n", e->d_name); continue; }
        if (stat(p, &st)) { printf("NOSTAT %s\n", p + base); continue; }
        if (S_ISDIR(st.st_mode)) walk(p, base, depth + 1);
        else { g_files++; printf("F %llu %s\n", (unsigned long long)st.st_size, p + base); }
    }
    closedir(d);
}

static void hex(const char *path)
{
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size > (4 << 20)) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    printf("HEX %llu %s\n", (unsigned long long)st.st_size, path);
    unsigned char b[64];
    size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) {
        putchar('X');
        putchar(' ');
        for (size_t i = 0; i < n; i++) printf("%02x", b[i]);
        putchar('\n');
    }
    printf("ENDHEX\n");
    fclose(f);
}

int main(void)
{
    static const char *records[] = { "/user/app", "/mnt/ext0/user/app", "/mnt/ext1/user/app" };
    static const char *drives[] = { "/data", "/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3", "/mnt/ext0", "/mnt/ext1" };
    static const char *tables[] = { "playgo-chunk.dat", "playgo-ficm.dat", "playgo-scenario.json", "playgo-hash-table.dat" };
    const char *games = ROOT "/mnt/sandbox/pfsmnt";
    char p[1200];
    struct dirent *e;
    int found = 0;
    printf("LISTPARTS 1\n");
    DIR *d = opendir(games);
    while (d && (e = readdir(d))) {
        const size_t n = strlen(e->d_name);
        if (n != 14 || strcmp(e->d_name + 9, "-app0")) continue;
        char id[10];
        memcpy(id, e->d_name, 9);
        id[9] = 0;
        found++;
        printf("GAME %s\n", id);
        for (size_t i = 0; i < sizeof(records) / sizeof(*records); i++) {
            snprintf(p, sizeof(p), ROOT "%s/%s/app.pbm", records[i], id); hex(p);
            snprintf(p, sizeof(p), ROOT "%s/%s/app.xml", records[i], id); hex(p);
        }
        for (size_t i = 0; i < sizeof(drives) / sizeof(*drives); i++) {
            char dumps[600];
            struct dirent *x;
            snprintf(dumps, sizeof(dumps), ROOT "%s/homebrew/ps5-app-dumper/dumps", drives[i]);
            DIR *q = opendir(dumps);
            while (q && (x = readdir(q)))
                if (!strncmp(x->d_name, id, 9))
                    for (size_t t = 0; t < sizeof(tables) / sizeof(*tables); t++) {
                        snprintf(p, sizeof(p), "%s/%s/sce_sys/%s", dumps, x->d_name, tables[t]);
                        hex(p);
                    }
            if (q) closedir(q);
        }
        snprintf(p, sizeof(p), "%s/%s", games, e->d_name);
        g_files = 0;
        walk(p, strlen(p) + 1, 0);
        printf("FILES %d\n", g_files);
        fflush(stdout);
    }
    if (d) closedir(d);
    printf(found ? "LISTPARTS END\n" : "LISTPARTS END no game is open\n");
    fflush(stdout);
    return 0;
}
