/* Puts right.sprx on the exemption list, has the kernel load its code, and
   reports where that ended up next to code that is known to be readable and
   code that is not. No byte of any game code is read. */
#define PROBE_WRITE
#define PROBE_INSPECT
#define SELFPAGER_ALLOW_14XX
#define main steps_main
#include "probe.c"
#undef main
#include "xolist_edit.h"

typedef struct { int fd, index; Elf64_Phdr p; uint64_t id; uint32_t key; } code_t;

static int open_code(const char *path, code_t *c) {
    struct sce_self_header h;
    Elf64_Ehdr e;
    c->index = -1;
    if ((c->fd = open(path, O_RDONLY)) < 0) { SAY("open %s: errno %d", path, errno); return -1; }
    off_t at = sizeof(h);
    if (pread(c->fd, &h, sizeof(h), 0) != sizeof(h) || h.magic != SELF_PROSPERO_MAGIC) goto bad;
    at += h.segment_count * sizeof(struct sce_self_segment_header);
    if (pread(c->fd, &e, sizeof(e), at) != sizeof(e) || e.e_phnum > 64) goto bad;
    at += sizeof(e);
    for (int i = 0; i < e.e_phnum && c->index < 0; i++) {
        if (pread(c->fd, &c->p, sizeof(c->p), at + i * sizeof(c->p)) != sizeof(c->p)) goto bad;
        if (c->p.p_type == PT_LOAD && (c->p.p_flags & PF_X) && c->p.p_filesz) c->index = i;
    }
    at = (at + e.e_phnum * sizeof(Elf64_Phdr) + 15) & ~15l;
    if (c->index < 0 || pread(c->fd, &c->id, 8, at) != 8) goto bad;
    c->key = h.key_type;
    SAY("%s: id %016lx, key %x, code segment %d of 0x%lx bytes", path, (unsigned long)c->id, c->key,
        c->index, (unsigned long)c->p.p_filesz);
    return 0;
bad:
    SAY("%s: headers not as expected", path);
    close(c->fd);
    return -1;
}

static int load_code(const char *what, const char *path) {
    code_t c;
    walk_t w;
    if (open_code(path, &c)) return -1;
    SAY("%s: map", what);
    uint8_t *m = map_self_segment(c.fd, &c.p, c.index);
    if (m == MAP_FAILED) { SAY("%s: map refused, errno %d", what, errno); close(c.fd); return -1; }
    SAY("%s: page in", what);
    int rc = mlock(m, c.p.p_filesz);
    if (rc) SAY("%s: page in refused, errno %d", what, errno);
    for (uint64_t o = 0; !rc && o < c.p.p_filesz && o < 0x8000; o += 0x1000)
        if (walk(getpid(), (uint64_t)m + o, &w)) SAY("%s: +%lx not mapped", what, (unsigned long)o);
        else SAY("%s: +%lx physical %012lx flags %016lx", what, (unsigned long)o, (unsigned long)w.paddr,
                 (unsigned long)(w.pte & ~PTE_FRAME));
    SAY("%s: NOT read, unmap", what);
    munmap(m, c.p.p_filesz);
    close(c.fd);
    return rc;
}

int main(void) {
    static char prx[1024], eboot[1024], right[1100];
    code_t c;
    int slot = -1;
    signal(SIGPIPE, SIG_IGN);
    SAY("START EXEMPT fw %x", kernel_get_fw_version());
    if ((kernel_get_fw_version() >> 16) != 0x1410) { SAY("STOP: only checked on 14.10"); return 1; }
    if (init() || !in_data(vnodepagerops_addr) || !in_data(selfpagerops_addr)) { SAY("STOP: pager table"); return 1; }
    SAY("exemption list: %d ids", xolist_count());
    if (xolist_count() < 0) { SAY("STOP: the list is not as expected"); return 1; }
    if (find_game(prx, eboot, sizeof(prx))) { SAY("STOP: no PS5 game is running"); return 1; }
    snprintf(right, sizeof(right), "%.*s/sce_sys/about/right.sprx", (int)(strrchr(eboot, '/') - eboot), eboot);
    if (kernel_set_ucred_authid(-1, SHELLCORE_AUTHID)) { SAY("STOP: authid"); return 1; }
    if (open_code(right, &c)) return 1;
    close(c.fd);

    SAY("STEP 1: readable for comparison");
    if (load_code("system code", SYSLIB)) { SAY("STOP"); return 1; }

    SAY("STEP 2: put %016lx on the list", (unsigned long)c.id);
    if (xolist_add(c.id, &slot)) {
        SAY("STOP: could not be added, list now %d", xolist_count());
        if (slot >= 0) SAY("taken off again: %d", xolist_remove(c.id, slot));
        return 1;
    }
    SAY("STEP 3: load right.sprx, exempt");
    int rc = load_code("exempt code", right);
    SAY("STEP 4: take it off the list");
    int off = xolist_remove(c.id, slot);
    SAY("STEP 4: %s, %d ids", off ? "FAILED" : "done", xolist_count());
    if (rc || off) { SAY("STOP: no crash, but not as hoped"); return 1; }

    SAY("STEP 5: unreadable for comparison");
    load_code("protected code", prx);
    SAY("END");
    return 0;
}
