/* What Windows itself costs: calls, switches, sleeps and pages. */
#include "bench.h"

#define PAGES 256
#define PAGE 4096              /* one touch each 4 KB, whatever the real page size */
#ifndef MEM_AUTO_COMMIT
#define MEM_AUTO_COMMIT 0x00200000
#endif

static volatile DWORD v_result;

static BOOL w_tick(void *c, DWORD n)
{
    (void)c;
    while (n--) v_result = GetTickCount();
    return TRUE;
}

static BOOL w_kernel(void *c, DWORD n)
{
    HANDLE me = GetCurrentThread();
    (void)c;
    while (n--) v_result = (DWORD)GetThreadPriority(me);
    return TRUE;
}

static BOOL w_gwes(void *c, DWORD n)
{
    (void)c;
    while (n--) v_result = (DWORD)GetForegroundWindow();
    return TRUE;
}

static BOOL w_files(void *c, DWORD n)
{
    (void)c;
    while (n--) v_result = GetFileAttributesW(L"\\Windows");
    return TRUE;
}

static BOOL w_section(void *c, DWORD n)
{
    CRITICAL_SECTION *s = c;
    while (n--) {
        EnterCriticalSection(s);
        LeaveCriticalSection(s);
    }
    return TRUE;
}

static BOOL w_interlocked(void *c, DWORD n)
{
    LONG v = 0;
    (void)c;
    while (n--) InterlockedIncrement(&v);
    return TRUE;
}

static BOOL w_heap(void *c, DWORD n)
{
    (void)c;
    while (n--) {
        HLOCAL p = LocalAlloc(LMEM_FIXED, 64);
        if (!p) return FALSE;
        LocalFree(p);
    }
    return TRUE;
}

static BOOL w_sleep(void *c, DWORD n)
{
    (void)c;
    while (n-- && !g_stop) Sleep(1);
    return TRUE;
}

static BOOL w_commit(void *c, DWORD n)
{
    (void)c;
    while (n--) {
        DWORD i;
        BYTE *p = VirtualAlloc(NULL, PAGES * PAGE, MEM_RESERVE, PAGE_NOACCESS);
        if (!p) return FALSE;
        for (i = 0; i < PAGES; i++) {
            BYTE *q = VirtualAlloc(p + i * PAGE, PAGE, MEM_COMMIT, PAGE_READWRITE);
            if (!q) break;
            *(volatile BYTE *)q = 1;
        }
        VirtualFree(p, PAGES * PAGE, MEM_DECOMMIT);
        VirtualFree(p, 0, MEM_RELEASE);
        if (i < PAGES) return FALSE;
    }
    return TRUE;
}

/* Pages the kernel commits when they are first touched. */
static BOOL w_fault(void *c, DWORD n)
{
    (void)c;
    while (n--) {
        DWORD i;
        BYTE *p = VirtualAlloc(NULL, PAGES * PAGE, MEM_RESERVE | MEM_AUTO_COMMIT, PAGE_READWRITE);
        if (!p) return FALSE;
        for (i = 0; i < PAGES; i++) *(volatile BYTE *)(p + i * PAGE) = 1;
        VirtualFree(p, PAGES * PAGE, MEM_DECOMMIT);
        VirtualFree(p, 0, MEM_RELEASE);
    }
    return TRUE;
}

/* Whether a touch of such a page works here. The check itself can't fault this program. */
static BOOL auto_commit_works(void)
{
    BYTE *p = VirtualAlloc(NULL, 65536, MEM_RESERVE | MEM_AUTO_COMMIT, PAGE_READWRITE);
    BOOL ok;
    if (!p) return FALSE;
    ok = !IsBadWritePtr(p, 1) && !IsBadWritePtr(p + 32768, 1);
    VirtualFree(p, 65536, MEM_DECOMMIT);
    VirtualFree(p, 0, MEM_RELEASE);
    return ok;
}

typedef struct {
    HANDLE ping, pong;
    volatile LONG quit;
} Pair;

static BOOL w_pair(void *c, DWORD n)
{
    Pair *p = c;
    while (n--) {
        SetEvent(p->ping);
        if (WaitForSingleObject(p->pong, 3000) != WAIT_OBJECT_0) return FALSE;
    }
    return TRUE;
}

