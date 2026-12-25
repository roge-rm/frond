/* What the device is. Nothing here names its owner or its serial number. */
#include "bench.h"

typedef BOOL (WINAPI *IoControl)(DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD);
#define PROCESSOR_INFORMATION 0x01010064      /* a query; Windows CE 4.1 and later */
typedef struct {
    WORD version;
    WCHAR core[40];
    WORD coreRevision;
    WCHAR name[40];
    WORD revision;
    WCHAR catalogue[100];
    WCHAR vendor[100];
    DWORD instructions, clock;
} ProcessorDetails;

typedef struct {
    BYTE ac, flag, percent, spare;
    DWORD life, fullLife;
    BYTE spare2, backupFlag, backupPercent, spare3;
    DWORD backupLife, backupFullLife;
} PowerStatus;
typedef BOOL (WINAPI *GetPower)(PowerStatus *, BOOL);

typedef struct {
    DWORD size, usage, id, heap, module, threads, parent;
    LONG priority;
    DWORD flags;
    WCHAR exe[MAX_PATH];
    DWORD base, key;
} ProcessEntry;
typedef HANDLE (WINAPI *Snapshot)(DWORD, DWORD);
typedef BOOL (WINAPI *EachProcess)(HANDLE, ProcessEntry *);
typedef BOOL (WINAPI *CloseSnapshot)(HANDLE);

static void info_wide(const char *key, const WCHAR *text)
{
    if (!text[0]) return;
    info_begin(key);
    add_wide(&g_results, text);
    line_end();
}

static void info_processor(void)
{
    SYSTEM_INFO s;
    IoControl control = (IoControl)find_function(L"coredll.dll", L"KernelIoControl");
    ProcessorDetails p;
    DWORD got = 0;
    memset(&s, 0, sizeof s);
    GetSystemInfo(&s);
    info("cpu.family", CPU_FAMILY);
    info_number("cpu.architecture", s.wProcessorArchitecture);
    info_number("cpu.type", s.dwProcessorType);
    info_begin("cpu.level");
    add_hex(&g_results, s.wProcessorLevel);
    line_end();
    info_begin("cpu.revision");
    add_hex(&g_results, s.wProcessorRevision);
    line_end();
    info_number("page.size", s.dwPageSize);
    memset(&p, 0, sizeof p);
    if (control && control(PROCESSOR_INFORMATION, NULL, 0, &p, sizeof p, &got)) {
        p.core[39] = p.name[39] = p.catalogue[99] = p.vendor[99] = 0;
        info_wide("cpu.core", p.core);
        info_wide("cpu.name", p.name);
        info_wide("cpu.catalogue", p.catalogue);
        info_wide("cpu.vendor", p.vendor);
        info_number("cpu.core_revision", p.coreRevision);
        info_number("cpu.name_revision", p.revision);
        info_begin("cpu.instructions");
        add_hex(&g_results, p.instructions);
        line_end();
        info_number("cpu.clock_from_os", p.clock);
    } else {
        info("cpu.clock_from_os", "not given");
    }
}

/* The programs running, as any of them can get in the way of a test. */
static void info_running(void)
{
    Snapshot snapshot = (Snapshot)find_function(L"toolhelp.dll", L"CreateToolhelp32Snapshot");
    EachProcess first = (EachProcess)find_function(L"toolhelp.dll", L"Process32First");
    EachProcess next = (EachProcess)find_function(L"toolhelp.dll", L"Process32Next");
    CloseSnapshot close = (CloseSnapshot)find_function(L"toolhelp.dll", L"CloseToolhelp32Snapshot");
    ProcessEntry e;
    HANDLE h;
    BOOL ok;
    if (!snapshot || !first || !next || !close) return;
    h = snapshot(0x40000002, 0);     /* processes, without their heaps */
    if (h == INVALID_HANDLE_VALUE) return;
    info_begin("running");
    memset(&e, 0, sizeof e);
    e.size = sizeof e;
    for (ok = first(h, &e); ok; ok = next(h, &e)) {
        e.exe[MAX_PATH - 1] = 0;
        add_wide(&g_results, e.exe);
        add_text(&g_results, " ");
    }
    line_end();
    close(h);
}

