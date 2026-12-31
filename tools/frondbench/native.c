/*
 * The ARM part, for Palm OS 5. It runs through PceNativeCall straight from the app's resource, so it can't have globals
 * or tables of addresses. The work is cpu-arm.S from FrondBench for Windows CE, prepared the same way.
 */
#define DWORD unsigned long
#include "../frondbench-ce/cpu.h"
#include "native.h"

#define ROUND 256              /* as in memory.c there: small blocks are read again every 256 passes */
#define CACHED 32768

static DWORD swap(DWORD v);
static void make_ring(unsigned char *p, DWORD count, DWORD step);

/* The first function in the resource. Its answer goes back to the 68k side as it is. */
DWORD native_main(const void *state, const DWORD *in, void *call68k)
{
    DWORD op = swap(in[0]), n = swap(in[1]), bytes = swap(in[4]), b = swap(in[5]);
    unsigned char *p = (unsigned char *)swap(in[2]), *from = (unsigned char *)swap(in[3]);
    (void)state;
    (void)call68k;
    if (op == N_NOTHING) return 0;
    if (op == N_ADD) asm_add(n);
    else if (op == N_LOGIC) asm_logic(n);
    else if (op == N_SHIFT) asm_shift(n);
    else if (op == N_MUL) asm_mul(n, b);
    else if (op == N_MULL) asm_mull(n, b);
    else if (op == N_LOOP) asm_loop(n);
    else if (op == N_BRANCH) asm_branch(n);
    else if (op == N_NOTTAKEN) asm_nottaken(n);
    else if (op == N_CALL) asm_call(n);
    else if (op == N_CODE) ((void (*)(DWORD, DWORD))p)(bytes, n);
    else if (op == N_READ8) asm_read8(p, bytes, n);
    else if (op == N_READ16) asm_read16(p, bytes, n);
    else if (op == N_READ32) asm_read32(p, bytes, n);
    else if (op == N_READM) asm_readm(p, bytes, n);
    else if (op == N_READSTRIDE) asm_readstride(p, bytes, n);
    else if (op == N_CHASE) asm_chase(p, n);
    else if (op == N_RING) make_ring(p, n, b);
    else while (n) {
        DWORD i = n;
        if (bytes <= CACHED && b) {
            const volatile unsigned char *q = p, *end = q + bytes;
            if (i > ROUND) i = ROUND;
            for (; q < end; q += 16) (void)*q;
        }
        n -= i;
        if (op == N_WRITE8) asm_write8(p, bytes, i);
        else if (op == N_WRITE16) asm_write16(p, bytes, i);
        else if (op == N_WRITE32) asm_write32(p, bytes, i);
        else if (op == N_WRITEM) asm_writem(p, bytes, i);
        else if (op == N_WRITESTRIDE) asm_writestride(p, bytes, i);
        else if (op == N_COPY32) asm_copy32(p, from, bytes, i);
        else if (op == N_COPYM) asm_copym(p, from, bytes, i);
    }
    return 0;
}

static DWORD swap(DWORD v)
{
    return v >> 24 | (v >> 8 & 0xff00) | (v << 8 & 0xff0000) | v << 24;
}

/* A ring through the first word of each `step` bytes, in the same order as there. */
static void make_ring(unsigned char *p, DWORD count, DWORD step)
{
    DWORD i, seed = 12345;
    for (i = 0; i < count; i++) *(DWORD *)(p + i * step) = i;
    for (i = count - 1; i > 0; i--) {
        DWORD j, t, *a = (DWORD *)(p + i * step), *b, n;
        seed = seed * 1103515245 + 12345;
        /* The remainder by long division, to need no library. */
        for (j = seed >> 8, n = i; n <= j; n <<= 1) ;
        while (n > i) {
            n >>= 1;
            if (j >= n) j -= n;
        }
        b = (DWORD *)(p + j * step);
        t = *a;
        *a = *b;
        *b = t;
    }
    for (i = 0; i < count; i++) {
        DWORD *a = (DWORD *)(p + i * step);
        *a = (DWORD)(p + *a * step);
    }
}