static DWORD WINAPI pong_thread(LPVOID c)
{
    Pair *p = c;
    for (;;) {
        WaitForSingleObject(p->ping, INFINITE);
        if (p->quit) return 0;
        SetEvent(p->pong);
    }
}

static void thread_switch(void)
{
    Pair p;
    HANDLE t = NULL;
    DWORD id;
    p.quit = 0;
    p.ping = CreateEventW(NULL, FALSE, FALSE, NULL);
    p.pong = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (p.ping && p.pong) t = CreateThread(NULL, 0, pong_thread, &p, 0, &id);
    if (t) {
        test("sys.switch.thread", 1, "switch", 2, w_pair, &p, NULL);
        p.quit = 1;
        SetEvent(p.ping);
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
    } else {
        skip("sys.switch.thread", 1, "can't start a thread");
    }
    if (p.ping) CloseHandle(p.ping);
    if (p.pong) CloseHandle(p.pong);
}

#define PING L"FrondBenchPing"
#define PONG L"FrondBenchPong"

/* FrondBench started again with -pong: answers the first one and quits when it goes quiet. */
int pong_process(void)
{
    HANDLE ping = CreateEventW(NULL, FALSE, FALSE, PING), pong = CreateEventW(NULL, FALSE, FALSE, PONG);
    if (!ping || !pong) return 1;
    while (WaitForSingleObject(ping, 2000) == WAIT_OBJECT_0) SetEvent(pong);
    return 0;
}

static void process_switch(void)
{
    Pair p;
    PROCESS_INFORMATION child;
    WCHAR exe[MAX_PATH];
    if (g_stop) return;
    p.ping = CreateEventW(NULL, FALSE, FALSE, PING);
    p.pong = CreateEventW(NULL, FALSE, FALSE, PONG);
    memset(&child, 0, sizeof child);
    if (p.ping && p.pong && GetModuleFileNameW(NULL, exe, MAX_PATH) &&
        CreateProcessW(exe, L"-pong", NULL, NULL, FALSE, 0, NULL, NULL, NULL, &child)) {
        /* The first answer comes once it has loaded. */
        SetEvent(p.ping);
        if (WaitForSingleObject(p.pong, 5000) == WAIT_OBJECT_0)
            test("sys.switch.process", 1, "switch", 2, w_pair, &p, NULL);
        else
            skip("sys.switch.process", 1, "the second program didn't answer");
        WaitForSingleObject(child.hProcess, 6000);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    } else {
        skip("sys.switch.process", 1, "can't start a second program");
    }
    if (p.ping) CloseHandle(p.ping);
    if (p.pong) CloseHandle(p.pong);
}

void run_system(void)
{
    CRITICAL_SECTION s;
    test("sys.call.tick", 1, "call", 1, w_tick, NULL, NULL);
    test("sys.call.kernel", 1, "call", 1, w_kernel, NULL, NULL);
    test("sys.call.gwes", 1, "call", 1, w_gwes, NULL, NULL);
    test("sys.call.files", 1, "call", 1, w_files, NULL, NULL);
    InitializeCriticalSection(&s);
    test("sys.section", 1, "call", 1, w_section, &s, NULL);
    DeleteCriticalSection(&s);
    test("sys.interlocked", 1, "call", 1, w_interlocked, NULL, NULL);
    test("sys.heap.64", 1, "call", 1, w_heap, NULL, NULL);
    thread_switch();
    process_switch();
    test("sys.sleep1", 1, "call", 1, w_sleep, NULL, NULL);
    /* A touch of a page on demand that Windows has no memory for would end the program. */
    if (!enough_memory(PAGES * PAGE)) {
        skip("sys.page.commit", 1, "not enough free memory");
        skip("sys.page.fault", 1, "not enough free memory");
        return;
    }
    test("sys.page.commit", 1, "page", PAGES, w_commit, NULL, NULL);
    if (auto_commit_works()) test("sys.page.fault", 1, "page", PAGES, w_fault, NULL, NULL);
    else skip("sys.page.fault", 1, "no pages on demand for programs");
}
