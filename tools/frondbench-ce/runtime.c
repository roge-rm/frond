/*
 * What the compiler calls for on MIPS and SH-3: block copies, 64-bit divides and floating point, as GCC's own libraries
 * for these aren't built for the processors in these handhelds. Floats round to nearest. Numbers too small for a normal
 * float become 0, and there are no NaNs.
 */
typedef unsigned U32;
typedef unsigned long long U64;
typedef union { float f; U32 u; } Float;
typedef union { double f; U64 u; } Double;

#ifndef FRONDBENCH_TEST
void *memcpy(void *to, const void *from, __SIZE_TYPE__ n)
{
    unsigned char *a = to;
    const unsigned char *b = from;
    while (n--) *a++ = *b++;
    return to;
}

void *memset(void *to, int c, __SIZE_TYPE__ n)
{
    unsigned char *a = to;
    for (; n && (U32)(__SIZE_TYPE__)a & 3; n--) *a++ = (unsigned char)c;
    for (; n >= 4; n -= 4, a += 4) *(U32 *)a = (unsigned char)c * 0x01010101u;
    while (n--) *a++ = (unsigned char)c;
    return to;
}
#endif

static U64 divide(U64 a, U64 b, U64 *rest)
{
    U64 r = 0;
    int i, n = 64;
    if (!(a >> 32)) {
        if (!(b >> 32)) {
            *rest = (U32)a % (U32)b;
            return (U32)a / (U32)b;
        }
        a <<= 32;
        n = 32;
    }
    for (i = 0; i < n; i++) {
        r = r << 1 | a >> 63;
        a <<= 1;
        if (r >= b) {
            r -= b;
            a |= 1;
        }
    }
    *rest = r;
    return a;
}

U64 __udivdi3(U64 a, U64 b)
{
    U64 r;
    return divide(a, b, &r);
}

U64 __umoddi3(U64 a, U64 b)
{
    U64 r;
    divide(a, b, &r);
    return r;
}

/* m has its top bit at bit 30, so there are 7 bits to round off. The top bit adds one to the exponent. */
static float pack_float(U32 sign, int e, U32 m)
{
    Float r;
    U32 low = m & 0x7f;
    m = (m + 0x40) >> 7;
    if (low == 0x40) m &= ~1u;
    r.u = sign;
    if (e >= 255) r.u |= 0x7f800000;
    else if (e > 0) r.u |= ((U32)(e - 1) << 23) + m;
    return r.f;
}

static float add_float(U32 a, U32 b)
{
    U32 t, m, n, sign;
    int e, d;
    Float r;
    if ((a & 0x7fffffff) < (b & 0x7fffffff)) {
        t = a;
        a = b;
        b = t;
    }
    sign = a & 0x80000000;
    e = (int)(a >> 23 & 255);
    d = e - (int)(b >> 23 & 255);
    if (!(b >> 23 & 255) || d > 30) {
        r.u = a;
        return r.f;
    }
    m = (a << 7 & 0x3fffff80) | 0x40000000;
    n = (b << 7 & 0x3fffff80) | 0x40000000;
    if (d) n = n >> d | ((n << (32 - d)) != 0);
    if (!((a ^ b) >> 31)) {
        m += n;
        if (m >> 31) {
            m = m >> 1 | (m & 1);
            e++;
        }
    } else {
        m -= n;
        if (!m) return 0;
        while (!(m >> 30)) {
            m <<= 1;
            e--;
        }
    }
    return pack_float(sign, e, m);
}

float __addsf3(float x, float y)
{
    Float a, b;
    a.f = x;
    b.f = y;
    return add_float(a.u, b.u);
}

float __subsf3(float x, float y)
{
    Float a, b;
    a.f = x;
    b.f = y;
    return add_float(a.u, b.u ^ 0x80000000);
}

float __mulsf3(float x, float y)
{
    Float a, b;
    U32 sign, m;
    U64 p;
    int e;
    a.f = x;
    b.f = y;
    sign = (a.u ^ b.u) & 0x80000000;
    e = (int)(a.u >> 23 & 255) + (int)(b.u >> 23 & 255) - 127;
    if (!(a.u >> 23 & 255) || !(b.u >> 23 & 255)) return pack_float(sign, 0, 0);
    p = (U64)((a.u & 0x7fffff) | 0x800000) * (((b.u & 0x7fffff) | 0x800000) << 8);
    m = (U32)(p >> 24) | ((U32)p << 8 != 0);
    if (m >> 31) {
        m = m >> 1 | (m & 1);
        e++;
    }
    return pack_float(sign, e, m);
}

float __divsf3(float x, float y)
{
    Float a, b;
    U32 sign, m, n, q = 0;
    int e, i;
    a.f = x;
    b.f = y;
    sign = (a.u ^ b.u) & 0x80000000;
    e = (int)(a.u >> 23 & 255) - (int)(b.u >> 23 & 255) + 127;
    if (!(a.u >> 23 & 255)) return pack_float(sign, 0, 0);
    if (!(b.u >> 23 & 255)) return pack_float(sign, 255, 0);
    m = (a.u & 0x7fffff) | 0x800000;
    n = (b.u & 0x7fffff) | 0x800000;
    if (m < n) {
        m <<= 1;
        e--;
    }
    for (i = 0; i < 31; i++) {
        q <<= 1;
        if (m >= n) {
            m -= n;
            q |= 1;
        }
        m <<= 1;
    }
    return pack_float(sign, e, q | (m != 0));
}

