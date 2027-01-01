/* Clocks, instruction timing, software divide and software floating point. */
#include "bench.h"

/* The step of a clock in nanoseconds, over 200 changes. A fast counter shows the time two calls take instead. */
static BOOL clock_steps(BOOL counter, U64 frequency, U64 *low, U64 *mid, U64 *high)
{
    LARGE_INTEGER a, b;
    U64 sum = 0, step;
    int i;
    *low = ~(U64)0;
    *high = 0;
    for (i = -1; i < 200 && !g_stop; i++) {
        if (counter) {
            DWORD t = GetTickCount();
            QueryPerformanceCounter(&a);
            do {
                QueryPerformanceCounter(&b);
                if (GetTickCount() - t > 200) return FALSE;    /* it stands still */
            } while (b.QuadPart == a.QuadPart);
            step = (U64)(b.QuadPart - a.QuadPart) * 1000000000 / frequency;
        } else {
            DWORD t = GetTickCount(), n;
            while ((n = GetTickCount()) == t) ;
            step = (U64)(n - t) * 1000000;
        }
        if (i < 0) continue;     /* starts part way through a step */
        sum += step;
        if (step < *low) *low = step;
        if (step > *high) *high = step;
    }
    *mid = sum / 200;
    return TRUE;
}

/* Both clocks over about ms milliseconds, spinning or asleep. Returns counter time over tick time, in millionths. */
static U64 clock_ratio(DWORD ms, BOOL sleep, U64 frequency)
{
    LARGE_INTEGER a, b;
    DWORD t = GetTickCount(), start, end;
    while ((start = GetTickCount()) == t) ;
    QueryPerformanceCounter(&a);
    do {
        if (sleep) Sleep(100);
        t = end = GetTickCount();
    } while (end - start < ms && !g_stop);
    while ((end = GetTickCount()) == t) ;
    QueryPerformanceCounter(&b);
    return (U64)(b.QuadPart - a.QuadPart) * 1000000 / frequency * 1000 / (end - start);
}

/* The tick count at the next change of the real-time clock's second. */
static DWORD second_edge(void)
{
    SYSTEMTIME a, b;
    GetSystemTime(&a);
    do {
        Sleep(1);
        GetSystemTime(&b);
    } while (a.wSecond == b.wSecond && !g_stop);
    return GetTickCount();
}

