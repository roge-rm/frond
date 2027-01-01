/* SPDX-License-Identifier: GPL-3.0-or-later */
/* One clipboard transfer per launch, for supported Frond handhelds only. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static const WCHAR title[] = L"Frond clipboard";
static volatile WCHAR buffer[32768] __attribute__((aligned(4)));

static DWORD transfer(DWORD operation, DWORD size)
{
    /* Without the bridge, the monitor prints an empty string and leaves r2 unchanged. */
    static const char empty[] = "";
    register DWORD r0 asm("r0") = 4;
    register const char *r1 asm("r1") = empty;
    register DWORD r2 asm("r2") = 0x46524342;
    register DWORD r3 asm("r3") = operation;
    register volatile WCHAR *r4 asm("r4") = buffer;
    register DWORD r5 asm("r5") = size;
    asm volatile("swi 0x123456" : "+r"(r0), "+r"(r2)
                 : "r"(r1), "r"(r3), "r"(r4), "r"(r5) : "memory", "cc");
    return r2 <= size ? r2 : 0;
}

static DWORD readText(HWND owner)
{
    DWORD bytes = 0, i;
    if (!OpenClipboard(owner)) return 0;
    HLOCAL data = (HLOCAL)GetClipboardData(CF_UNICODETEXT);
    if (data) {
        DWORD length = LocalSize(data) / sizeof(WCHAR);
        for (i = 0; i < length && i < sizeof(buffer) / sizeof(WCHAR); ++i) {
            buffer[i] = ((const WCHAR *)data)[i];
            if (!buffer[i]) {
                bytes = (i + 1) * sizeof(WCHAR);
                break;
            }
        }
    }
    CloseClipboard();
    return bytes;
}

static BOOL writeText(HWND owner, const volatile WCHAR *text, DWORD bytes)
{
    DWORD i;
    BOOL done = FALSE;
    if (!bytes || bytes > sizeof(buffer) || bytes % sizeof(WCHAR)) return FALSE;
    DWORD length = bytes / sizeof(WCHAR);
    if (text[length - 1]) return FALSE;
    HLOCAL data = LocalAlloc(LMEM_FIXED, bytes);
    if (!data) return FALSE;
    for (i = 0; i < length; ++i) ((WCHAR *)data)[i] = text[i];
    if (OpenClipboard(owner)) {
        done = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
        CloseClipboard();
    }
    if (!done) LocalFree(data);
    return done;
}

static BOOL sendText(HWND owner)
{
    DWORD bytes = readText(owner);
    return bytes && transfer(1, bytes) == bytes;
}

static BOOL getText(HWND owner)
{
    /* Touch the whole receive area so CE maps its pages before the host writes. */
    DWORD i;
    for (i = 0; i < sizeof(buffer) / sizeof(WCHAR); ++i) buffer[i] = 0;
    return writeText(owner, buffer, transfer(2, sizeof(buffer)));
}

static int run(HWND owner)
{
#ifdef FROND_CLIPBOARD_TEST
    static const WCHAR guest[] = L"Guest42", host[] = L"Host42";
    DWORD i;
    BOOL ok = writeText(owner, guest, sizeof(guest)) && sendText(owner);
    Sleep(2000);
    ok = ok && getText(owner) && readText(owner) == sizeof(host);
    for (i = 0; ok && i < sizeof(host) / sizeof(WCHAR); ++i) ok = buffer[i] == host[i];
    static const WCHAR passed[] = L"Passed42";
    if (ok) ok = writeText(owner, passed, sizeof(passed)) && sendText(owner);
    MessageBoxW(NULL, ok ? L"Clipboard test passed." : L"Clipboard test failed.", title, MB_OK);
#else
    int choice = MessageBoxW(NULL, L"Share clipboard text?\r\n\r\n"
                               L"Yes: Copy from this handheld to the host.\r\n"
                               L"No: Copy from the host to this handheld.\r\n"
                               L"Cancel: Leave both clipboards alone.",
                               title, MB_YESNOCANCEL | MB_DEFBUTTON3);
    if (choice != IDYES && choice != IDNO) return 0;
    BOOL ok = choice == IDYES ? sendText(owner) : getText(owner);
    MessageBoxW(NULL, ok ? L"Text copied." : L"Could not copy clipboard text.", title, MB_OK);
#endif
    return ok ? 0 : 1;
}

void WINAPI entry(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int how)
{
    (void)previous;
    (void)command;
    (void)how;
    HWND owner = CreateWindowExW(0, L"STATIC", title, WS_POPUP, 0, 0, 1, 1, NULL, NULL, instance, NULL);
    int result = 1;
    if (owner) {
        result = run(owner);
        DestroyWindow(owner);
    } else MessageBoxW(NULL, L"Could not open clipboard.", title, MB_OK);
    TerminateProcess(GetCurrentProcess(), result);
}
