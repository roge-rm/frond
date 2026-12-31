/* Memory by size, width and order. The sizes run from inside every data cache to well past it. */
#include "bench.h"

#define BIG (4 * 1048576)
#define SMALL (1048576)
#define UNCACHED 65536

typedef void (*Pass)(void *p, DWORD bytes, DWORD passes);
typedef struct {
    Pass pass;
    BYTE *p, *from;
    DWORD bytes;
    void *start;
} Block;

/*
 * Many data caches take a line in only when it is read, so a write test on a small block would depend on what was cached
 * before. Small blocks are read first, and again every ROUND passes as interrupts push lines out.
 */
#define ROUND 256
#define CACHED 32768

static DWORD next_round(const Block *b, DWORD *left)
{
    DWORD n = *left;
    if (b->bytes <= CACHED) {
        const volatile BYTE *p = b->p, *end = p + b->bytes;
        if (n > ROUND) n = ROUND;
        for (; p < end; p += 16) (void)*p;
    }
    *left -= n;
    return n;
}

static BOOL w_pass(void *c, DWORD n)
{
    Block *b = c;
    b->pass(b->p, b->bytes, n);
    return TRUE;
}

static BOOL w_write(void *c, DWORD n)
{
    Block *b = c;
    while (n) b->pass(b->p, b->bytes, next_round(b, &n));
    return TRUE;
}

static BOOL w_copy32(void *c, DWORD n)
{
    Block *b = c;
    while (n) asm_copy32(b->p, b->from, b->bytes, next_round(b, &n));
    return TRUE;
}

static BOOL w_copym(void *c, DWORD n)
{
    Block *b = c;
    while (n) asm_copym(b->p, b->from, b->bytes, next_round(b, &n));
    return TRUE;
}

/* Through pointers, so the compiler calls the system's own. */
typedef void *(*Copy)(void *, const void *, size_t);
typedef void *(*Set)(void *, int, size_t);
#ifdef __arm__
static Copy volatile p_memcpy = memcpy;
static Set volatile p_memset = memset;
#else
static Copy volatile p_memcpy;      /* Windows CE 2.0 has neither */
static Set volatile p_memset;
#endif

static BOOL w_memcpy(void *c, DWORD n)
{
    Block *b = c;
    while (n) {
        DWORD i = next_round(b, &n);
        while (i--) p_memcpy(b->p, b->from, b->bytes);
    }
    return TRUE;
}

static BOOL w_memset(void *c, DWORD n)
{
    Block *b = c;
    while (n) {
        DWORD i = next_round(b, &n);
        while (i--) p_memset(b->p, 0x55, b->bytes);
    }
    return TRUE;
}

static BOOL w_chase(void *c, DWORD n)
{
    asm_chase(((Block *)c)->start, n);
    return TRUE;
}

/* A ring through one word in each of `count` cells `step` bytes apart, in a fixed random order. */
static void *make_ring(BYTE *p, DWORD count, DWORD step)
{
    DWORD i, seed = 12345;
    for (i = 0; i < count; i++) *(DWORD *)(p + i * step) = i;
    /* Sattolo's shuffle gives a single ring. */
    for (i = count - 1; i > 0; i--) {
        DWORD j, t, *a = (DWORD *)(p + i * step), *b;
        seed = seed * 1103515245 + 12345;
        j = (seed >> 8) % i;
        b = (DWORD *)(p + j * step);
        t = *a;
        *a = *b;
        *b = t;
    }
    for (i = 0; i < count; i++) {
        DWORD *a = (DWORD *)(p + i * step);
        *a = (DWORD)(p + *a * step);
    }
    return p;
}

static const struct { const char *text; DWORD bytes; } sizes[] = {
    { "1k", 1024 }, { "4k", 4096 }, { "8k", 8192 }, { "16k", 16384 }, { "32k", 32768 }, { "64k", 65536 },
    { "256k", 262144 }, { "1m", 1048576 }, { "4m", 4194304 },
};
#define SIZES (sizeof sizes / sizeof sizes[0])

static const char *named(const char *base, const char *size)
{
    static char b[40];
    Text t;
    t.text = b;
    t.size = sizeof b;
    t.used = 0;
    add_text(&t, base);
    add_text(&t, size);
    return b;
}

/* Version 2 of the write and copy tests reads small blocks first, see next_round. */
static int writing_version(DWORD bytes)
{
    return bytes <= CACHED ? 2 : 1;
}

static void block_test(const char *base, const char *size, int version, Work work, Pass pass, BYTE *p, DWORD bytes,
                       const char *unit, DWORD units)
{
    Block b;
    b.pass = pass;
    b.p = p;
    b.bytes = bytes;
    test(named(base, size), version, unit, units, work, &b, NULL);
}

static void pass_test(const char *base, const char *size, Pass pass, BYTE *p, DWORD bytes, const char *unit, DWORD units)
{
    block_test(base, size, 1, w_pass, pass, p, bytes, unit, units);
}

static void write_test(const char *base, const char *size, Pass pass, BYTE *p, DWORD bytes, const char *unit, DWORD units)
{
    block_test(base, size, writing_version(bytes), w_write, pass, p, bytes, unit, units);
}

