/*
 * Straight to the screen's memory through /dev/fb0. The picture there is kept and put back. Also the banner that shows
 * how far the run is when there is no terminal.
 */
#include "bench.h"
#include "font.h"

#define GET_VARIABLE 0x4600
#define GET_FIXED 0x4602
typedef struct {
    DWORD width, height, virtualWidth, virtualHeight, x, y, bits, rest[33];
} Variable;
typedef struct {
    char id[16];
    DWORD start, bytes, type, typeAux, visual;
    WORD xStep, yStep, yWrap, pad;
    DWORD pitch, io, ioBytes, accelerator;
    WORD spare[3], pad2;
} Fixed;

typedef struct {
    BYTE *first;               /* pixel 0, 0 */
    DWORD bytes, lines, pitch;
    void *mapped;
    DWORD mappedBytes;
} Screen;

/* NULL, or why the screen can't be used. */
static const char *open_screen(Screen *s, BOOL tell)
{
    Variable v;
    Fixed f;
    const char *wrong = NULL;
    int fd = (int)sys_open("/dev/fb0", O_RDWR, 0);
    if (fd < 0) return "the system doesn't let programs open /dev/fb0";
    memset(&v, 0, sizeof v);
    memset(&f, 0, sizeof f);
    if (sys_ioctl(fd, GET_VARIABLE, &v) < 0 || sys_ioctl(fd, GET_FIXED, &f) < 0) {
        sys_close(fd);
        return "no answer about its size";
    }
    if (tell) {
        info_begin("screen");
        add_text(&g_results, "width=");
        add_number(&g_results, v.width);
        add_text(&g_results, " height=");
        add_number(&g_results, v.height);
        add_text(&g_results, " depth=");
        add_number(&g_results, v.bits);
        add_text(&g_results, " ypitch=");
        add_number(&g_results, f.pitch);
        add_text(&g_results, " name=");
        f.id[15] = 0;
        add_clean(&g_results, f.id);
        line_end();
    }
    s->bytes = (v.width * 2) & ~31UL;
    s->lines = v.height;
    s->pitch = f.pitch;
    s->mappedBytes = f.bytes;
    if (v.bits != 16) wrong = "not a 16 bit screen";
    else if (s->bytes < 64 || s->lines < 32 || s->lines > 4096 || s->pitch < v.width * 2 || s->pitch > 16384 || s->pitch % 4 ||
             v.y > 4096 || v.x > 4096 || (v.y + v.height) * s->pitch > f.bytes || v.x % 2) wrong = "its layout isn't known";
    if (!wrong) {
        s->mapped = sys_mmap(f.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd);
        if (FAILED(s->mapped)) wrong = "the system doesn't let programs map /dev/fb0";
        else s->first = (BYTE *)s->mapped + v.y * s->pitch + v.x * 2;
    }
    sys_close(fd);
    return wrong;
}

static void close_screen(Screen *s)
{
    sys_munmap(s->mapped, s->mappedBytes);
}

static BOOL rows(Screen *s, DWORD n, DWORD bytes, DWORD lines, void (*row)(void *, DWORD, DWORD))
{
    while (n--) {
        DWORD y;
        for (y = 0; y < lines; y++) row(s->first + y * s->pitch, bytes, 1);
    }
    return TRUE;
}

static BOOL w_write(void *c, DWORD n) { Screen *s = c; return rows(s, n, s->bytes, s->lines, asm_write32); }
static BOOL w_write16(void *c, DWORD n) { Screen *s = c; return rows(s, n, s->bytes, s->lines, asm_write16); }
static BOOL w_read(void *c, DWORD n) { Screen *s = c; return rows(s, n, s->bytes, s->lines, asm_read32); }
static BOOL w_small(void *c, DWORD n) { return rows(c, n, 64, 32, asm_write16); }

/* A whole picture from ordinary memory, as a program shows what it drew. */
static BYTE *g_picture;
static BOOL w_copy(void *c, DWORD n)
{
    Screen *s = c;
    while (n--) {
        DWORD y;
        for (y = 0; y < s->lines; y++) asm_copy32(s->first + y * s->pitch, g_picture + y * s->bytes, s->bytes, 1);
    }
    return TRUE;
}

