/*
 * FrondBench for Windows CE: times the processor, memory, screen, storage and system calls of a handheld, so a real
 * one and an emulated one can be compared.
 *
 * Results format 1, meant for every FrondBench (Windows CE, Palm OS, Linux). Plain ASCII, one record a line, fields
 * split by one space, CR LF or LF. compare.py reads it.
 *
 *   FrondBench-results 1
 *   info KEY TEXT                 TEXT runs to the end of the line
 *   test NAME VERSION CPU WORK UNIT PASSES US_LOW US_MID US_HIGH PER_SECOND NS_EACH WITH
 *   value NAME VERSION CPU LOW MID HIGH UNIT WITH
 *   skip NAME VERSION CPU REASON  REASON runs to the end of the line
 *   end finished|stopped
 *
 * CPU is the processor family: arm, sh3, mips, 68k. WORK is how many UNITs one pass did and US_* the microseconds it
 * took. WITH is what differed from the test's usual work (a smaller file, another way to the screen), or -.
 *
 * VERSION belongs to the test. Raise it whenever the work a test does changes, however little: results of different
 * versions are never compared. A new kind of record or field needs a new format number.
 */
#ifndef FRONDBENCH_H
#define FRONDBENCH_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "cpu.h"

#define VERSION_TEXT "1.2"
#define PASSES 3

typedef unsigned long long U64;

/* util.c */
typedef struct {
    char *text;
    DWORD size, used;
} Text;
void add_text(Text *t, const char *s);
void add_wide(Text *t, const WCHAR *s);
void add_number(Text *t, U64 n);
void add_hex(Text *t, DWORD n);
void add_fixed(Text *t, U64 n, int decimals); /* n is the number times 10^decimals */
FARPROC find_function(const WCHAR *dll, const WCHAR *name);
#ifdef __sh__
FARPROC with_home(FARPROC p);  /* runtime.c */
#endif
int wide_length(const WCHAR *s);
void wide_copy(WCHAR *to, const WCHAR *from, int size);
void wide_add(WCHAR *to, const WCHAR *from, int size);
BOOL wide_has(const WCHAR *s, const WCHAR *part); /* ignores ASCII case */
BOOL enough_memory(DWORD bytes);  /* without taking more than half of what is free */

/* run.c. Everything here runs on the worker thread. */
typedef BOOL (*Work)(void *context, DWORD loops);
extern volatile LONG g_stop;
extern Text g_results;
extern BOOL g_fineClock;       /* times come from QueryPerformanceCounter */
void results_begin(void);
void info_begin(const char *key);
void info(const char *key, const char *text);
void info_number(const char *key, U64 n);
void line_end(void);
/* Three passes of as many loops as fill about a fifth of a second. Returns nanoseconds a unit times 10000, 0 if skipped. */
U64 test(const char *name, int version, const char *unit, DWORD unitsPerLoop, Work work, void *context, const char *with);
/* Three passes of fixed work. prepare may be NULL and isn't timed. */
U64 test_fixed(const char *name, int version, const char *unit, DWORD units, Work prepare, Work work, void *context, const char *with);
void value(const char *name, int version, U64 low, U64 mid, U64 high, const char *unit);
void skip(const char *name, int version, const char *reason);
U64 now_us(void);
/* How long a pass should take, and how long and from when the clock speed is timed. */
#ifdef __arm__
#define TARGET_US 200000
#define CLOCK_US 100000
#define CLOCK_START() now_us()
#else
extern U64 g_targetUs;         /* 20 ticks or more, as they can be 25 ms apart */
U64 start_us(void);
#define TARGET_US g_targetUs
#define CLOCK_US g_targetUs
#define CLOCK_START() start_us()
#endif
U64 result_of(const char *name);   /* what test() returned for it */
void keep_awake(void);

void run_clocks(void);
U64 run_clock_speed(const char *name);
void run_cpu(void);
void run_memory(void);
void run_system(void);
void run_screen(void);
void run_direct_screen(void);
void run_storage(void);
void run_info(void);            /* also sets g_device */
int pong_process(void);

/* storage.c */
#define MAX_VOLUMES 6
typedef struct {
    WCHAR path[MAX_PATH];      /* "" for the root, "\Storage Card" */
    char tag[8];               /* main, flash, card, card2... */
} Volume;
extern Volume g_volumes[MAX_VOLUMES];
extern int g_volumeCount;
extern BOOL g_cardLost;
void find_volumes(void);
void clean_volumes(void);

/* main.c */
void show_test(const char *name);  /* also gives other programs, and Stop, a turn. Never call it while timing. */
void show_warning(const char *text);  /* leaves it up long enough to read */
void save_results(void);
extern WCHAR g_device[64];
extern HINSTANCE g_instance;

#endif