/* The same with the top bit at bit 62 and 10 bits to round off. */
static double pack_double(U64 sign, int e, U64 m)
{
    Double r;
    U32 low = (U32)m & 0x3ff;
    m = (m + 0x200) >> 10;
    if (low == 0x200) m &= ~(U64)1;
    r.u = sign;
    if (e >= 2047) r.u |= (U64)0x7ff00000 << 32;
    else if (e > 0) r.u |= ((U64)(e - 1) << 52) + m;
    return r.f;
}

#define SIGN ((U64)1 << 63)
#define TOP ((U64)1 << 62)
#define EXPONENT(u) ((int)((u) >> 52 & 2047))
#define MANTISSA(u) (((u) << 10 & (TOP - 1)) | TOP)

static double add_double(U64 a, U64 b)
{
    U64 t, m, n, sign;
    int e, d;
    Double r;
    if ((a & ~SIGN) < (b & ~SIGN)) {
        t = a;
        a = b;
        b = t;
    }
    sign = a & SIGN;
    e = EXPONENT(a);
    d = e - EXPONENT(b);
    if (!EXPONENT(b) || d > 62) {
        r.u = a;
        return r.f;
    }
    m = MANTISSA(a);
    n = MANTISSA(b);
    if (d) n = n >> d | ((n << (64 - d)) != 0);
    if (!((a ^ b) >> 63)) {
        m += n;
        if (m >> 63) {
            m = m >> 1 | (m & 1);
            e++;
        }
    } else {
        m -= n;
        if (!m) return 0;
        while (!(m >> 62)) {
            m <<= 1;
            e--;
        }
    }
    return pack_double(sign, e, m);
}

double __adddf3(double x, double y)
{
    Double a, b;
    a.f = x;
    b.f = y;
    return add_double(a.u, b.u);
}

double __subdf3(double x, double y)
{
    Double a, b;
    a.f = x;
    b.f = y;
    return add_double(a.u, b.u ^ SIGN);
}

double __muldf3(double x, double y)
{
    Double a, b;
    U64 sign, m, n, low, mid, high;
    int e;
    a.f = x;
    b.f = y;
    sign = (a.u ^ b.u) & SIGN;
    e = EXPONENT(a.u) + EXPONENT(b.u) - 1023;
    if (!EXPONENT(a.u) || !EXPONENT(b.u)) return pack_double(sign, 0, 0);
    m = MANTISSA(a.u) << 1;
    n = MANTISSA(b.u) << 1;
    low = (U64)(U32)m * (U32)n;
    mid = (m >> 32) * (U32)n + (low >> 32);
    high = (m >> 32) * (n >> 32);
    low = ((U64)(U32)m * (n >> 32) + (U32)mid) | ((U32)low != 0);
    high += (mid >> 32) + (low >> 32);
    m = high | ((U32)low != 0);
    if (m >> 63) {
        m = m >> 1 | (m & 1);
        e++;
    }
    return pack_double(sign, e, m);
}

double __divdf3(double x, double y)
{
    Double a, b;
    U64 sign, m, n, q = 0;
    int e, i;
    a.f = x;
    b.f = y;
    sign = (a.u ^ b.u) & SIGN;
    e = EXPONENT(a.u) - EXPONENT(b.u) + 1023;
    if (!EXPONENT(a.u)) return pack_double(sign, 0, 0);
    if (!EXPONENT(b.u)) return pack_double(sign, 2047, 0);
    m = MANTISSA(a.u) >> 10;
    n = MANTISSA(b.u) >> 10;
    if (m < n) {
        m <<= 1;
        e--;
    }
    for (i = 0; i < 63; i++) {
        q <<= 1;
        if (m >= n) {
            m -= n;
            q |= 1;
        }
        m <<= 1;
    }
    return pack_double(sign, e, q | (m != 0));
}

double __floatsidf(int n)
{
    U32 m = n < 0 ? -(U32)n : (U32)n;
    int e = 1023 + 31;
    if (!m) return 0;
    while (!(m >> 31)) {
        m <<= 1;
        e--;
    }
    return pack_double(n < 0 ? SIGN : 0, e, (U64)m << 31);
}

int __fixdfsi(double x)
{
    Double a;
    int e;
    U32 m;
    a.f = x;
    e = EXPONENT(a.u) - 1023;
    if (e < 0) return 0;
    if (e > 30) return a.u >> 63 ? (int)0x80000000 : 0x7fffffff;
    m = (U32)(MANTISSA(a.u) >> 31) >> (31 - e);
    return a.u >> 63 ? -(int)m : (int)m;
}

#if !defined(FRONDBENCH_TEST)
#include "bench.h"

/* Not in Windows CE 2.0. */
int WINAPI ExtEscape(HDC dc, int code, int size, LPCSTR in, int outSize, LPSTR out)
{
    typedef int (WINAPI *Escape)(HDC, int, int, LPCSTR, int, LPSTR);
    Escape escape = (Escape)find_function(L"coredll.dll", L"ExtEscape");
    return escape ? escape(dc, code, size, in, outSize, out) : 0;
}

#ifdef __sh__
FARPROC home_targets[32];
extern const BYTE home_calls[];

/* A way to call p with the stack Windows wants. See imports.S. */
FARPROC with_home(FARPROC p)
{
    int i;
    if (!p) return NULL;
    for (i = 0; i < 32; i++) {
        if (!home_targets[i]) home_targets[i] = p;
        if (home_targets[i] == p) return (FARPROC)(home_calls + 6 * i);
    }
    return NULL;
}
#endif
#endif