/* Microsoft's update level, which Windows Mobile 5 and later keep in the registry. */
static void info_aku(void)
{
    WCHAR text[32];
    DWORD size = sizeof text - sizeof text[0], type = 0;
    HKEY key;
    memset(text, 0, sizeof text);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"System\\Versions", 0, 0, &key) != ERROR_SUCCESS) return;
    if (RegQueryValueExW(key, L"Aku", NULL, &type, (LPBYTE)text, &size) == ERROR_SUCCESS && type == REG_SZ)
        info_wide("os.aku", text);
    RegCloseKey(key);
}

void run_info(void)
{
    OSVERSIONINFOW v;
    MEMORYSTATUS m;
    PowerStatus power;
    SYSTEMTIME t;
    WCHAR platform[64];
    GetPower getPower = (GetPower)find_function(L"coredll.dll", L"GetSystemPowerStatusEx");
    HDC dc;
    info("program", "FrondBench CE " VERSION_TEXT);
    info("built", "gcc " __VERSION__ " -O2");
    info("system", "Windows CE");
    g_device[0] = platform[0] = 0;
    SystemParametersInfoW(SPI_GETOEMINFO, 64, g_device, 0);
    g_device[63] = 0;
    info_wide("device", g_device);
    SystemParametersInfoW(SPI_GETPLATFORMTYPE, 64, platform, 0);
    platform[63] = 0;
    info_wide("platform", platform);
    memset(&v, 0, sizeof v);
    v.dwOSVersionInfoSize = sizeof v;
    GetVersionExW(&v);
    info_begin("os");
    add_number(&g_results, v.dwMajorVersion);
    add_text(&g_results, ".");
    add_number(&g_results, v.dwMinorVersion);
    add_text(&g_results, " build ");
    add_number(&g_results, v.dwBuildNumber);
    line_end();
    v.szCSDVersion[127] = 0;
    info_wide("os.update", v.szCSDVersion);
    info_aku();
    GetLocalTime(&t);
    info_begin("date");
    add_number(&g_results, t.wYear);
    add_text(&g_results, t.wMonth < 10 ? "-0" : "-");
    add_number(&g_results, t.wMonth);
    add_text(&g_results, t.wDay < 10 ? "-0" : "-");
    add_number(&g_results, t.wDay);
    line_end();
    info_processor();
    dc = GetDC(NULL);
    info_begin("screen");
    add_text(&g_results, "width=");
    add_number(&g_results, (U64)GetSystemMetrics(SM_CXSCREEN));
    add_text(&g_results, " height=");
    add_number(&g_results, (U64)GetSystemMetrics(SM_CYSCREEN));
    add_text(&g_results, " depth=");
    add_number(&g_results, (U64)(GetDeviceCaps(dc, BITSPIXEL) * GetDeviceCaps(dc, PLANES)));
    add_text(&g_results, " dpi=");
    add_number(&g_results, (U64)GetDeviceCaps(dc, LOGPIXELSY));
    line_end();
    ReleaseDC(NULL, dc);
    m.dwLength = sizeof m;
    GlobalMemoryStatus(&m);
    info_begin("ram");
    add_text(&g_results, "total=");
    add_number(&g_results, m.dwTotalPhys >> 10);
    add_text(&g_results, "K free=");
    add_number(&g_results, m.dwAvailPhys >> 10);
    add_text(&g_results, "K");
    line_end();
    memset(&power, 0, sizeof power);
    if (getPower && getPower(&power, TRUE)) {
        info_begin("power");
        add_text(&g_results, power.ac == 1 ? "ac" : power.ac == 0 ? "battery" : "unknown");
        if (power.percent <= 100) {
            add_text(&g_results, " ");
            add_number(&g_results, power.percent);
            add_text(&g_results, "%");
        }
        line_end();
    }
    info_running();
}
