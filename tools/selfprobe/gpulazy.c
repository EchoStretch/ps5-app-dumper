/* Can a game module be started while the game is open and finished after it has
   been closed? Loads the first 16 KiB of every segment with the game open, the
   rest after closing, then copies everything out with the GPU like gpufile.c.
   Also reports what the game's executables add up to and how much memory there
   is. The CPU never reads a loaded segment. One run per boot. */
#define GPUFILE_NO_MAIN
#define MAX_ELF 0x400000
#include "gpufile.c"

#define FIRST 0x4000u
#define LAZY_PATH "/data/selfprobe-module.prx"
int sceKernelAvailableFlexibleMemorySize(size_t *);

static unsigned files;
static uint64_t total;
static char pick[1024];
static off_t pick_size;

static void survey(const char *dir, int depth) {
    DIR *d = opendir(dir);
    struct dirent *e;
    if (!d) return;
    while ((e = readdir(d))) {
        char p[1024];
        struct stat st;
        uint32_t magic = 0;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) { if (depth < 8) survey(p, depth + 1); continue; }
        const char *x = strrchr(e->d_name, '.');
        if (!x || (strcmp(x, ".prx") && strcmp(x, ".sprx") && strcmp(x, ".bin") && strcmp(x, ".elf") && strcmp(x, ".self"))) continue;
        int fd = open(p, O_RDONLY);
        if (fd < 0) continue;
        struct sce_self_header h = {0};
        if (pread(fd, &h, sizeof(h), 0) == sizeof(h)) magic = h.magic;
        close(fd);
        if (magic != SELF_PROSPERO_MAGIC) continue;
        files++;
        total += st.st_size;
        if (st.st_size > 0x400000) SAY("big: %s, %ld KB", e->d_name, (long)(st.st_size >> 10));
        if (h.key_type == GAME_KEY && !strcmp(x, ".prx") && st.st_size >= 0x60000 && st.st_size <= 0x200000 &&
            (!pick_size || st.st_size < pick_size)) { pick_size = st.st_size; snprintf(pick, sizeof(pick), "%s", p); }
    }
    closedir(d);
}

static void memory(void) {
    static const char *n[] = {"vm.stats.vm.v_page_count", "vm.stats.vm.v_free_count", "vm.stats.vm.v_wire_count", "vm.max_wired"};
    size_t flex = 0;
    int page = getpagesize();
    int rc = sceKernelAvailableFlexibleMemorySize(&flex);
    SAY("page size %d, flexible memory left %lu MB (%x)", page, (unsigned long)(flex >> 20), rc);
    for (int i = 0; i < 4; i++) {
        uint64_t v = 0;
        size_t l = sizeof(v);
        if (sysctlbyname(n[i], &v, &l, NULL, 0)) SAY("%s: not available", n[i]);
        else SAY("%s: %lu", n[i], (unsigned long)v);
    }
}

static int copy_big(const char *from) {
    static uint8_t b[0x10000];
    int in = open(from, O_RDONLY), out = open(LAZY_PATH, O_RDWR | O_CREAT | O_TRUNC, 0600);
    ssize_t n = -1;
    off_t done = 0;
    if (in >= 0 && out >= 0)
        while ((n = read(in, b, sizeof(b))) > 0 && write(out, b, n) == n) done += n;
    if (out >= 0) { fsync(out); close(out); }
    if (in >= 0) close(in);
    SAY("copied %ld of %ld bytes to " LAZY_PATH, (long)done, (long)pick_size);
    return n == 0 && done == pick_size ? 0 : -1;
}

/* Pages of the segment that are in memory. mincore does not touch them. */
static unsigned resident(uint8_t *m, size_t len, unsigned *pages) {
    static char v[MAX_ELF / 0x1000 + 1];
    size_t ps = getpagesize(), n = (len + ps - 1) / ps;
    unsigned in = 0;
    *pages = n;
    if (n > sizeof(v) || mincore(m, len, v)) return ~0u;
    for (size_t i = 0; i < n; i++) in += v[i] & 1;
    return in;
}

