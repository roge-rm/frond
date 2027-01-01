/* Clocks, instruction timing, software divide and software floating point. */
#include "bench.h"

/* Seconds of the day on the real-time clock, from the kernel's text about it. */
DWORD rtc_seconds(void)
{
    char b[256];
    const char *p;
    if (!read_file("/proc/driver/rtc", b, sizeof b) || !(p = find(b, "rtc_time"))) return 0;
    while (*p && (*p < '0' || *p > '9')) p++;
    if (length(p) < 8) return 0;
    return number_at(p) * 3600 + number_at(p + 3) * 60 + number_at(p + 6);
}

/* The time of day at the next change of the real-time clock's second. */
static U64 second_edge(void)
{
    DWORD a = rtc_seconds();
    while (rtc_seconds() == a && !g_stop) sleep_ms(1);
    return now_us();
}

void run_clocks(void)
{
    U64 low = ~(U64)0, high = 0, sum = 0, a, b, step;
    long ticks;
    int i;
    if (g_stop) return;
    show_test("clock");
    for (i = 0; i < 200; i++) {
        a = now_us();
        while ((b = now_us()) == a) ;
        step = (b - a) * 1000;
        sum += step;
        if (step < low) low = step;
        if (step > high) high = step;
    }
    value("clock.time.step", 1, low, sum / 200, high, "ns");
    /* The kernel's ticks against its time, busy for 3 seconds. */
    ticks = sys_times();
    a = now_us();
    while (now_us() - a < 3000000 && !g_stop) ;
    ticks = sys_times() - ticks;
    if (g_stop) return;
    value("clock.ticks_per_time.busy", 1, (U64)ticks, (U64)ticks, (U64)ticks, "ticks_in_3s");
    if (rtc_seconds()) {
        a = second_edge();
        for (i = 0; i < 5 && !g_stop; i++) b = second_edge();
        if (g_stop) return;
        step = (U64)5000000 * 1000000 / (b - a);
        value("clock.rtc_per_time", 1, step, step, step, "ppm");
    } else {
        skip("clock.rtc_per_time", 1, "the kernel doesn't show its real-time clock");
    }
    info("clock.used", "gettimeofday");
}

static BOOL w_add(void *c, DWORD n) { (void)c; asm_add(n); return TRUE; }
static BOOL w_logic(void *c, DWORD n) { (void)c; asm_logic(n); return TRUE; }
static BOOL w_shift(void *c, DWORD n) { (void)c; asm_shift(n); return TRUE; }
static BOOL w_mul(void *c, DWORD n) { asm_mul(n, *(DWORD *)c); return TRUE; }
static BOOL w_mull(void *c, DWORD n) { asm_mull(n, *(DWORD *)c); return TRUE; }
static BOOL w_loop(void *c, DWORD n) { (void)c; asm_loop(n); return TRUE; }
static BOOL w_branch(void *c, DWORD n) { (void)c; asm_branch(n); return TRUE; }
static BOOL w_nottaken(void *c, DWORD n) { (void)c; asm_nottaken(n); return TRUE; }
static BOOL w_call(void *c, DWORD n) { (void)c; asm_call(n); return TRUE; }
static BOOL w_code(void *c, DWORD n) { asm_code(*(DWORD *)c, n); return TRUE; }

/* The operands go through volatiles so the compiler can't work any of this out itself. */
static volatile DWORD v_u32[2] = { 0xfffffff0, 10 };
static volatile int v_s32[2] = { 0x7ffffff0, -12345 };
static volatile U64 v_u64[2] = { 0xfffffffffffffff0ULL, 1000003 };
static volatile float v_float[3] = { 1.2345678f, 1.0000117f, 0.7654321f };
static volatile double v_double[3] = { 1.23456789012345, 1.0000117000123, 0.76543210987654 };
static volatile DWORD v_sink;
static volatile float v_fsink;
static volatile double v_dsink;

static BOOL w_divu(void *c, DWORD n)
{
    DWORD a = v_u32[0], b = v_u32[1], sum = 0;
    (void)c;
    while (n--) sum += a-- / b;
    v_sink = sum;
    return TRUE;
}

static BOOL w_divs(void *c, DWORD n)
{
    int a = v_s32[0], b = v_s32[1], sum = 0;
    (void)c;
    while (n--) sum += a-- / b;
    v_sink = (DWORD)sum;
    return TRUE;
}

static BOOL w_divu64(void *c, DWORD n)
{
    U64 a = v_u64[0], b = v_u64[1], sum = 0;
    (void)c;
    while (n--) sum += a-- / b;
    v_sink = (DWORD)sum;
    return TRUE;
}

/* Eight operations a loop; the values stay ordinary numbers however long it runs. */
#define FLOAT_WORK(name, type, table, sink, one, two) \
    static BOOL name(void *c, DWORD n) \
    { \
        type x = table[0], y = table[1], z = table[2]; \
        (void)c; \
        while (n--) { one; two; one; two; one; two; one; two; } \
        sink = x + z; \
        return TRUE; \
    }
FLOAT_WORK(w_fadd, float, v_float, v_fsink, x = x + y, x = x - z)
FLOAT_WORK(w_fmul, float, v_float, v_fsink, x = y * z, z = x * y)
FLOAT_WORK(w_fdiv, float, v_float, v_fsink, x = y / z, z = y / x)
FLOAT_WORK(w_dadd, double, v_double, v_dsink, x = x + y, x = x - z)
FLOAT_WORK(w_dmul, double, v_double, v_dsink, x = y * z, z = x * y)
FLOAT_WORK(w_ddiv, double, v_double, v_dsink, x = y / z, z = y / x)

