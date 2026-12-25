/* Drawing through Windows, then straight to the screen's memory. All rates are per pixel, so screens of any size compare. */
#include "bench.h"

typedef struct {
    HWND window;
    HDC dc, source;
    HGDIOBJ brush[2];
    int width, height;         /* of the screen */
    int w, h;                  /* of one operation */
    DWORD count;
} Screen;

/* Nothing is timed until the drawing before it is really on the screen. */
static BOOL finish(Screen *s)
{
    GetPixel(s->dc, 0, 0);
    return TRUE;
}

/* Small operations step across the screen, each at an even place. */
static void place(Screen *s, int *x, int *y)
{
    DWORD across = (DWORD)((s->width - 16) / s->w), down = (DWORD)((s->height - 16) / s->h), n = s->count++;
    if (s->w == s->width) {
        *x = *y = 0;
        return;
    }
    *x = (int)(n % across) * s->w;
    *y = (int)(n / across % down) * s->h;
}

static BOOL w_fill(void *c, DWORD n)
{
    Screen *s = c;
    int x, y;
    while (n--) {
        place(s, &x, &y);
        SelectObject(s->dc, s->brush[n & 1]);
        PatBlt(s->dc, x, y, s->w, s->h, PATCOPY);
    }
    return finish(s);
}

static BOOL w_blit(void *c, DWORD n)
{
    Screen *s = c;
    int x, y;
    while (n--) {
        place(s, &x, &y);
        BitBlt(s->dc, x, y, s->w, s->h, s->source, 0, 0, SRCCOPY);
    }
    return finish(s);
}

/* The whole screen up 8 lines, or a small piece from one place to another. */
static BOOL w_move(void *c, DWORD n)
{
    Screen *s = c;
    int x, y;
    while (n--) {
        place(s, &x, &y);
        if (s->w == s->width) BitBlt(s->dc, 0, 0, s->w, s->h, s->dc, 0, 8, SRCCOPY);
        else BitBlt(s->dc, x + 8, y + 8, s->w, s->h, s->dc, x, y, SRCCOPY);
    }
    return finish(s);
}

#define LINE L"The quick brown fox jumps"
#define LINE_LENGTH 25

static BOOL w_text(void *c, DWORD n)
{
    Screen *s = c;
    RECT r;
    r.left = 0;
    r.right = s->width;
    while (n--) {
        r.top = (int)(s->count++ % (DWORD)(s->height / s->h)) * s->h;
        r.bottom = r.top + s->h;
        ExtTextOutW(s->dc, 0, r.top, ETO_OPAQUE, &r, LINE, LINE_LENGTH, NULL);
    }
    return finish(s);
}

static void size(Screen *s, int w, int h)
{
    s->w = w;
    s->h = h;
    s->count = 0;
}

static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

typedef BOOL (WINAPI *FullScreen)(HWND, DWORD);

/* A window over the whole screen, with the task bar out of the way where there is one to hide. */
static BOOL open_window(Screen *s)
{
    WNDCLASSW c;
    FullScreen full = (FullScreen)find_function(L"aygshell.dll", L"SHFullScreen");
    memset(s, 0, sizeof *s);
    memset(&c, 0, sizeof c);
    c.lpfnWndProc = DefWindowProcW;
    c.hInstance = g_instance;
    c.lpszClassName = L"FrondBenchScreen";
    RegisterClassW(&c);
    s->width = GetSystemMetrics(SM_CXSCREEN);
    s->height = GetSystemMetrics(SM_CYSCREEN);
    s->window = CreateWindowExW(WS_EX_TOPMOST, c.lpszClassName, L"", WS_POPUP | WS_VISIBLE, 0, 0, s->width, s->height,
                                NULL, NULL, g_instance, NULL);
    if (!s->window) return FALSE;
    SetForegroundWindow(s->window);
    if (full) full(s->window, 0x2a);     /* hide the task bar, input button and start icon */
    MoveWindow(s->window, 0, 0, s->width, s->height, FALSE);
    UpdateWindow(s->window);
    pump();
    Sleep(300);
    pump();
    return TRUE;
}