void run_screen(void)
{
    Screen s;
    DWORD all, y;
    const char *wrong;
    if (g_stop) return;
    show_warning("The screen flashes next, for about 5 seconds.");
    if (g_stop) return;
    wrong = open_screen(&s, TRUE);
    if (wrong) {
        skip("screen.direct", 1, wrong);
        return;
    }
    banner_end();
    all = s.bytes * s.lines;
    g_picture = big_block(all);
    if (g_picture) {
        for (y = 0; y < s.lines; y++) memcpy(g_picture + y * s.bytes, s.first + y * s.pitch, s.bytes);
        test("screen.direct.write.full", 1, "pixel", all / 2, w_write, &s, "raw");
        test("screen.direct.write16.full", 1, "pixel", all / 2, w_write16, &s, "raw");
        test("screen.direct.read.full", 1, "pixel", all / 2, w_read, &s, "raw");
        test("screen.direct.write16.32x32", 1, "pixel", 32 * 32, w_small, &s, "raw");
        test("screen.direct.copy.full", 1, "pixel", all / 2, w_copy, &s, "raw");
        for (y = 0; y < s.lines; y++) memcpy(s.first + y * s.pitch, g_picture + y * s.bytes, s.bytes);
        sys_munmap(g_picture, all);
    } else {
        skip("screen.direct", 1, "not enough memory to keep the picture");
    }
    close_screen(&s);
}

#define DOT 2                  /* pixels to a dot of the letters */
#define ACROSS 52              /* letters in a line */
#define WIDE (ACROSS * 6 * DOT + 16)
#define HIGH (2 * 10 * DOT + 12)
static WORD g_under[WIDE * HIGH];
static BOOL g_shown;

/*
 * The banner is along the top of the screen as Qtopia holds it: the panel is a portrait one, turned a quarter for the
 * keyboard. The system tells its programs which way it started.
 */
static WORD *place(const Screen *s, BOOL upright, int x, int y)
{
    int width = upright ? (int)s->bytes / 2 : (int)s->lines, height = upright ? (int)s->lines : (int)s->bytes / 2;
    x += (width - WIDE) / 2;
    if (upright) return (WORD *)(void *)(s->first + (DWORD)y * s->pitch) + x;
    return (WORD *)(void *)(s->first + (DWORD)x * s->pitch) + (height - 1 - y);
}

static BOOL banner_screen(Screen *s, BOOL *upright)
{
    if (open_screen(s, FALSE)) return FALSE;
    *upright = find(environment("QWS_DISPLAY"), "Rot0") || s->bytes / 2 > s->lines;
    if (*upright ? s->bytes / 2 >= WIDE && s->lines >= HIGH : s->lines >= WIDE && s->bytes / 2 >= HIGH) return TRUE;
    close_screen(s);
    return FALSE;
}

void banner(const char *one, const char *two)
{
    const char *text[2];
    Screen s;
    BOOL upright;
    int x, y;
    text[0] = one;
    text[1] = two;
    if (!banner_screen(&s, &upright)) return;
    for (y = 0; y < HIGH; y++) for (x = 0; x < WIDE; x++) {
        WORD *p = place(&s, upright, x, y);
        if (!g_shown) g_under[y * WIDE + x] = *p;
        *p = x < 2 || y < 2 || x >= WIDE - 2 || y >= HIGH - 2 ? 0x0000 : 0xffff;
    }
    for (y = 0; y < 2; y++) for (x = 0; x < ACROSS && text[y][x]; x++) {
        int column, row, dx, dy;
        BYTE c = (BYTE)text[y][x];
        if (c < 32 || c > 126) c = '?';
        for (column = 0; column < 5; column++) for (row = 0; row < 7; row++) if (font[c - 32][column] >> row & 1)
            for (dx = 0; dx < DOT; dx++) for (dy = 0; dy < DOT; dy++)
                *place(&s, upright, 8 + (x * 6 + column) * DOT + dx, 7 + (y * 10 + row) * DOT + dy) = 0x0000;
    }
    g_shown = TRUE;
    close_screen(&s);
}

/* Puts back what the banner covered. */
void banner_end(void)
{
    Screen s;
    BOOL upright;
    int x, y;
    if (!g_shown || !banner_screen(&s, &upright)) return;
    for (y = 0; y < HIGH; y++) for (x = 0; x < WIDE; x++) *place(&s, upright, x, y) = g_under[y * WIDE + x];
    g_shown = FALSE;
    close_screen(&s);
}