/* A whole number to double and back. */
static BOOL w_convert(void *c, DWORD n)
{
    int a = v_s32[0], sum = 0;
    (void)c;
    while (n--) sum += (int)(double)a--;
    v_sink = (DWORD)sum;
    return TRUE;
}

static void code_test(const char *name, DWORD bytes)
{
    test(name, 1, "op", bytes / 4, w_code, &bytes, NULL);
}

/*
 * The clock worked out from adds, which take one cycle each on the processors these handhelds have. Returns the fastest
 * pass in kHz, as other programs can only make a pass slower, or 0 when stopped.
 */
U64 run_clock_speed(const char *name)
{
    U64 t, all[PASSES], khz;
    int i, j;
    if (g_stop) return 0;
    show_test(name);
    for (i = 0; i < PASSES; i++) {
        DWORD loops = 1000;
        do {
            loops *= 2;
            t = now_us();
            asm_add(loops);
            t = now_us() - t;
        } while (t < 100000 && loops < 0x400000);
        khz = (U64)loops * ASM_ADDS * 1000 / (t ? t : 1);
        for (j = i; j > 0 && all[j - 1] > khz; j--) all[j] = all[j - 1];
        all[j] = khz;
    }
    value(name, 1, all[0], all[1], all[2], "kHz");
    return all[PASSES - 1];
}

static BOOL w_mul_apart(void *c, DWORD n) { asm_mul_apart(n, *(DWORD *)c); return TRUE; }
static BOOL w_mla(void *c, DWORD n) { asm_mla(n, *(DWORD *)c); return TRUE; }
static BOOL w_mul16(void *c, DWORD n) { (void)c; asm_mul16(n); return TRUE; }
static BOOL w_clz(void *c, DWORD n) { (void)c; asm_clz(n); return TRUE; }
static BOOL w_loaduse(void *c, DWORD n) { asm_loaduse(n, c); return TRUE; }
static BOOL w_swap(void *c, DWORD n) { asm_swap(n, c); return TRUE; }
static BOOL w_random(void *c, DWORD n) { (void)c; asm_branch_random(n); return TRUE; }

void run_cpu(void)
{
    DWORD small = 0x55, large = 0x87654321, word = 1;
    test("cpu.add", 1, "op", ASM_ADDS, w_add, NULL, NULL);
    test("cpu.logic", 1, "op", ASM_ADDS, w_logic, NULL, NULL);
    test("cpu.shift", 1, "op", ASM_ADDS, w_shift, NULL, NULL);
    test("cpu.mul.small", 1, "op", ASM_ADDS, w_mul, &small, NULL);
    test("cpu.mul.large", 1, "op", ASM_ADDS, w_mul, &large, NULL);
    test("cpu.mull.small", 1, "op", ASM_ADDS, w_mull, &small, NULL);
    test("cpu.mull.large", 1, "op", ASM_ADDS, w_mull, &large, NULL);
    test("cpu.mul.apart.small", 1, "op", MORE_OPS, w_mul_apart, &small, NULL);
    test("cpu.mul.apart.large", 1, "op", MORE_OPS, w_mul_apart, &large, NULL);
    test("cpu.mla.small", 1, "op", MORE_OPS, w_mla, &small, NULL);
    test("cpu.mla.large", 1, "op", MORE_OPS, w_mla, &large, NULL);
    test("cpu.mul16", 1, "op", MORE_OPS, w_mul16, NULL, NULL);
    test("cpu.clz", 1, "op", MORE_OPS, w_clz, NULL, NULL);
    test("cpu.loaduse", 1, "pair", MORE_OPS, w_loaduse, &word, NULL);
    test("cpu.swap", 1, "op", MORE_OPS, w_swap, &word, NULL);
    test("cpu.loop", 1, "op", 1, w_loop, NULL, NULL);
    test("cpu.branch.taken", 1, "op", ASM_BRANCHES, w_branch, NULL, NULL);
    test("cpu.branch.not", 1, "op", ASM_NOTTAKEN, w_nottaken, NULL, NULL);
    test("cpu.branch.random", 1, "op", MORE_BRANCHES, w_random, NULL, NULL);
    test("cpu.call", 1, "op", ASM_BRANCHES, w_call, NULL, NULL);
    code_test("cpu.code.4k", 4096);
    code_test("cpu.code.8k", 8192);
    code_test("cpu.code.16k", 16384);
    code_test("cpu.code.32k", 32768);
    code_test("cpu.code.64k", 65536);
    test("cpu.div.u32", 1, "op", 1, w_divu, NULL, NULL);
    test("cpu.div.s32", 1, "op", 1, w_divs, NULL, NULL);
    test("cpu.div.u64", 1, "op", 1, w_divu64, NULL, NULL);
    test("cpu.float.add", 1, "op", 8, w_fadd, NULL, NULL);
    test("cpu.float.mul", 1, "op", 8, w_fmul, NULL, NULL);
    test("cpu.float.div", 1, "op", 8, w_fdiv, NULL, NULL);
    test("cpu.double.add", 1, "op", 8, w_dadd, NULL, NULL);
    test("cpu.double.mul", 1, "op", 8, w_dmul, NULL, NULL);
    test("cpu.double.div", 1, "op", 8, w_ddiv, NULL, NULL);
    test("cpu.double.int", 1, "op", 2, w_convert, NULL, NULL);
}
