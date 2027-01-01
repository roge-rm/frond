/*
 * FrondBench for Linux handhelds with the old ARM ABI, like the Sharp Zaurus: times the processor, memory, screen,
 * storage and system calls, so a real one and an emulated one can be compared. It writes the results format described in
 * ../frondbench-ce/bench.h, with the same names where the work is the same.
 *
 * There is no C library here. The kernel is called straight, by the numbers and structures of Linux 2.4.
 */
#ifndef FRONDBENCH_LINUX_H
#define FRONDBENCH_LINUX_H

typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef unsigned long DWORD;
typedef unsigned long long U64;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define NULL ((void *)0)
#include "../frondbench-ce/cpu.h"
#include "cpu-more.h"

#define VERSION_TEXT "1.0"
#define PASSES 3
#define PATH_SIZE 256

/* linux.c. Calls return what the kernel does: a negative error number when they fail. */
#define ENOENT 2
#define EINTR 4
#define EEXIST 17
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_DIRECTORY 040000     /* these two differ between processors */
#define O_NOFOLLOW 0100000
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 0x20
#define SIGHUP 1
#define SIGINT 2
#define SIGKILL 9
#define SIGUSR1 10
#define SIGPIPE 13
#define SIGTERM 15
#define SIGCHLD 17
#define FAILED(r) ((DWORD)(r) >= (DWORD)-4095)
typedef struct { long seconds, micros; } TimeVal;
typedef struct { long type, block, blocks, free, available, files, freeFiles, id[2], nameLength, spare[6]; } StatFs;
typedef struct {
    WORD device, pad1;
    DWORD inode;
    WORD mode, links, uid, gid, rdev, pad2;
    DWORD size, blockSize, blocks, accessed, spare1, modified, spare2, changed, spare3, spare4, spare5;
} Stat;
void sys_exit(int code) __attribute__((noreturn));
long sys_fork(void);
long sys_read(int fd, void *p, DWORD n);
long sys_write(int fd, const void *p, DWORD n);
long sys_open(const char *path, int flags, int mode);
long sys_close(int fd);
long sys_unlink(const char *path);
long sys_execve(const char *path, char *const *argv, char *const *envp);
long sys_mkdir(const char *path, int mode);
long sys_rmdir(const char *path);
long sys_rewind(int fd);
long sys_getpid(void);
long sys_getppid(void);
long sys_getuid(void);
long sys_kill(int pid, int signal);
long sys_pipe(int *fds);
long sys_times(void);          /* hundredths of a second since the start */
long sys_ioctl(int fd, DWORD request, void *p);
long sys_statfs(const char *path, StatFs *s);
long sys_stat(const char *path, Stat *s);
long sys_lstat(const char *path, Stat *s);
long sys_fstat(int fd, Stat *s);
long sys_fsync(int fd);
long sys_wait(int pid, int *status);
long sys_uname(char *names);   /* six fields of 65 bytes */
long sys_getdents(int fd, void *p, DWORD n);
long sys_nanosleep(long seconds, long nanos);
long sys_ftruncate(int fd, DWORD size);
long sys_getpriority(void);    /* 20 minus the nice level */
long sys_gettimeofday(TimeVal *t);
long sys_die_with_parent(void);         /* prctl: the kernel kills this process when its parent ends */
long sys_mincore(void *p, DWORD n, BYTE *pages);
void *sys_mmap(DWORD bytes, int protection, int flags, int fd);
long sys_munmap(void *p, DWORD bytes);
long set_signal(int signal, void (*handler)(int));   /* handler 0 is the default, 1 is ignore */
long start_thread(void *stackTop, int (*code)(void *), void *context);    /* start.S */
void sleep_ms(DWORD ms);
void *big_block(DWORD bytes);  /* zeroed pages, or NULL */
int read_file(const char *path, char *to, int size);      /* a small text file; returns its length, 0 if unreadable */
void *memcpy(void *to, const void *from, unsigned int n);
void *memset(void *to, int c, unsigned int n);
extern char **g_environment;
const char *environment(const char *name);

/* util.c */
typedef struct {
    char *text;
    DWORD size, used;
} Text;
void text_begin(Text *t, char *b, DWORD size);
void add_text(Text *t, const char *s);
void add_clean(Text *t, const char *s);      /* up to the end of the line, with anything but plain ASCII as ? */
void add_number(Text *t, U64 n);
void add_hex(Text *t, DWORD n);
void add_fixed(Text *t, U64 n, int decimals); /* n is the number times 10^decimals */
int length(const char *s);
BOOL same(const char *a, const char *b);
BOOL starts(const char *s, const char *with);
const char *find(const char *s, const char *part);        /* or NULL */
void join(char *to, const char *a, const char *b);        /* into PATH_SIZE bytes */
DWORD number_at(const char *s);

/* run.c */
typedef BOOL (*Work)(void *context, DWORD loops);
extern volatile int g_stop;
extern Text g_results;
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
U64 result_of(const char *name);

/* The parts */
void run_info(void);
void run_clocks(void);
U64 run_clock_speed(const char *name);
void run_cpu(void);
void run_memory(void);
void run_system(void);
void run_screen(void);
void run_storage(void);
DWORD rtc_seconds(void);       /* 0 when the kernel doesn't show its real-time clock */
DWORD memory_safe(void);       /* bytes that can be taken without other programs running short */
extern char g_device[48];

/* storage.c */
#define MAX_VOLUMES 4
typedef struct {
    const char *point;         /* where it is mounted */
    char path[PATH_SIZE], tag[8], type[16];
} Volume;
extern Volume g_volumes[MAX_VOLUMES];
extern int g_volumeCount;
extern BOOL g_cardLost;
void find_volumes(void);
void clean_volumes(void);

/* screen.c. The banner stands in for a terminal when the program was started from its icon. */
void banner(const char *one, const char *two);
void banner_end(void);

/* main.c */
void show_test(const char *name);  /* also gives other programs a turn. Never call it while timing. */
void show_warning(const char *text);
void save_results(void);

#endif