int main(void) {
    static char prx[1024], eboot[1024];
    static uint8_t elf[MAX_ELF], info[0x40];
    uint8_t *seg[MAX_SEG] = {0};
    struct sce_self_header h;
    Elf64_Ehdr e;
    Elf64_Phdr p[MAX_SEG];
    struct stat st;
    uint64_t size = 0;
    unsigned pages;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGALRM, stalled);
    SAY("START GPU LAZY fw %08x", kernel_get_fw_version());
    if ((kernel_get_fw_version() >> 16) != 0x1410) { SAY("STOP only checked on 14.10"); return 1; }
    if (find_game(prx, eboot, sizeof(prx)) || game_process() != 1) { SAY("STOP no PS5 game is running"); return 1; }

    SAY("STEP A game open: look at sizes and memory");
    *strrchr(eboot, '/') = 0;
    survey(eboot, 0);
    SAY("%u executables, %lu MB together", files, (unsigned long)(total >> 20));
    memory();
    if (!pick_size) { SAY("STOP no module of a suitable size"); return 1; }
    SAY("module: %s", pick);
    if (copy_big(pick)) { unlink(LAZY_PATH); SAY("STOP copy failed, errno %d", errno); return 1; }
    int fd = open(LAZY_PATH, O_RDONLY);
    unlink(LAZY_PATH);
    if (fd < 0 || fstat(fd, &st)) { SAY("STOP open, errno %d", errno); return 1; }
    off_t at = sizeof(h);
    int fine = pread(fd, &h, sizeof(h), 0) == sizeof(h) && h.magic == SELF_PROSPERO_MAGIC && h.key_type == GAME_KEY;
    at += fine ? h.segment_count * sizeof(struct sce_self_segment_header) : 0;
    fine = fine && pread(fd, &e, sizeof(e), at) == sizeof(e) && !memcmp(e.e_ident, ELFMAG, 4) && e.e_phnum <= MAX_SEG;
    at += sizeof(e);
    fine = fine && pread(fd, p, e.e_phnum * sizeof(p[0]), at) == (ssize_t)(e.e_phnum * sizeof(p[0]));
    at = (at + (fine ? e.e_phnum * sizeof(p[0]) : 0) + 15) & ~15l;
    fine = fine && pread(fd, info, sizeof(info), at) == sizeof(info);
    if (!fine) { SAY("STOP headers not as expected"); return 1; }
    for (int i = 0; i < e.e_phnum; i++) {
        if (p[i].p_offset > MAX_ELF || p[i].p_filesz > MAX_ELF - p[i].p_offset) { SAY("STOP segment %d is too big", i); return 1; }
        if (p[i].p_offset + p[i].p_filesz > size) size = p[i].p_offset + p[i].p_filesz;
    }
    memcpy(elf, &e, sizeof(e));
    memcpy(elf + sizeof(e), p, e.e_phnum * sizeof(p[0]));
    for (int i = 0; i < e.e_phnum; i++)
        if (p[i].p_type == PT_SCE_VERSION && p[i].p_filesz &&
            pread(fd, elf + p[i].p_offset, p[i].p_filesz, st.st_size - p[i].p_filesz) != (ssize_t)p[i].p_filesz) {
            SAY("STOP version note");
            return 1;
        }

    if (init() || !in_data(vnodepagerops_addr) || !in_data(selfpagerops_addr)) { SAY("STOP pager table"); return 1; }
    uint64_t authid = kernel_get_ucred_authid(-1);
    if (!authid || kernel_set_ucred_authid(-1, SHELLCORE_AUTHID)) { SAY("STOP authid"); return 1; }
    int bad = 0;
    for (int x = 0; x < 2 && !bad; x++) /* data first, code last */
        for (int i = 0; i < e.e_phnum && !bad; i++) {
            if (!wanted(&p[i]) || !!(p[i].p_flags & PF_X) != x) continue;
            SAY("segment %d, type %x flags %x, %lx bytes: map, first part in", i, (unsigned)p[i].p_type,
                (unsigned)p[i].p_flags, (unsigned long)p[i].p_filesz);
            seg[i] = map_self_segment(fd, &p[i], i);
            if (seg[i] == MAP_FAILED) { SAY("refused, errno %d", errno); seg[i] = NULL; bad = 1; break; }
            if (mlock(seg[i], p[i].p_filesz < FIRST ? p[i].p_filesz : FIRST)) { SAY("page in refused, errno %d", errno); bad = 1; }
        }
    int back = kernel_set_ucred_authid(-1, authid);
    if (bad || back) { SAY("STOP not started (%d %d). You can close the game.", bad, back); return 1; }
    for (int i = 0; i < e.e_phnum; i++)
        if (seg[i] && p[i].p_filesz > FIRST) {
            unsigned in = resident(seg[i], p[i].p_filesz, &pages);
            SAY("segment %d: %d of %u pages in memory", i, (int)in, pages);
        }

    if (wait_closed()) return 1;
    SAY("STEP C no game open: load the rest");
    if (kernel_set_ucred_authid(-1, SHELLCORE_AUTHID)) { SAY("STOP authid"); return 1; }
    for (int x = 0; x < 2 && !bad; x++)
        for (int i = 0; i < e.e_phnum && !bad; i++) {
            if (!seg[i] || p[i].p_filesz <= FIRST || !!(p[i].p_flags & PF_X) != x) continue;
            SAY("segment %d: page in the rest, %lx bytes", i, (unsigned long)(p[i].p_filesz - FIRST));
            if (mlock(seg[i] + FIRST, p[i].p_filesz - FIRST)) { SAY("refused, errno %d", errno); bad = 1; }
        }
    back = kernel_set_ucred_authid(-1, authid);
    close(fd);
    if (bad || back) { SAY("STOP the rest needs the game open (%d %d). Nothing was sent to the GPU.", bad, back); return 1; }

    if (gpu_start()) return 1;
    SAY("STEP 3 GPU copies the segments");
    int jobs = 0;
    quiet = 1;
    for (int i = 0; i < e.e_phnum; i++) {
        if (!seg[i]) continue;
        SAY("segment %d", i);
        if (!gpu_admit("segment", seg[i], p[i].p_filesz)) { SAY("STOP not in the GPU's map"); return 1; }
        for (uint64_t o = 0; o < p[i].p_filesz; o += COPY_LEN, jobs++) {
            uint32_t n = p[i].p_filesz - o < COPY_LEN ? p[i].p_filesz - o : COPY_LEN;
            int rc = gpu_round(plain, plain, seg[i] + o, NULL, (n + 3) & ~3u);
            if (rc) { SAY("STOP job %d %s. Restart the PS5.", jobs, rc < 0 ? "did not finish" : "is wrong"); return 3; }
            memcpy(elf + p[i].p_offset + o, gpu_mem + OFF_DST_B, n);
        }
    }
    SAY("STEP 4 %d GPU jobs done, sending %lu bytes", jobs, (unsigned long)size);
    hex("INFO", 0, info, sizeof(info));
    hex("FILE", 0, elf, (uint32_t)size);
    sleep(1);
    for (int i = 0; i < e.e_phnum; i++) if (seg[i]) munmap(seg[i], p[i].p_filesz);
    SAY("END %lu bytes sent", (unsigned long)size);
    return 0;
}
