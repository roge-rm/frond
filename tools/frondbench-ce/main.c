/* The window, the worker thread that runs the tests, and the results file. */
#include "bench.h"

#define FULL 101
#define QUICK 102
#define STOP 103
#define CLOSE IDCANCEL
#define SHOW_TEXT (WM_USER + 1)     /* lParam is the text */
#define FINISHED (WM_USER + 2)
#define CLASS_NAME L"FrondBench"

HINSTANCE g_instance;
WCHAR g_device[64];
static HWND g_window, g_text, g_full, g_quick, g_stopButton, g_close;
static BOOL g_running, g_storage, g_closing, g_pocket;
static WCHAR g_file[MAX_PATH];
static DWORD g_saved;            /* how much of the results is in g_file */
static WCHAR g_shown[1024];

static void append(WCHAR *to, int size, const char *s)
{
    int n = wide_length(to);
    while (*s && n + 1 < size) to[n++] = (WCHAR)*s++;
    to[n] = 0;
}

static void show(const WCHAR *text)
{
    SendMessageW(g_window, SHOW_TEXT, 0, (LPARAM)text);
}

void show_test(const char *name)
{
    static WCHAR text[96];
    wide_copy(text, L"Running\r\n", 96);
    append(text, 96, name);
    show(text);
    /* The worker is above ordinary programs in some parts, so without this a tap on Stop would wait. */
    Sleep(20);
}

void show_warning(const char *s)
{
    static WCHAR text[160];
    int i;
    text[0] = 0;
    append(text, 160, s);
    show(text);
    for (i = 0; i < 30 && !g_stop; i++) Sleep(100);
}

/* \My Documents under its real name, or the root on a device without one. */
static void documents(WCHAR *path)
{
    typedef BOOL (WINAPI *FolderPath)(HWND, LPWSTR, int, BOOL);
    FolderPath get = (FolderPath)find_function(L"coredll.dll", L"SHGetSpecialFolderPath");
    DWORD a;
    path[0] = 0;
    if (!get || !get(NULL, path, 5, FALSE) || !path[0]) wide_copy(path, L"\\My Documents", MAX_PATH);
    a = GetFileAttributesW(path);
    if (a == 0xffffffff || !(a & FILE_ATTRIBUTE_DIRECTORY)) path[0] = 0;
}

/* Adds what is new in the results to the file. */
static BOOL write_rest(HANDLE h)
{
    DWORD done = 0, more = g_results.used - g_saved;
    BOOL ok = WriteFile(h, g_results.text + g_saved, more, &done, NULL) && done == more;
    if (!CloseHandle(h) || !ok) return FALSE;
    g_saved = g_results.used;
    return TRUE;
}

/* Whether the file holds exactly what was saved last. Another card can have one of the same name. Leaves it at its end. */
static BOOL is_ours(HANDLE h)
{
    char b[512];
    DWORD at = 0, got, i;
    while (ReadFile(h, b, sizeof b, &got, NULL)) {
        if (!got) return at == g_saved;
        if (got > g_saved - at) return FALSE;
        for (i = 0; i < got; i++) if (b[i] != g_results.text[at + i]) return FALSE;
        at += got;
    }
    return FALSE;
}