void run_clocks(void)
{
    LARGE_INTEGER f;
    U64 low, mid, high, ratio, idle;
#ifndef __arm__
    U64 step;
#endif
    DWORD a, b;
    int i;
    if (g_stop) return;
    show_test("clock");
    keep_awake();
    clock_steps(FALSE, 0, &low, &mid, &high);
    value("clock.tick.step", 1, low, mid, high, "ns");
#ifndef __arm__
    step = mid;
#endif
    f.QuadPart = 0;
    if (QueryPerformanceFrequency(&f) && f.QuadPart > 0 &&
        clock_steps(TRUE, (U64)f.QuadPart, &low, &mid, &high)) {
        info_number("clock.counter.hz", (U64)f.QuadPart);
        value("clock.counter.step", 1, low, mid, high, "ns");
        ratio = clock_ratio(3000, FALSE, (U64)f.QuadPart);
        value("clock.counter_per_tick.busy", 1, ratio, ratio, ratio, "ppm");
        idle = clock_ratio(3000, TRUE, (U64)f.QuadPart);
        value("clock.counter_per_tick.idle", 1, idle, idle, idle, "ppm");
        /* Trust the fast counter only when it is finer than a tick and agrees with it, busy and asleep. Some stop when idle. */
        g_fineClock = f.QuadPart >= 10000 && mid < 500000 && ratio > 950000 && ratio < 1050000 && idle > 950000 && idle < 1050000;
    } else {
        skip("clock.counter.step", 1, "no performance counter");
    }
    a = second_edge();
    for (i = 0; i < 5 && !g_stop; i++) second_edge();
    if (g_stop) return;
    b = GetTickCount();
    ratio = (U64)5000 * 1000000 / (b - a);
    value("clock.rtc_per_tick", 1, ratio, ratio, ratio, "ppm");
    info("clock.used", g_fineClock ? "counter" : "tick");
#ifndef __arm__
    g_targetUs = g_fineClock || step < 10000000 ? 200000 : step / 1000 * 20;
#endif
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

/* A whole number to double and back. Newer compilers leave both out unless the double is kept. */
#ifdef __arm__
#define KEPT(d) (d)
#else
static double KEPT(double d)
{
    __asm__ volatile("" : "+r"(d));
    return d;
}
#endif

static BOOL w_convert(void *c, DWORD n)
{
    int a = v_s32[0], sum = 0;
    (void)c;
    while (n--) sum += (int)KEPT((double)a--);
    v_sink = (DWORD)sum;
    return TRUE;
}

static void code_test(const char *name, DWORD bytes)
{
    test(name, VERSION_CODE, "op", bytes / CPU_OP_BYTES, w_code, &bytes, NULL);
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
    keep_awake();
    for (i = 0; i < PASSES; i++) {
        DWORD loops = 1000;
        do {
            loops *= 2;
            t = CLOCK_START();
            asm_add(loops);
            t = now_us() - t;
        } while (t < CLOCK_US && loops < 0x400000);
        khz = (U64)loops * ASM_ADDS * 1000 / (t ? t : 1);
        for (j = i; j > 0 && all[j - 1] > khz; j--) all[j] = all[j - 1];
        all[j] = khz;
    }
    value(name, 1, all[0], all[1], all[2], "kHz");
    return all[PASSES - 1];
}

void run_cpu(void)
{
    DWORD small = 0x55, large = 0x87654321;
    test("cpu.add", 1, "op", ASM_ADDS, w_add, NULL, NULL);
    test("cpu.logic", VERSION_LOGIC, "op", ASM_ADDS, w_logic, NULL, NULL);
    test("cpu.shift", VERSION_SHIFT, "op", ASM_ADDS, w_shift, NULL, NULL);
    test("cpu.mul.small", VERSION_MUL, "op", ASM_ADDS, w_mul, &small, NULL);
    test("cpu.mul.large", VERSION_MUL, "op", ASM_ADDS, w_mul, &large, NULL);
    if (CPU_HAS_LONG_MUL) {
        test("cpu.mull.small", VERSION_MUL, "op", ASM_ADDS, w_mull, &small, NULL);
        test("cpu.mull.large", VERSION_MUL, "op", ASM_ADDS, w_mull, &large, NULL);
    } else {
        skip("cpu.mull.small", VERSION_MUL, "not on this processor");
        skip("cpu.mull.large", VERSION_MUL, "not on this processor");
    }
    test("cpu.loop", 1, "op", 1, w_loop, NULL, NULL);
    test("cpu.branch.taken", VERSION_BRANCH, "op", ASM_BRANCHES, w_branch, NULL, NULL);
    test("cpu.branch.not", VERSION_NOTTAKEN, "op", ASM_NOTTAKEN, w_nottaken, NULL, NULL);
    test("cpu.call", VERSION_BRANCH, "op", ASM_BRANCHES, w_call, NULL, NULL);
    code_test("cpu.code.4k", 4096);
    code_test("cpu.code.8k", 8192);
    code_test("cpu.code.16k", 16384);
    code_test("cpu.code.32k", 32768);
    code_test("cpu.code.64k", 65536);
    test("cpu.div.u32", VERSION_DIV, "op", 1, w_divu, NULL, NULL);
    test("cpu.div.s32", VERSION_DIV, "op", 1, w_divs, NULL, NULL);
    test("cpu.div.u64", VERSION_SOFT, "op", 1, w_divu64, NULL, NULL);
    test("cpu.float.add", VERSION_SOFT, "op", 8, w_fadd, NULL, NULL);
    test("cpu.float.mul", VERSION_SOFT, "op", 8, w_fmul, NULL, NULL);
    test("cpu.float.div", VERSION_SOFT, "op", 8, w_fdiv, NULL, NULL);
    test("cpu.double.add", VERSION_SOFT, "op", 8, w_dadd, NULL, NULL);
    test("cpu.double.mul", VERSION_SOFT, "op", 8, w_dmul, NULL, NULL);
    test("cpu.double.div", VERSION_SOFT, "op", 8, w_ddiv, NULL, NULL);
    test("cpu.double.int", VERSION_SOFT, "op", 2, w_convert, NULL, NULL);
}