static void close_window(Screen *s)
{
    FullScreen full = (FullScreen)find_function(L"aygshell.dll", L"SHFullScreen");
    if (full) full(s->window, 0x15);     /* show them again */
    DestroyWindow(s->window);
    pump();
}

/* A bitmap of the size of the screen with something in it, in the screen's format or 16 bits. */
static HBITMAP make_bitmap(Screen *s, BOOL section)
{
    struct { BITMAPINFOHEADER h; DWORD mask[3]; } b;
    void *bits = NULL;
    HBITMAP bitmap;
    int i;
    if (!section) {
        bitmap = CreateCompatibleBitmap(s->dc, s->width, s->height);
    } else {
        memset(&b, 0, sizeof b);
        b.h.biSize = sizeof b.h;
        b.h.biWidth = s->width;
        b.h.biHeight = -s->height;
        b.h.biPlanes = 1;
        b.h.biBitCount = 16;
        b.h.biCompression = BI_BITFIELDS;
        b.mask[0] = 0xf800;
        b.mask[1] = 0x07e0;
        b.mask[2] = 0x001f;
        bitmap = CreateDIBSection(s->dc, (BITMAPINFO *)&b, DIB_RGB_COLORS, &bits, NULL, 0);
    }
    if (!bitmap) return NULL;
    SelectObject(s->source, bitmap);
    for (i = 0; i < 16; i++) {
        RECT r;
        HBRUSH brush = CreateSolidBrush(RGB(i * 16, 255 - i * 8, 128));
        r.left = i * s->width / 16;
        r.right = (i + 1) * s->width / 16;
        r.top = 0;
        r.bottom = s->height;
        FillRect(s->source, &r, brush);
        DeleteObject(brush);
    }
    return bitmap;
}

static void both_sizes(Screen *s, const char *full, const char *small, Work work)
{
    size(s, s->width, s->height);
    test(full, 1, "pixel", (DWORD)(s->w * s->h), work, s, NULL);
    pump();
    size(s, 32, 32);
    test(small, 1, "pixel", 32 * 32, work, s, NULL);
    pump();
}

void run_screen(void)
{
    Screen s;
    HBITMAP bitmap;
    HGDIOBJ old;
    TEXTMETRICW m;
    if (g_stop) return;
    show_test("screen");
    if (!open_window(&s)) {
        skip("screen", 1, "can't open a full screen window");
        return;
    }
    s.dc = GetDC(s.window);
    s.source = CreateCompatibleDC(s.dc);
    s.brush[0] = CreateSolidBrush(RGB(0, 64, 160));
    s.brush[1] = CreateSolidBrush(RGB(240, 200, 80));
    old = SelectObject(s.dc, s.brush[0]);

    both_sizes(&s, "screen.fill.full", "screen.fill.32x32", w_fill);
    bitmap = make_bitmap(&s, FALSE);
    if (bitmap) {
        both_sizes(&s, "screen.blit.full", "screen.blit.32x32", w_blit);
        
    } else {
        skip("screen.blit.full", 1, "not enough memory");
    }
    DeleteDC(s.source);
    if (bitmap) DeleteObject(bitmap);
    s.source = CreateCompatibleDC(s.dc);
    bitmap = make_bitmap(&s, TRUE);
    if (bitmap) both_sizes(&s, "screen.blit16.full", "screen.blit16.32x32", w_blit);
    else skip("screen.blit16.full", 1, "not enough memory");
    both_sizes(&s, "screen.move.full", "screen.move.32x32", w_move);

    GetTextMetricsW(s.dc, &m);
    info_number("screen.text_height", (U64)m.tmHeight);
    size(&s, s.width, m.tmHeight);
    test("screen.text", 1, "char", LINE_LENGTH, w_text, &s, NULL);

    SelectObject(s.dc, old);
    DeleteDC(s.source);
    if (bitmap) DeleteObject(bitmap);
    DeleteObject(s.brush[0]);
    DeleteObject(s.brush[1]);
    ReleaseDC(s.window, s.dc);
    close_window(&s);
}

