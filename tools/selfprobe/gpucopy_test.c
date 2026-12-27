/* PC check: runs the command list through a strict interpreter.
   cc -Wall -Wextra -Werror -fsanitize=address,undefined gpucopy_test.c && ./a.out */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpucopy_layout.h"
#include "sha256.h"

#define BASE 0x0000000912340000ull /* made-up GPU address using both halves */
static uint8_t *mem;

static uint8_t *at(uint64_t a, uint32_t n) {
    assert(a >= BASE && a + n <= BASE + GPU_BYTES);
    return mem + (a - BASE);
}

static int run(const uint32_t *w, size_t n) {
    int packets = 0;
    for (size_t i = 0; i < n; packets++) {
        uint32_t h = w[i], body = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0xFF;
        const uint32_t *b = w + i + 1;
        assert(h >> 30 == 3 && !(h & 0xFF) && i + 1 + body <= n);
        if (op == PM4_DMA_DATA) {
            uint32_t ss = (b[0] >> 29) & 3, ds = (b[0] >> 20) & 3, len = b[5] & DMA_MAX_BYTES;
            assert(body == 6 && b[0] >> 31 && (ss == 0 || ss == 3) && ss == ds);
            assert(!(b[0] & ~((1u << 31) | (3u << 29) | (3u << 20))) && !(b[5] >> 26) && len);
            memcpy(at(b[3] | (uint64_t)b[4] << 32, len), at(b[1] | (uint64_t)b[2] << 32, len), len);
        } else if (op == PM4_WRITE_DATA) {
            uint64_t a = b[1] | (uint64_t)b[2] << 32;
            assert(body == 4 && b[0] == 0x100500 && !(a & 3));
            memcpy(at(a, 4), b + 3, 4);
        } else assert(op == PM4_NOP && body == 1);
        i += 1 + body;
    }
    return packets;
}

int main(void) {
    mem = aligned_alloc(0x4000, GPU_BYTES);
    size_t n = layout_prepare(mem, BASE, 0, 0);
    uint32_t v, *w = (uint32_t *)(void *)mem;
    assert(n == GPUCOPY_WORDS);
    assert(w[0] == 0xC0055000 && w[7] == 0xC0033700 && w[24] == 0xC0001000);
    assert(layout_bad(mem, OFF_DST_A) > COPY_LEN * 9 / 10 && !layout_stray(mem)); /* nothing ran: must fail */
    assert(run(w, n) == 5);
    assert(!layout_bad(mem, OFF_DST_A) && !layout_bad(mem, OFF_DST_B) && !layout_stray(mem));
    memcpy(&v, mem + OFF_MARK_A, 4); assert(v == MARK_A);
    memcpy(&v, mem + OFF_MARK_B, 4); assert(v == MARK_B);
    mem[OFF_DST_A + 5] ^= 1; mem[OFF_DST_A + COPY_LEN] ^= 1; mem[OFF_SRC + 9] ^= 1;
    assert(layout_bad(mem, OFF_DST_A) == 1 && layout_stray(mem) == 2);
    /* two separate sources, as gpuself.c uses it */
    n = layout_prepare(mem, BASE, BASE + 0x90000, BASE + 0xA0000);
    for (uint32_t i = 0; i < COPY_LEN; i++) { mem[0x90000 + i] = src_byte(i); mem[0xA0000 + i] = (uint8_t)(i * 7); }
    assert(run(w, n) == 5 && !layout_bad(mem, OFF_DST_A));
    assert(!memcmp(mem + OFF_DST_B, mem + 0xA0000, COPY_LEN) && layout_bad(mem, OFF_DST_B));
    assert(((w[1] >> 29) & 3) == 0 && ((w[13] >> 29) & 3) == 0);
    n = layout_prepare(mem, BASE, BASE + 0x90000, BASE + 0xA0000);
    assert(w[WORD_LEN_B] == COPY_LEN);
    w[WORD_LEN_B] = 0x10f0;
    for (uint32_t i = 0; i < COPY_LEN; i++) { mem[0x90000 + i] = src_byte(i); mem[0xA0000 + i] = (uint8_t)(i * 7); }
    assert(run(w, n) == 5 && !layout_bad(mem, OFF_DST_A) && !memcmp(mem + OFF_DST_B, mem + 0xA0000, 0x10f0));
    for (uint32_t i = 0x10f0; i < COPY_LEN; i++) assert(mem[OFF_DST_B + i] == FILL);
    /* large copy: here 256 KiB inside the same memory */
    n = layout_big(mem, BASE, BASE + 0x90000, BASE + 0xA0000, BASE + 0xC0000, 0x20000);
    for (uint32_t i = 0; i < COPY_LEN; i++) mem[0x90000 + i] = src_byte(i);
    for (uint32_t i = 0; i < 0x20000; i++) mem[0xA0000 + i] = (uint8_t)(i * 7 + (i >> 9));
    assert(run(w, n) == 5 && !layout_bad(mem, OFF_DST_A) && !memcmp(mem + 0xC0000, mem + 0xA0000, 0x20000));
    assert(mem[0xBFFFF] == mem[0xA0000 + 0x1FFFF] && mem[0xE0000] == FILL && mem[OFF_DST_B] == FILL);
    for (size_t k = 0; k < 300; k++) { /* compared with hashlib by the caller */
        uint8_t d[32], b[300];
        for (size_t i = 0; i < k; i++) b[i] = (uint8_t)(i * 31 + k);
        sha256(b, k, d);
        for (int i = 0; i < 32; i++) fprintf(stderr, "%02x", d[i]);
        fputc('\n', stderr);
    }
    puts("PASS");
    free(mem);
}