static void copy_test(const char *base, const char *size, Work work, BYTE *to, BYTE *from, DWORD bytes)
{
    Block b;
    b.p = to;
    b.from = from;
    b.bytes = bytes;
    test(named(base, size), writing_version(bytes), "byte", bytes, work, &b, NULL);
}

static void ring_test(const char *base, const char *size, BYTE *p, DWORD count, DWORD step)
{
    Block b;
    if (g_stop) return;
    b.start = make_ring(p, count, step);
    test(named(base, size), 1, "op", 64, w_chase, &b, NULL);
}

void run_memory(void)
{
    MEMORYSTATUS m;
    DWORD largest = BIG, i;
    BYTE *a = NULL, *b, *u;
    if (g_stop) return;
#ifndef __arm__
    p_memcpy = (Copy)find_function(L"coredll.dll", L"memcpy");
    p_memset = (Set)find_function(L"coredll.dll", L"memset");
#endif
    m.dwLength = sizeof m;
    GlobalMemoryStatus(&m);
    /* Two blocks, and never more than half of what is free. */
    while (largest >= 65536 && m.dwAvailPhys / 4 < largest) largest /= 4;
    if (largest >= 65536) a = VirtualAlloc(NULL, largest * 2, MEM_COMMIT, PAGE_READWRITE);
    if (!a) {
        skip("mem", 1, "not enough free memory");
        return;
    }
    memset(a, 0x55, largest * 2);
    b = a + largest;
    for (i = 0; i < SIZES; i++) {
        const char *s = sizes[i].text;
        DWORD n = sizes[i].bytes;
        if (n > largest) {
            skip(named("mem.read32.", s), 1, "not enough free memory");
            skip(named("mem.write32.", s), 1, "not enough free memory");
            skip(named("mem.copy32.", s), 1, "not enough free memory");
            skip(named("mem.latency.", s), 1, "not enough free memory");
            continue;
        }
        pass_test("mem.read32.", s, asm_read32, a, n, "byte", n);
        write_test("mem.write32.", s, asm_write32, a, n, "byte", n);
        copy_test("mem.copy32.", s, w_copy32, a, b, n);
        pass_test("mem.readstride.", s, asm_readstride, a, n, "op", n / 32);
        ring_test("mem.latency.", s, a, n / 32, 32);
    }
    for (i = 0; i < 2; i++) {
        const char *s = i ? "1m" : "4k";
        DWORD n = i ? SMALL : 4096;
#ifndef __arm__
        if (n > largest) {
            n = largest;
            s = n == 262144 ? "256k" : "64k";
        }
#endif
        if (n > largest) {
            skip(named("mem.widths.", s), 1, "not enough free memory");
            break;
        }
        pass_test("mem.read8.", s, asm_read8, a, n, "byte", n);
        pass_test("mem.read16.", s, asm_read16, a, n, "byte", n);
        write_test("mem.write8.", s, asm_write8, a, n, "byte", n);
        write_test("mem.write16.", s, asm_write16, a, n, "byte", n);
        write_test("mem.writestride.", s, asm_writestride, a, n, "op", n / 32);
        if (CPU_HAS_MULTI) {
            pass_test("mem.readmulti.", s, asm_readm, a, n, "byte", n);
            write_test("mem.writemulti.", s, asm_writem, a, n, "byte", n);
            copy_test("mem.copymulti.", s, w_copym, a, b, n);
        } else {
            skip(named("mem.readmulti.", s), 1, "not on this processor");
            skip(named("mem.writemulti.", s), writing_version(n), "not on this processor");
            skip(named("mem.copymulti.", s), writing_version(n), "not on this processor");
        }
#ifndef __arm__
        if (!p_memcpy || !p_memset) {
            skip(named("mem.memcpy.", s), writing_version(n), "not in this Windows");
            skip(named("mem.memset.", s), writing_version(n), "not in this Windows");
            continue;
        }
#endif
        copy_test("mem.memcpy.", s, w_memcpy, a, b, n);
        copy_test("mem.memset.", s, w_memset, a, b, n);
    }
    /* One line in each of 64 pages: the lines fit any data cache, the pages don't fit a small TLB. */
    if (largest >= 64 * 4128) ring_test("mem.latency.", "64pages", a, 64, 4128);
    VirtualFree(a, 0, MEM_RELEASE);

    u = VirtualAlloc(NULL, UNCACHED, MEM_COMMIT, PAGE_READWRITE | PAGE_NOCACHE);
    if (u) {
        pass_test("mem.uncached.read32.", "64k", asm_read32, u, UNCACHED, "byte", UNCACHED);
        pass_test("mem.uncached.write32.", "64k", asm_write32, u, UNCACHED, "byte", UNCACHED);
        ring_test("mem.uncached.latency.", "64k", u, UNCACHED / 32, 32);
        VirtualFree(u, 0, MEM_RELEASE);
    } else {
        skip("mem.uncached.read32.64k", 1, "no uncached memory for programs");
        skip("mem.uncached.write32.64k", 1, "no uncached memory for programs");
        skip("mem.uncached.latency.64k", 1, "no uncached memory for programs");
    }
}
