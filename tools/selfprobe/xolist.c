/* Looks for the list of programs 14.xx exempts from execute-only loading.
 *
 * Reads kernel data and prints it. No kernel write, no SELF opened or mapped,
 * no game needed. sceSblAuthMgrIsPS5Title sends a SELF down the execute-only
 * route by its key type unless its program id is on this list: u32 count, then
 * u64 ids from +8, 0x48 behind the lock "auth sm sx" (after Fenix46's
 * kstuff-ng, src/uelf/fself.c, which has it from 14.00 and 14.22).
 */
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifndef PROBE_HOST
#include <ps5/kernel.h>
#include <ps5/klog.h>
#endif

#define LIST_OFF 0x20a4690ul
#define LIST_MAX 200
#define AROUND   0x4000ul       /* looked through on both sides if it is not there */

static uint8_t win[2 * AROUND + 0x1000];

static void say(const char *fmt, ...) {
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    printf("PROBE %s\n", msg);
    fflush(stdout);
    klog_printf("PROBE %s\n", msg);
    usleep(50000);
}

static uint64_t q(size_t at) { uint64_t v; memcpy(&v, win + at, 8); return v; }

/* 0x44/0x45/0x48... in the top byte is what program ids look like */
static int is_id(uint64_t v) { return (v >> 60) == 4 && (v & 0xffffffffffffull) != 0; }

/* how many ids the list at this place holds, -1 if it is none */
static int list_at(size_t at) {
    uint32_t n;
    memcpy(&n, win + at, 4);
    if (!n || n > LIST_MAX || at + 8 + n * 8ul > sizeof(win)) return -1;
    for (uint32_t i = 0; i < n; i++) if (!is_id(q(at + 8 + i * 8))) return -1;
    return (int)n;
}

static void show(size_t at, int n) {
    for (int i = 0; i < n; i++) say("  id[%d] = %016lx", i, (unsigned long)q(at + 8 + i * 8));
    size_t next = at + 8 + n * 8ul;
    if (next + 8 <= sizeof(win)) say("  slot behind the last: %s", q(next) ? "NOT empty" : "empty");
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    say("START XOLIST fw %x", kernel_get_fw_version());
    if ((kernel_get_fw_version() >> 24) != 0x14) { say("STOP: not 14.xx"); return 1; }

    intptr_t from = KERNEL_ADDRESS_DATA_BASE + LIST_OFF - AROUND;
    for (size_t i = 0; i < sizeof(win); i += 0x1000)
        if (kernel_copyout(from + i, win + i, 0x1000)) { say("STOP: read failed at +%lx", (unsigned long)i); return 1; }

    /* raw first, so that a wrong guess of mine about the layout does not hide it */
    for (int i = -10; i < 24; i++) {
        uint64_t v = q(AROUND + i * 8), d = KERNEL_ADDRESS_DATA_BASE;
        if (v >= d && v < d + 0x4000000ul)  say("raw %+4d: data+0x%lx", i * 8, (unsigned long)(v - d));
        else if ((v >> 48) == 0xffff)       say("raw %+4d: kernel pointer", i * 8);
        else                                say("raw %+4d: %016lx", i * 8, (unsigned long)v);
    }
    int n = list_at(AROUND);
    if (n > 0) { say("LIST where 14.00 and 14.22 have it, %d ids", n); show(AROUND, n); }
    else say("no list at the known place");

    int found = 0;
    for (size_t at = 0; at + 16 <= sizeof(win); at += 8) {
        int m = list_at(at);
        if (m < 2 || at == AROUND) continue;
        say("candidate at data+0x%lx, %d ids", (unsigned long)(LIST_OFF - AROUND + at), m);
        if (++found <= 3) show(at, m);
    }
    say("other candidates: %d", found);
    say("END");
    return 0;
}
