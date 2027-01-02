/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * FrondJobs: runs programs in an emulated Windows CE for Frond's job-launch. Needs Frond with --guest-channel.
 *
 * Open it once. It copies itself to \Windows\StartUp, so Windows starts it again after a reset or when the saved
 * session is opened, and the copy waits without a window. Opening a newer one replaces it, and deleting the copy and
 * resetting removes it.
 *
 * It sleeps between questions to Frond, which says how long. While a program runs it waits for that program or for the
 * time Frond gave, whichever is first. It only ever ends the program it started.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "frond_channel.h"

#define ENDED_CODE 0x46524b4c  /* given to a program it ends, to tell that from one that ended by itself */
#define END_WAIT 5000          /* ms for that to work */
#define CARD_WAIT 5000         /* ms from this program's start for Windows to get the card ready. Frond waits 10 s for a helper */

FARPROC find_function(const WCHAR *dll, const WCHAR *name);

static const WCHAR title[] = L"FrondJobs", quit_name[] = L"FrondJobsQuit";
static const WCHAR start_up[] = L"\\Windows\\StartUp\\FrondJobs.exe", card[] = L"\\Storage Card\\";

typedef BOOL (WINAPI *ExitCodeCall)(HANDLE, LPDWORD);
typedef BOOL (WINAPI *CopyCall)(LPCWSTR, LPCWSTR, BOOL);
typedef int (WINAPI *MessageCall)(HWND, LPCWSTR, LPCWSTR, UINT);
typedef int (WINAPI *IndexCall)(DWORD);
typedef void (WINAPI *AwakeCall)(void);

static ExitCodeCall exit_code;
static IndexCall process_index;
static AwakeCall stay_awake;
static DWORD started;  /* GetTickCount when it began to wait for jobs */
static char bytes[1032];
static WCHAR program[sizeof card / 2 + 260], arguments[1024];

static FARPROC find(const WCHAR *name) { return find_function(L"coredll.dll", name); }

static void message(const WCHAR *text)
{
    MessageCall show = (MessageCall)find(L"MessageBoxW");
    if (show) show(NULL, text, title, MB_OK | MB_SETFOREGROUND);
}

static BOOL same(const WCHAR *a, const WCHAR *b)
{
    for (; *a && *b; a++, b++) {
        WCHAR x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y) return FALSE;
    }
    return *a == *b;
}

static BOOL on_card(const WCHAR *path)
{
    WCHAR start[sizeof card / 2];
    int i;
    for (i = 0; i < (int)(sizeof card / 2) - 1 && path[i]; i++) start[i] = path[i];
    start[i] = 0;
    return same(start, card);
}

/* A field of a job as UTF-16. Frond only sends whole characters up to U+FFFF. */
static BOOL job_text(unsigned job, unsigned field, WCHAR *to, int size)
{
    unsigned at = 0, i;
    const unsigned char *from = (const unsigned char *)bytes;
    int used = 0;
    do {
        frond_result r = frond_call(FROND_JOB_TEXT, job, field, at, 0);
        if (r.status != FROND_OK || at + 8 > sizeof bytes) return FALSE;
        for (i = 0; i < 8; i++) bytes[at + i] = (char)((i < 4 ? r.low : r.high) >> (i & 3) * 8);
        at += 8;
    } while (bytes[at - 1]);
    while (*from) {
        unsigned c = *from++;
        if (c >= 0xe0) {
            c = (c & 15) << 12 | (from[0] & 63) << 6 | (from[1] & 63);
            from += 2;
        } else if (c >= 0xc0) c = (c & 31) << 6 | (*from++ & 63);
        if (used >= size - 1) return FALSE;
        to[used++] = (WCHAR)c;
    }
    to[used] = 0;
    return TRUE;
}

/* Returns before the program's first instruction, as this thread is ahead of it. Starting it suspended doesn't work:
   Windows CE 2.0 loses a resume that comes before the program is loaded. */
static BOOL create(const WCHAR *name, PROCESS_INFORMATION *process)
{
    return CreateProcessW(name, arguments[0] ? arguments : NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL,
                          process);
}

