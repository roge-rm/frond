/* Text, numbers and strings. The C library on Windows CE 2.0 has no printf family to rely on. */
#include "bench.h"

void add_text(Text *t, const char *s)
{
    while (*s && t->used + 1 < t->size) t->text[t->used++] = *s++;
    t->text[t->used] = 0;
}

/* ASCII only: anything else becomes ?, and control characters a space. */
void add_wide(Text *t, const WCHAR *s)
{
    char c[2] = {0, 0};
    for (; *s; s++) {
        c[0] = *s < 32 ? ' ' : *s < 127 ? (char)*s : '?';
        add_text(t, c);
    }
}

void add_fixed(Text *t, U64 n, int decimals)
{
    char b[32];
    int i = sizeof b - 1, digits = 0;
    b[i] = 0;
    do {
        if (decimals && digits == decimals) b[--i] = '.';
        b[--i] = (char)('0' + (int)(n % 10));
        n /= 10;
        digits++;
    } while (n || digits <= decimals);
    add_text(t, b + i);
}

void add_number(Text *t, U64 n)
{
    add_fixed(t, n, 0);
}

void add_hex(Text *t, DWORD n)
{
    char b[9];
    int i;
    for (i = 7; i >= 0; i--, n >>= 4) b[i] = "0123456789abcdef"[n & 15];
    b[8] = 0;
    add_text(t, b);
}

BOOL enough_memory(DWORD bytes)
{
    MEMORYSTATUS m;
    m.dwLength = sizeof m;
    GlobalMemoryStatus(&m);
    return m.dwAvailPhys / 2 >= bytes;
}

/* A function that isn't on every Windows CE, or NULL. */
FARPROC find_function(const WCHAR *dll, const WCHAR *name)
{
    HINSTANCE h = LoadLibraryW(dll);
#ifdef __sh__
    return h ? with_home(GetProcAddressW(h, name)) : NULL;
#else
    return h ? GetProcAddressW(h, name) : NULL;
#endif
}

int wide_length(const WCHAR *s)
{
    int n = 0;
    while (s[n]) n++;
    return n;
}

void wide_copy(WCHAR *to, const WCHAR *from, int size)
{
    while (*from && --size > 0) *to++ = *from++;
    *to = 0;
}

void wide_add(WCHAR *to, const WCHAR *from, int size)
{
    int n = wide_length(to);
    wide_copy(to + n, from, size - n);
}

static WCHAR lower(WCHAR c)
{
    return c >= 'A' && c <= 'Z' ? (WCHAR)(c + 32) : c;
}

BOOL wide_has(const WCHAR *s, const WCHAR *part)
{
    for (; *s; s++) {
        int i = 0;
        while (part[i] && lower(s[i]) == lower(part[i])) i++;
        if (!part[i]) return TRUE;
    }
    return !*part;
}
