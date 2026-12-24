/* PC check. cc -Wall -Wextra -Werror -fsanitize=address,undefined gpuwalk_test.c && ./a.out */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "gpuwalk.h"

#define DMAP 0xffff900000000000ull
static uint64_t mem[8][512]; /* page n is physical n * 0x1000 */
static int rd(uint64_t a, uint64_t *o) {
    a -= DMAP;
    if (a >= sizeof(mem) || a & 7) return -1;
    *o = mem[a >> 12][(a >> 3) & 511];
    return 0;
}
static int go(uint64_t va, gpuwalk_t *w) { return gpu_walk(rd, DMAP, DMAP + 0x1000, va, w); }

int main(void) {
    const uint64_t va = 0x200364000ull; /* like the address probe 6 got */
    gpuwalk_t w;
    int a = (va >> 39) & 511, b = (va >> 30) & 511, c = (va >> 21) & 511;
    assert(go(va, &w) == 1 && w.levels == 1);
    mem[1][a] = 0x2000 | 1; mem[2][b] = 0x3000 | 1; mem[3][c] = 0x4000 | 1;
    mem[4][(va >> 16) & 31] = 0x7864c0000ull | 0x61;               /* 64 KiB leaf */
    assert(go(va + 0x123, &w) == 0 && w.shift == 16 && w.phys == 0x7864c4123ull);
    mem[4][(va >> 16) & 31] = 0x0900000000000005ull;               /* go on to 8 KiB */
    assert(go(va, &w) == 1 && w.levels == 5);
    mem[4][256 + ((va >> 13) & 255)] = 0x78608000ull | 0x61;
    mem[4][257 + ((va >> 13) & 255)] = 0x12346000ull | 0x61;
    assert(go(va + 0x1008, &w) == 0 && w.shift == 13 && w.phys == 0x78609008ull);
    assert(go(va + 0x2000, &w) == 0 && w.phys == 0x12346000ull);
    mem[4][256 + ((va >> 13) & 255)] = 0x78608000ull | 0x41;       /* write only */
    assert(go(va, &w) == 1);
    mem[4][256 + ((va >> 13) & 255)] = 0x78609000ull | 0x61;       /* odd frame */
    assert(go(va, &w) == -1);
    mem[3][c] = 0x40000000ull | GPDE_LEAF | 0x61;                  /* 2 MiB leaf */
    assert(go(va, &w) == 0 && w.shift == 21 && w.phys == 0x40000000ull + (va & 0x1fffff));
    mem[2][b] = 0xfffff000ull | 1;                                 /* unreadable table */
    assert(go(va, &w) == -1);
    puts("PASS");
}
