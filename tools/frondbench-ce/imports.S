/*
 * The Windows functions for MIPS and SH-3, imported by name as their numbers aren't the same on every Windows CE.
 * api NAME, ARGUMENTS and the name to import when it's another one.
 */
    .section .idata, "aw"
    .long   iat_first - 0x10000, 0, 0, dll - 0x10000, iat_first - 0x10000
    .space  20
dll:
    .asciz  "coredll.dll"
    .balign 4
iat_first:

#ifdef __mips__
    .set    noreorder
.macro api name, args, import
    .section .names, "a"
    .balign 2
n_\name:
    .short  0
    .ifb    \import
    .asciz  "\name"
    .else
    .asciz  "\import"
    .endif
    .section .idata, "aw"
iat_\name:
    .long   n_\name - 0x10000
    .text
    .balign 4
    .globl  \name
\name:
    lui     $25, %hi(iat_\name)
    lw      $25, %lo(iat_\name)($25)
    nop
    jr      $25
    nop
.endm
#else
    .little
/*
 * Windows wants room for the first four arguments on the stack, below the others, and GCC leaves none. The callee may
 * write there. r1 is where GCC put the fifth argument, less 4.
 */
.macro WITH_HOME args
    sts.l   pr, @-r15
    mov     r15, r1
    add     #-(16 + 4 * \args - 16), r15
    .set    at, 4
    .rept   \args - 4
    mov.l   @(at, r1), r2
    mov.l   r2, @(at + 12, r15)
    .set    at, at + 4
    .endr
.endm

.macro RETURN args
    add     #(16 + 4 * \args - 16), r15
    lds.l   @r15+, pr
    rts
    nop
.endm

.macro api name, args, import
    .section .names, "a"
    .balign 2
n_\name:
    .short  0
    .ifb    \import
    .asciz  "\name"
    .else
    .asciz  "\import"
    .endif
    .section .idata, "aw"
iat_\name:
    .long   n_\name - 0x10000
    .text
    .balign 4
    .globl  \name
\name:
    .if     \args > 4
    WITH_HOME \args
    .else
    WITH_HOME 4
    .endif
    mov.l   8f, r0
    mov.l   @r0, r0
    jsr     @r0
    nop
    .if     \args > 4
    RETURN  \args
    .else
    RETURN  4
    .endif
    .balign 4
8:  .long   iat_\name
.endm

/* The same for functions looked up at run time, up to six arguments. with_home in runtime.c fills in the table. */
    .text
    .balign 4
    .globl  home_calls
home_calls:
    .set    index, 0
    .rept   32
    mov     #index, r0
    bra     1f
    nop
    .set    index, index + 4
    .endr
1:  WITH_HOME 6
    mov.l   8f, r1
    mov.l   @(r0, r1), r0
    jsr     @r0
    nop
    RETURN  6
    .balign 4
8:  .long   home_targets
#endif

    api     GetTickCount, 0
    api     QueryPerformanceCounter, 1
    api     QueryPerformanceFrequency, 1
    api     LoadLibraryW, 1
    api     GetProcAddressW, 2
    api     CreateFileW, 7
    api     WriteFile, 5
    api     ReadFile, 5
    api     FlushFileBuffers, 1
    api     CloseHandle, 1
    api     GetFileAttributesW, 1
    api     DeleteFileW, 1
    api     CreateDirectoryW, 2
    api     RemoveDirectoryW, 1
    api     FindFirstFileW, 2
    api     FindNextFileW, 2
    api     FindClose, 1
    api     GetDiskFreeSpaceExW, 4
    api     VirtualAlloc, 4
    api     VirtualFree, 3
    api     GlobalMemoryStatus, 1
    api     IsBadReadPtr, 2
    api     IsBadWritePtr, 2
    api     GetLastError, 0
    api     GetLocalTime, 1
    api     GetSystemTime, 1
    api     SystemTimeToFileTime, 2
    api     SetThreadPriority, 2
    api     GetThreadPriority, 1
    api     CreateThread, 6
    api     CreateEventW, 4
    api     EventModify, 2
    api     WaitForSingleObject, 2
    api     InitializeCriticalSection, 1
    api     EnterCriticalSection, 1
    api     LeaveCriticalSection, 1
    api     DeleteCriticalSection, 1
    api     InterlockedIncrement, 1
    api     LocalAlloc, 2
    api     LocalFree, 1
    api     Sleep, 1
    api     CreateProcessW, 10
    api     GetModuleFileNameW, 3
    api     TerminateProcess, 2
    api     GetSystemInfo, 1
    api     GetVersionExW, 1, GetVersionEx
    api     SystemParametersInfoW, 4
    api     RegOpenKeyExW, 5
    api     RegQueryValueExW, 6
    api     RegCloseKey, 1
    api     GetDC, 1
    api     ReleaseDC, 2
    api     GetDeviceCaps, 2
    api     GetSystemMetrics, 1
    api     CreateCompatibleDC, 1
    api     DeleteDC, 1
    api     CreateCompatibleBitmap, 3
    api     CreateDIBSection, 6
    api     CreateSolidBrush, 1
    api     SelectObject, 2
    api     DeleteObject, 1
    api     PatBlt, 6
    api     BitBlt, 9
    api     FillRect, 3
    api     ExtTextOutW, 8
    api     GetTextMetricsW, 2
    api     GetPixel, 3
    api     PeekMessageW, 5
    api     GetMessageW, 4
    api     TranslateMessage, 1
    api     DispatchMessageW, 1
    api     PostMessageW, 4
    api     SendMessageW, 4
    api     PostQuitMessage, 1
    api     GetFocus, 0
    api     DefWindowProcW, 4
    api     RegisterClassW, 1
    api     CreateWindowExW, 12
    api     DestroyWindow, 1
    api     ShowWindow, 2
    api     UpdateWindow, 1
    api     MoveWindow, 6
    api     SetForegroundWindow, 1
    api     GetForegroundWindow, 0
    api     SetWindowTextW, 2
    api     SetFocus, 1
    api     GetClientRect, 2
    api     FindWindowW, 2
    api     GetStockObject, 1

    .section .idata, "aw"
    .long   0