/* Saves to a new file in that folder: frondbench-DEVICE-DATE.txt, with -2 and up when it's taken. */
static BOOL new_file(const WCHAR *folder)
{
    char b[96];
    Text t;
    SYSTEMTIME now;
    int i, n;
    HANDLE h;
    t.text = b;
    t.size = sizeof b;
    t.used = 0;
    add_text(&t, "\\frondbench-");
    for (i = 0; g_device[i] && i < 40; i++) {
        WCHAR c = g_device[i];
        char out[2] = {0, 0};
        if (c >= 'A' && c <= 'Z') c = (WCHAR)(c + 32);
        out[0] = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ? (char)c : '-';
        if (out[0] != '-' || b[t.used - 1] != '-') add_text(&t, out);
    }
    if (b[t.used - 1] != '-') add_text(&t, "-");
    GetLocalTime(&now);
    add_number(&t, now.wYear);
    add_text(&t, now.wMonth < 10 ? "-0" : "-");
    add_number(&t, now.wMonth);
    add_text(&t, now.wDay < 10 ? "-0" : "-");
    add_number(&t, now.wDay);
    for (n = 1; n < 100; n++) {
        char more[8];
        Text m;
        m.text = more;
        m.size = sizeof more;
        m.used = 0;
        more[0] = 0;
        if (n > 1) {
            add_text(&m, "-");
            add_number(&m, (U64)n);
        }
        wide_copy(g_file, folder, MAX_PATH);
        append(g_file, MAX_PATH, b);
        append(g_file, MAX_PATH, more);
        append(g_file, MAX_PATH, ".txt");
        h = CreateFileW(g_file, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            g_saved = 0;
            if (write_rest(h)) return TRUE;
            break;
        }
        if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    g_file[0] = 0;
    return FALSE;
}

static BOOL add_to_file(void)
{
    HANDLE h;
    if (!g_file[0]) return FALSE;
    h = CreateFileW(g_file, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (is_ours(h)) return write_rest(h);
    CloseHandle(h);
    return FALSE;
}

static void save_in_documents(void)
{
    WCHAR folder[MAX_PATH];
    documents(folder);
    new_file(folder);
}

/* Saves what there is so far, to the documents when the card is gone, full or another one. */
void save_results(void)
{
    if (!add_to_file()) save_in_documents();
}

static void first_file(void)
{
    int i;
    for (i = 0; i < g_volumeCount; i++)
        if (g_volumes[i].tag[0] == 'c' && new_file(g_volumes[i].path)) return;
    save_in_documents();
}

/* Some processors are slowed down or sped up by Windows as it goes, so the speed is measured between the parts. */
static U64 g_slowest, g_fastest;
static void check_speed(const char *name)
{
    HANDLE me = GetCurrentThread();
    int priority = GetThreadPriority(me);
    U64 khz;
    /* Windows may still be drawing after the part before. */
    SetThreadPriority(me, THREAD_PRIORITY_HIGHEST);
    khz = run_clock_speed(name);
    SetThreadPriority(me, priority);
    if (!khz) return;
    if (!g_slowest || khz < g_slowest) g_slowest = khz;
    if (khz > g_fastest) g_fastest = khz;
}

static BOOL speed_changed(void)
{
    return g_fastest > g_slowest + g_slowest / 20;
}

/* One line of the summary: units a second in millions, from nanoseconds a unit. */
static void summary_rate(Text *t, const char *label, const char *name, const char *unit)
{
    U64 ns = result_of(name);
    if (!ns) return;
    add_text(t, label);
    add_fixed(t, (U64)100000000 / ns, 1);
    add_text(t, unit);
}

#ifndef __arm__
/* Puts the figures two on a line, so where the file went still shows on a half-height screen. */
static void join_lines(char *b)
{
    char *p;
    int line = 0;
    for (p = b; *p; p++)
        if (*p == '\n' && ++line % 2 == 0 && p[1]) p[-1] = ',', *p = ' ';
}
#endif

static void summary(BOOL stopped)
{
    static char b[640];
    Text t;
    U64 ns = result_of("cpu.add");
    t.text = b;
    t.size = sizeof b;
    t.used = 0;
    add_text(&t, stopped ? "Stopped\r\n" : "Done\r\n");
    if (ns) {
        add_text(&t, "Processor about ");
        add_number(&t, (10000000 + ns / 2) / ns);
        add_text(&t, " MHz\r\n");
    }
    if (speed_changed()) add_text(&t, "The processor changed speed.\r\n");
    summary_rate(&t, "Memory read ", "mem.read32.1m", " MB/s\r\n");
    summary_rate(&t, "Memory write ", "mem.write32.1m", " MB/s\r\n");
    summary_rate(&t, "Memory copy ", "mem.copy32.1m", " MB/s\r\n");
#ifndef __arm__
    if (!result_of("mem.read32.1m")) {     /* too little memory for it */
        summary_rate(&t, "Memory read ", "mem.read32.256k", " MB/s\r\n");
        summary_rate(&t, "Memory write ", "mem.write32.256k", " MB/s\r\n");
        summary_rate(&t, "Memory copy ", "mem.copy32.256k", " MB/s\r\n");
    }
#endif
    summary_rate(&t, "Screen fill ", "screen.fill.full", " Mpixel/s\r\n");
    summary_rate(&t, "Screen blit ", "screen.blit.full", " Mpixel/s\r\n");
    summary_rate(&t, "Built-in write ", "disk.main.write.64k", " MB/s\r\n");
    summary_rate(&t, "Built-in read ", "disk.main.read.64k", " MB/s\r\n");
    summary_rate(&t, "Card write ", "disk.card.write.64k", " MB/s\r\n");
    summary_rate(&t, "Card read ", "disk.card.read.64k", " MB/s\r\n");
    if (g_cardLost) add_text(&t, "The card was taken out.\r\n");
#ifndef __arm__
    if (GetSystemMetrics(SM_CYSCREEN) < 300) join_lines(b);
#endif
    g_shown[0] = 0;
    append(g_shown, 1024, b);
    if (g_file[0]) {
        append(g_shown, 1024, "Saved to ");
        wide_add(g_shown, g_file, 1024);
    } else {
        append(g_shown, 1024, "The results couldn't be saved.");
    }
    show(g_shown);
}

/* Seconds on the real-time clock, which runs on while the device sleeps; the tick count doesn't. */
static DWORD clock_seconds(void)
{
    SYSTEMTIME t;
    ULARGE_INTEGER u;
    FILETIME f;
    GetSystemTime(&t);
    SystemTimeToFileTime(&t, &f);
    u.LowPart = f.dwLowDateTime;
    u.HighPart = f.dwHighDateTime;
    return (DWORD)(u.QuadPart / 10000000);
}

/* How long a part of the run took by each clock. They only differ if one of them loses time. */
static void part(const char *name)
{
    static DWORD ticks, seconds;
    static U64 us;
    DWORD t = GetTickCount(), s = clock_seconds();
    U64 u = now_us();
    if (name) {
        info_begin(name);
        add_text(&g_results, "ticks_ms=");
        add_number(&g_results, t - ticks);
        add_text(&g_results, " used_ms=");
        add_number(&g_results, (u - us) / 1000);
        add_text(&g_results, " clock_s=");
        add_number(&g_results, s - seconds);
        line_end();
    }
    ticks = t;
    seconds = s;
    us = u;
}

static DWORD WINAPI run(LPVOID unused)
{
    HANDLE me = GetCurrentThread();
    DWORD ticks = GetTickCount(), seconds = clock_seconds(), slept;
    (void)unused;
    g_cardLost = FALSE;
    g_slowest = g_fastest = 0;
    results_begin();
    find_volumes();
    clean_volumes();
    run_info();
    info("run", g_storage ? "full" : "quick");
    first_file();
    run_clocks();
    part(NULL);
    /* Above ordinary programs, still below every driver. */
    SetThreadPriority(me, THREAD_PRIORITY_HIGHEST);
    check_speed("cpu.clock.start");
    run_cpu();
    check_speed("cpu.clock.after_cpu");
    part("run.part.cpu");
    run_memory();
    check_speed("cpu.clock.after_memory");
    part("run.part.memory");
    SetThreadPriority(me, THREAD_PRIORITY_NORMAL);
    save_results();
    run_system();
    check_speed("cpu.clock.after_system");
    part("run.part.system");
    run_screen();
    check_speed("cpu.clock.after_screen");
    part("run.part.screen");
    save_results();
    if (g_storage) {
        run_storage();
        check_speed("cpu.clock.after_storage");
        part("run.part.storage");
    }
    run_direct_screen();
    part("run.part.direct");
    check_speed("cpu.clock.end");
    ticks = GetTickCount() - ticks;
    seconds = clock_seconds() - seconds;
    slept = seconds > ticks / 1000 ? seconds - ticks / 1000 : 0;
    info_number("run.seconds", ticks / 1000);
    if (slept > 5 && slept > ticks / 20000) info_number("run.asleep_seconds", slept);
    if (speed_changed()) info("run.speed", "the processor changed speed during the run");
    if (g_cardLost) info("run.note", "card taken out");
    add_text(&g_results, g_stop ? "end stopped" : "end finished");
    line_end();
    show(L"Saving");
    save_results();
    summary(g_stop);
    PostMessageW(g_window, FINISHED, 0, 0);
    return 0;
}

static void set_buttons(void)
{
    ShowWindow(g_full, g_running ? SW_HIDE : SW_SHOW);
    ShowWindow(g_quick, g_running ? SW_HIDE : SW_SHOW);
    ShowWindow(g_close, g_running ? SW_HIDE : SW_SHOW);
    ShowWindow(g_stopButton, g_running ? SW_SHOW : SW_HIDE);
    SetFocus(g_running ? g_stopButton : g_full);
}

static void start(BOOL storage)
{
    HANDLE t;
    DWORD id;
    if (g_running) return;
    g_stop = 0;
    g_storage = storage;
    g_running = TRUE;
    set_buttons();
    t = CreateThread(NULL, 0, run, NULL, 0, &id);
    if (t) {
        CloseHandle(t);
    } else {
        g_running = FALSE;
        set_buttons();
    }
}

/* Three buttons side by side at the bottom, the text above. The space a Pocket PC draws its input button in stays clear. */
static void place_controls(void)
{
    RECT r;
    HDC dc = GetDC(NULL);
    int unit = GetDeviceCaps(dc, LOGPIXELSY), gap = unit / 16, high = unit / 3, w, y;
    ReleaseDC(NULL, dc);
    GetClientRect(g_window, &r);
    w = (r.right - 4 * gap) / 3;
    y = r.bottom - high - gap - (g_pocket ? unit * 28 / 96 : 0);
    MoveWindow(g_text, gap, gap, r.right - 2 * gap, y - 2 * gap, TRUE);
    MoveWindow(g_full, gap, y, w, high, TRUE);
    MoveWindow(g_quick, 2 * gap + w, y, w, high, TRUE);
    MoveWindow(g_close, 3 * gap + 2 * w, y, w, high, TRUE);
    MoveWindow(g_stopButton, gap, y, w, high, TRUE);
}

static LRESULT CALLBACK window_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_SIZE:
        if (g_text) place_controls();
        return 0;
    case SHOW_TEXT:
        SetWindowTextW(g_text, (const WCHAR *)lp);
        UpdateWindow(g_text);
        return 0;
    case FINISHED:
        g_running = FALSE;
        set_buttons();
        SetForegroundWindow(w);
        if (g_closing) DestroyWindow(w);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == FULL) start(TRUE);
        else if (LOWORD(wp) == QUICK) start(FALSE);
        else if (LOWORD(wp) == STOP) g_stop = 1;
        else if (LOWORD(wp) == CLOSE) SendMessageW(w, WM_CLOSE, 0, 0);
        return 0;
    case WM_CLOSE:
        if (!g_running) DestroyWindow(w);
        g_stop = 1;
        g_closing = TRUE;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static HWND child(const WCHAR *kind, const WCHAR *text, DWORD style, int id)
{
    return CreateWindowExW(0, kind, text, WS_CHILD | style, 0, 0, 10, 10, g_window, (HMENU)id, g_instance, NULL);
}

/* Reads every page of the program, so it goes on without the card it was started from. The linker names the ends. */
extern const BYTE __image_base__[], __bss_end__[];
static void load_pages(void)
{
    const BYTE *p;
    volatile BYTE sink;
    for (p = __image_base__ + 0x1000; p < __bss_end__; p += 1024)
        if (!IsBadReadPtr(p, 1)) sink = *p;
    (void)sink;
}

#ifdef __arm__
#define dialog_key(m) IsDialogMessageW(g_window, m)
#else
/* Tab and Enter on the buttons. Windows CE 2.0's IsDialogMessage writes over the title of a window that isn't a dialog. */
static BOOL dialog_key(const MSG *m)
{
    HWND focus = GetFocus();
    if (m->message != WM_KEYDOWN || (m->wParam != VK_TAB && m->wParam != VK_RETURN)) return FALSE;
    if (m->wParam == VK_TAB) {
        if (!g_running) SetFocus(focus == g_full ? g_quick : focus == g_quick ? g_close : g_full);
    } else {
        PostMessageW(g_window, WM_COMMAND, g_running ? STOP : focus == g_quick ? QUICK : focus == g_close ? CLOSE : FULL, 0);
    }
    return TRUE;
}
#endif

static int program(const WCHAR *command, int how)
{
    WNDCLASSW c;
    WCHAR platform[64];
    RECT area;
    MSG m;
    HWND other = FindWindowW(CLASS_NAME, NULL);
    if (wide_has(command, L"-pong")) return pong_process();
    if (other) {
        SetForegroundWindow(other);
        return 0;
    }
    platform[0] = 0;
    SystemParametersInfoW(SPI_GETPLATFORMTYPE, 64, platform, 0);
    platform[63] = 0;
    g_pocket = wide_has(platform, L"PocketPC") || wide_has(platform, L"SmartPhone");
    memset(&c, 0, sizeof c);
    c.lpfnWndProc = window_proc;
    c.hInstance = g_instance;
    c.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    c.lpszClassName = CLASS_NAME;
    if (!RegisterClassW(&c)) return 1;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0)) {
        area.left = area.top = 0;
        area.right = GetSystemMetrics(SM_CXSCREEN);
        area.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    /* A Pocket PC shows the title in its own bar. */
    g_window = CreateWindowExW(0, CLASS_NAME, L"FrondBench " TEXT(VERSION_TEXT), g_pocket ? WS_POPUP : WS_CAPTION | WS_SYSMENU,
                               area.left, area.top, area.right - area.left, area.bottom - area.top, NULL, NULL, g_instance, NULL);
    if (!g_window) return 1;
    g_text = child(L"STATIC", L"Full takes 2 to 8 minutes. Quick leaves out storage.", WS_VISIBLE, 100);
    g_full = child(L"BUTTON", L"Full", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, FULL);
    g_quick = child(L"BUTTON", L"Quick", WS_VISIBLE | WS_TABSTOP, QUICK);
    g_close = child(L"BUTTON", L"Close", WS_VISIBLE | WS_TABSTOP, CLOSE);
    g_stopButton = child(L"BUTTON", L"Stop", WS_TABSTOP, STOP);
    place_controls();
    ShowWindow(g_window, how);
    UpdateWindow(g_window);
    SetFocus(g_full);
    load_pages();
    /* Files a run that was cut off left behind. */
    find_volumes();
    clean_volumes();
    if (wide_has(command, L"-full")) start(TRUE);
    else if (wide_has(command, L"-quick")) start(FALSE);
    while (GetMessageW(&m, NULL, 0, 0)) {
        if (dialog_key(&m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

/* Windows CE hands an exe's entry point WinMain's arguments, so no start-up code is needed. */
void WINAPI entry(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int how)
{
    int result;
    (void)previous;
    g_instance = instance;
    result = program(command ? command : L"", how);
    TerminateProcess(GetCurrentProcess(), (DWORD)result);
}
