/* Sends a finished dump to a PC as one tar stream, for games with more files
   than FTP copes with. Only reads, and only below ROOT.
   A client connects to PORT and sends one line: LIST, QUIT or a folder's name.
   The stream ends with the entry .transfer-info, which counts what was sent;
   without it the transfer was cut short. See fetch-dump.sh. */
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef ROOT
#define ROOT "/data/homebrew/ps5-app-dumper/dumps"
#endif
#ifndef PORT
#define PORT 9056
#endif
#define BUF 0x400000
#define PATH_LEN 2048

static uint8_t *buf;
static size_t used;
static int out, broken;
static unsigned long long files, bytes, errors;

static void flush_out(void) {
    for (size_t o = 0; o < used && !broken; ) {
        ssize_t n = write(out, buf + o, used - o);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) broken = 1; else o += n;
    }
    used = 0;
}

static void put(const void *p, size_t n) {
    const uint8_t *s = p;
    while (n && !broken) {
        size_t k = BUF - used < n ? BUF - used : n;
        memcpy(buf + used, s, k);
        used += k; s += k; n -= k;
        if (used == BUF) flush_out();
    }
}

static void zeros(uint64_t n) {
    static const uint8_t z[4096];
    while (n && !broken) { size_t k = n < sizeof(z) ? n : sizeof(z); put(z, k); n -= k; }
}

static void number(char *f, int len, uint64_t v) {
    if (len == 12 && v >> 33) { /* 8 GB and up: binary, as GNU tar does */
        for (int i = len - 1; i > 0; i--) { f[i] = (char)(v & 0xff); v >>= 8; }
        f[0] = (char)0x80;
    } else snprintf(f, len, "%0*llo", len - 1, (unsigned long long)v);
}

static void header(const char *name, char type, uint64_t size, long mtime) {
    char h[512] = {0};
    size_t n = strlen(name);
    if (n > 99) { /* GNU long name: the name itself as an entry before */
        header("././@LongLink", 'L', n + 1, 0);
        put(name, n + 1);
        zeros(-(n + 1) & 511);
    }
    memcpy(h, name, n > 99 ? 99 : n);
    number(h + 100, 8, type == '5' ? 0755 : 0644);
    number(h + 108, 8, 0);
    number(h + 116, 8, 0);
    number(h + 124, 12, size);
    number(h + 136, 12, mtime > 0 ? (uint64_t)mtime : 0);
    memset(h + 148, ' ', 8);
    h[156] = type;
    memcpy(h + 257, "ustar  ", 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += (uint8_t)h[i];
    snprintf(h + 148, 7, "%06o", sum & 0777777);
    put(h, 512);
}

static void send_file(const char *path, const char *name) {
    struct stat st;
    int fd = open(path, O_RDONLY);
    if (fd < 0 || fstat(fd, &st)) {
        printf("cannot open %s: errno %d\n", path, errno);
        errors++;
        if (fd >= 0) close(fd);
        return;
    }
    header(name, '0', st.st_size, st.st_mtime);
    uint64_t left = st.st_size;
    while (left && !broken) {
        size_t k = BUF - used < left ? BUF - used : left;
        ssize_t n = read(fd, buf + used, k);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += n; left -= n; bytes += n;
        if (used == BUF) flush_out();
    }
    if (left && !broken) { /* the size is promised already: fill up, and say so */
        printf("cannot read %s: errno %d\n", path, errno);
        errors++;
        zeros(left);
    }
    zeros(-(uint64_t)st.st_size & 511);
    files++;
    close(fd);
}

static void send_dir(char *path, char *name) {
    size_t pl = strlen(path), nl = strlen(name);
    struct dirent *e;
    struct stat st;
    DIR *d = opendir(path);
    if (!d) { printf("cannot open %s: errno %d\n", path, errno); errors++; return; }
    snprintf(name + nl, PATH_LEN - nl, "/");
    header(name, '5', 0, 0);
    while (!broken && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (pl + strlen(e->d_name) + 2 > PATH_LEN) { printf("name too long in %s\n", path); errors++; continue; }
        snprintf(path + pl, PATH_LEN - pl, "/%s", e->d_name);
        snprintf(name + nl, PATH_LEN - nl, "/%s", e->d_name);
        if (lstat(path, &st)) { errors++; continue; }
        if (S_ISDIR(st.st_mode)) send_dir(path, name);
        else if (S_ISREG(st.st_mode)) send_file(path, name);
    }
    closedir(d);
    path[pl] = name[nl] = '\0';
}

static void list(void) {
    struct dirent *e;
    DIR *d = opendir(ROOT);
    if (!d) { put("no dumps found\n", 15); return; }
    while ((e = readdir(d))) {
        char p[PATH_LEN];
        struct stat st;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof(p), ROOT "/%s", e->d_name);
        if (!stat(p, &st) && S_ISDIR(st.st_mode)) { put(e->d_name, strlen(e->d_name)); put("\n", 1); }
    }
    closedir(d);
}

static int serve(int c) {
    static char line[512], path[PATH_LEN], name[PATH_LEN], info[256];
    size_t n = 0;
    struct stat st;
    while (n < sizeof(line) - 1 && read(c, line + n, 1) == 1 && line[n] != '\n') n++;
    while (n && line[n - 1] == '\r') n--;
    line[n] = '\0';
    out = c; used = 0; broken = 0; files = bytes = errors = 0;
    if (!strcmp(line, "QUIT")) return 1;
    if (!strcmp(line, "LIST")) { list(); flush_out(); return 0; }
    if (!n || line[0] == '.' || strchr(line, '/')) return 0;
    snprintf(path, sizeof(path), ROOT "/%s", line);
    snprintf(name, sizeof(name), "%s", line);
    if (lstat(path, &st) || !S_ISDIR(st.st_mode)) { printf("no such dump: %s\n", line); return 0; }
    printf("sending %s\n", line);
    fflush(stdout);
    send_dir(path, name);
    int k = snprintf(info, sizeof(info), "files %llu\nbytes %llu\nerrors %llu\n", files, bytes, errors);
    header(".transfer-info", '0', k, 0);
    put(info, k);
    zeros(-(uint64_t)k & 511);
    zeros(1024);
    flush_out();
    printf("%s: %llu files, %llu MB, %llu errors%s\n", line, files, bytes >> 20, errors, broken ? ", CUT SHORT" : "");
    fflush(stdout);
    return 0;
}

int main(void) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    int one = 1, size = 0x100000, s = socket(AF_INET, SOCK_STREAM, 0);
    signal(SIGPIPE, SIG_IGN);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (!(buf = malloc(BUF)) || s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 4)) {
        printf("cannot listen on port %d: errno %d\n", PORT, errno);
        return 1;
    }
    printf("ready on port %d\n", PORT);
    fflush(stdout);
    for (int stop = 0; !stop; ) {
        int c = accept(s, NULL, NULL);
        if (c < 0) { if (errno == EINTR || errno == ECONNABORTED) continue; break; }
        setsockopt(c, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
        stop = serve(c);
        shutdown(c, SHUT_WR);
        close(c);
    }
    printf("stopped\n");
    return 0;
}