/* gx.dll's own structure and the C++ names it exports. */
typedef struct {
    DWORD width, height;
    long xPitch, yPitch;       /* bytes to the next pixel and the next line */
    long depth;
    DWORD format;
} GxDisplay;
typedef int (*GxOpen)(HWND, DWORD);
typedef int (*GxCall)(void);
typedef void *(*GxBegin)(void);
typedef GxDisplay (*GxProperties)(void);

/* What ExtEscape(GETRAWFRAMEBUFFER) fills in. */
#define RAW_FRAME_BUFFER 0x00020001
typedef struct {
    WORD format, depth;
    BYTE *pixels;
    int xStride, yStride, width, height;
} RawFrameBuffer;

/* The screen as runs of memory: `lines` runs of `bytes`, `pitch` apart. */
typedef struct {
    BYTE *first;
    DWORD bytes, lines, pitch;
    GxBegin begin;
    GxCall end;
} Direct;

static BYTE *direct_begin(Direct *d)
{
    /* GAPI's address is only good between begin and end. first is an offset into it. */
    BYTE *p = d->begin ? d->begin() : NULL;
    if (d->begin && !p) return NULL;
    return p + (DWORD)d->first;
}

static BOOL direct_rows(Direct *d, DWORD n, DWORD bytes, DWORD lines, void (*row)(void *, DWORD, DWORD))
{
    while (n--) {
        DWORD y;
        BYTE *p = direct_begin(d);
        if (!p) return FALSE;
        for (y = 0; y < lines; y++) row(p + y * d->pitch, bytes, 1);
        if (d->end) d->end();
    }
    return TRUE;
}

static BOOL w_write(void *c, DWORD n) { Direct *d = c; return direct_rows(d, n, d->bytes, d->lines, asm_write32); }
static BOOL w_write16(void *c, DWORD n) { Direct *d = c; return direct_rows(d, n, d->bytes, d->lines, asm_write16); }
static BOOL w_read(void *c, DWORD n) { Direct *d = c; return direct_rows(d, n, d->bytes, d->lines, asm_read32); }
static BOOL w_small(void *c, DWORD n) { return direct_rows(c, n, 64, 32, asm_write16); }

static void signed_number(long n)
{
    if (n < 0) add_text(&g_results, "-");
    add_number(&g_results, (U64)(n < 0 ? -n : n));
}

static void layout(const char *key, DWORD width, DWORD height, long xPitch, long yPitch, DWORD depth, DWORD format)
{
    info_begin(key);
    add_text(&g_results, "width=");
    add_number(&g_results, width);
    add_text(&g_results, " height=");
    add_number(&g_results, height);
    add_text(&g_results, " depth=");
    add_number(&g_results, depth);
    add_text(&g_results, " xpitch=");
    signed_number(xPitch);
    add_text(&g_results, " ypitch=");
    signed_number(yPitch);
    add_text(&g_results, " format=");
    add_hex(&g_results, format);
    line_end();
}

static void direct_tests(Direct *d, DWORD width, DWORD height, long xPitch, long yPitch, DWORD depth, const char *with)
{
    DWORD xStep = (DWORD)(xPitch < 0 ? -xPitch : xPitch), yStep = (DWORD)(yPitch < 0 ? -yPitch : yPitch);
    if (depth != 16 || !width || !height || !xStep || !yStep || xStep == yStep) {
        skip("screen.direct", 1, "not a 16 bit screen");
        return;
    }
    /* The lowest address; lines run along whichever direction has the short step. */
    if (xPitch < 0) d->first -= (width - 1) * xStep;
    if (yPitch < 0) d->first -= (height - 1) * yStep;
    if (xStep < yStep) {
        d->bytes = width * xStep;
        d->lines = height;
        d->pitch = yStep;
    } else {
        d->bytes = height * yStep;
        d->lines = width;
        d->pitch = xStep;
    }
    if ((xStep < yStep ? xStep : yStep) != 2 || d->bytes < 64 || d->lines < 32) {
        skip("screen.direct", 1, "an unusual layout");
        return;
    }
    d->bytes &= ~31UL;
    test("screen.direct.write.full", 1, "pixel", d->bytes / 2 * d->lines, w_write, d, with);
    test("screen.direct.write16.full", 1, "pixel", d->bytes / 2 * d->lines, w_write16, d, with);
    test("screen.direct.read.full", 1, "pixel", d->bytes / 2 * d->lines, w_read, d, with);
    test("screen.direct.write16.32x32", 1, "pixel", 32 * 32, w_small, d, with);
}

