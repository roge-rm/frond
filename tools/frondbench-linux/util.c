/* Text and numbers. */
#include "bench.h"

void text_begin(Text *t, char *b, DWORD size)
{
    t->text = b;
    t->size = size;
    t->used = 0;
    b[0] = 0;
}

void add_text(Text *t, const char *s)
{
    while (*s && t->used + 1 < t->size) t->text[t->used++] = *s++;
    t->text[t->used] = 0;
}

void add_clean(Text *t, const char *s)
{
    char c[2] = {0, 0};
    for (; *s && *s != '\n'; s++) {
        c[0] = *s < 32 || *s > 126 ? '?' : *s;
        add_text(t, *s == '\t' ? " " : c);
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

int length(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    return n;
}

BOOL same(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

BOOL starts(const char *s, const char *with)
{
    while (*with) if (*s++ != *with++) return FALSE;
    return TRUE;
}

const char *find(const char *s, const char *part)
{
    for (; *s; s++) if (starts(s, part)) return s;
    return NULL;
}

void join(char *to, const char *a, const char *b)
{
    Text t;
    text_begin(&t, to, PATH_SIZE);
    add_text(&t, a);
    add_text(&t, b);
}

DWORD number_at(const char *s)
{
    DWORD n = 0;
    while (*s == ' ' || *s == '\t' || *s == ':') s++;
    while (*s >= '0' && *s <= '9') n = n * 10 + (DWORD)(*s++ - '0');
    return n;
}