static void run(unsigned job)
{
    PROCESS_INFORMATION process;
    DWORD code = 0, outcome = FROND_JOB_EXITED;
    frond_result r;
    const int prefix = sizeof card / 2 - 1;
    int i;
    /* The card's folder goes in front for a name without one. */
    for (i = 0; i < prefix; i++) program[i] = card[i];
    if (!job_text(job, FROND_JOB_PROGRAM, program + prefix, sizeof program / 2 - prefix) ||
        !job_text(job, FROND_JOB_ARGUMENTS, arguments, sizeof arguments / 2)) {
        frond_call(FROND_JOB_DONE, job, FROND_JOB_NOT_STARTED, ERROR_INVALID_PARAMETER, 0);
        return;
    }
    while (!create(program + prefix, &process)) {
        code = GetLastError();
        if (program[prefix] != '\\' && create(program, &process)) break;
        /* After a reset this starts before the files on the card can be opened. */
        if ((program[prefix] != '\\' || on_card(program + prefix)) && GetTickCount() - started < CARD_WAIT) {
            Sleep(100);
            continue;
        }
        frond_call(FROND_JOB_DONE, job, FROND_JOB_NOT_STARTED, code, 0);
        return;
    }
    code = 0;
    r = frond_call(FROND_JOB_STARTED, job, process.dwProcessId,
                   process_index ? (unsigned)process_index(process.dwProcessId) : 0xffffffffu, 0);
    for (;;) {
        if (r.status == FROND_OK && r.low == FROND_JOB_END) {
            TerminateProcess(process.hProcess, ENDED_CODE);
            if (WaitForSingleObject(process.hProcess, END_WAIT) != WAIT_OBJECT_0) outcome = FROND_JOB_STILL_RUNNING;
            else if (exit_code(process.hProcess, &code) && code == ENDED_CODE) outcome = FROND_JOB_ENDED;
            break;
        }
        if (WaitForSingleObject(process.hProcess, r.status == FROND_OK ? r.high : 1000) == WAIT_OBJECT_0) {
            exit_code(process.hProcess, &code);
            break;
        }
        if (stay_awake) stay_awake();
        r = frond_call(FROND_JOB_POLL, job, 0, 0, 0);
    }
    frond_call(FROND_JOB_DONE, job, outcome, code, 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

static void serve(HANDLE quit)
{
    started = GetTickCount();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);  /* ahead of a program that never waits */
    if (frond_call(FROND_JOB_HELLO, FROND_HELPER_VERSION, 0, 0, 0).status != FROND_OK) {
        message(L"This Frond needs another version of FrondJobs.");
        return;
    }
    for (;;) {
        frond_result r = frond_call(FROND_JOB_NEXT, 0, 0, 0, 0);
        if (r.status == FROND_OK && r.low) {
            run(r.low);
            continue;
        }
        if (stay_awake) stay_awake();
        if (WaitForSingleObject(quit, r.status == FROND_OK ? r.high : 1000) == WAIT_OBJECT_0) return;
    }
}

static void begin(void)
{
    WCHAR own[MAX_PATH + 1];
    CopyCall copy = (CopyCall)find(L"CopyFileW");
    PROCESS_INFORMATION process;
    HANDLE quit;
    BOOL running, copied;
    int tries;
    exit_code = (ExitCodeCall)find(L"GetExitCodeProcess");
    process_index = (IndexCall)find(L"GetProcessIndexFromID");
    stay_awake = (AwakeCall)find(L"SystemIdleTimerReset");
    if (!copy || !exit_code || !GetModuleFileNameW(NULL, own, MAX_PATH)) {
        message(L"This Windows CE is missing something FrondJobs needs.");
        return;
    }
    own[MAX_PATH] = 0;
    if (!frond_version()) {
        /* Quiet when Windows starts it, as a session may be opened without the channel. */
        if (!same(own, start_up)) message(L"Start Frond with --guest-channel first.");
        return;
    }
    quit = CreateEventW(NULL, FALSE, FALSE, quit_name);
    running = quit && GetLastError() == ERROR_ALREADY_EXISTS;
    if (!quit) return;
    if (same(own, start_up)) {
        if (!running) serve(quit);
        CloseHandle(quit);
        return;
    }
    if (running) SetEvent(quit);
    for (tries = 0; !(copied = copy(own, start_up, FALSE)) && tries < 20; tries++) Sleep(250);
    CloseHandle(quit);
    if (!copied) message(running ? L"FrondJobs is busy with a job." : L"Can't copy FrondJobs to \\Windows\\StartUp.");
    else if (!CreateProcessW(start_up, NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &process)) message(L"FrondJobs didn't start.");
    else {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        message(L"FrondJobs is waiting for jobs, and starts with Windows from now on.");
    }
}

void WINAPI entry(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    (void)instance;
    (void)previous;
    (void)command;
    (void)show;
    begin();
    TerminateProcess(GetCurrentProcess(), 0);
}