static BOOL try_raw(Screen *s);

/*
 * A VGA device can hand programs a QVGA buffer and copy it to the screen in GXEndDraw, so the screen's own memory is
 * tried first there.
 */
static BOOL try_gapi(Screen *s)
{
    GxOpen open = (GxOpen)find_function(L"gx.dll", L"?GXOpenDisplay@@YAHPAUHWND__@@K@Z");
    GxCall close = (GxCall)find_function(L"gx.dll", L"?GXCloseDisplay@@YAHXZ");
    GxProperties properties = (GxProperties)find_function(L"gx.dll", L"?GXGetDisplayProperties@@YA?AUGXDisplayProperties@@XZ");
    GxDisplay g;
    Direct d;
    BYTE *p;
    BOOL copied;
    memset(&d, 0, sizeof d);
    d.begin = (GxBegin)find_function(L"gx.dll", L"?GXBeginDraw@@YAPAXXZ");
    d.end = (GxCall)find_function(L"gx.dll", L"?GXEndDraw@@YAHXZ");
    if (!open || !close || !properties || !d.begin || !d.end) {
        info("screen.gapi", "not on this device");
        return FALSE;
    }
    if (!open(s->window, 1)) {                 /* GX_FULLSCREEN */
        info("screen.gapi", "didn't open");
        return FALSE;
    }
    g = properties();
    layout("screen.gapi", g.width, g.height, g.xPitch, g.yPitch, (DWORD)g.depth, g.format);
    copied = g.width * g.height != (DWORD)(GetSystemMetrics(SM_CXSCREEN) * GetSystemMetrics(SM_CYSCREEN));
    if (copied && try_raw(s)) {
        close();
        return TRUE;
    }
    p = d.begin();
    if (p) {
        d.end();
        direct_tests(&d, g.width, g.height, g.xPitch, g.yPitch, (DWORD)g.depth, copied ? "gapi-copied" : "gapi");
    }
    close();
    return p != NULL;
}

static BOOL try_raw(Screen *s)
{
    RawFrameBuffer r;
    Direct d;
    HDC dc = GetDC(NULL);
    int ok;
    memset(&r, 0, sizeof r);
    ok = ExtEscape(dc, RAW_FRAME_BUFFER, 0, NULL, sizeof r, (LPSTR)&r);
    ReleaseDC(NULL, dc);
    (void)s;
    if (ok <= 0 || !r.pixels) {
        info("screen.raw", "not on this device");
        return FALSE;
    }
    layout("screen.raw", (DWORD)r.width, (DWORD)r.height, r.xStride, r.yStride, r.depth, r.format);
    if (IsBadReadPtr(r.pixels, 64)) {
        info("screen.raw", "not open to programs");
        return FALSE;
    }
    memset(&d, 0, sizeof d);
    d.first = r.pixels;
    direct_tests(&d, (DWORD)r.width, (DWORD)r.height, r.xStride, r.yStride, r.depth, "raw");
    return TRUE;
}

void run_direct_screen(void)
{
    Screen s;
    if (g_stop) return;
    show_test("screen, direct");
    if (!open_window(&s)) {
        skip("screen.direct", 1, "can't open a full screen window");
        return;
    }
    if (!try_gapi(&s) && !try_raw(&s)) skip("screen.direct", 1, "no way to the screen's memory");
    close_window(&s);
}
