/* System calls the way Linux 2.4 took them on ARM: the number is in the instruction, 0x900000 up. */
#include "bench.h"

char **g_environment;

#define CALL(nr, a, b, c, d) __extension__ ({ \
    register long r0 __asm__("r0") = (long)(a); \
    register long r1 __asm__("r1") = (long)(b); \
    register long r2 __asm__("r2") = (long)(c); \
    register long r3 __asm__("r3") = (long)(d); \
    __asm__ volatile("swi %[n]" : "+r"(r0) : [n] "i"(0x900000 + (nr)), "r"(r1), "r"(r2), "r"(r3) : "memory", "cc", "lr"); \
    r0; })

void sys_exit(int code) { for (;;) CALL(1, code, 0, 0, 0); }
long sys_fork(void) { return CALL(2, 0, 0, 0, 0); }
long sys_read(int fd, void *p, DWORD n) { return CALL(3, fd, p, n, 0); }
long sys_write(int fd, const void *p, DWORD n) { return CALL(4, fd, p, n, 0); }
long sys_open(const char *path, int flags, int mode) { return CALL(5, path, flags, mode, 0); }
long sys_close(int fd) { return CALL(6, fd, 0, 0, 0); }
long sys_unlink(const char *path) { return CALL(10, path, 0, 0, 0); }
long sys_execve(const char *path, char *const *argv, char *const *envp) { return CALL(11, path, argv, envp, 0); }
long sys_rewind(int fd) { return CALL(19, fd, 0, 0, 0); }
long sys_getpid(void) { return CALL(20, 0, 0, 0, 0); }
long sys_getppid(void) { return CALL(64, 0, 0, 0, 0); }
long sys_getuid(void) { return CALL(24, 0, 0, 0, 0); }
long sys_kill(int pid, int signal) { return CALL(37, pid, signal, 0, 0); }
long sys_mkdir(const char *path, int mode) { return CALL(39, path, mode, 0, 0); }
long sys_rmdir(const char *path) { return CALL(40, path, 0, 0, 0); }
long sys_pipe(int *fds) { return CALL(42, fds, 0, 0, 0); }
long sys_ioctl(int fd, DWORD request, void *p) { return CALL(54, fd, request, p, 0); }
long sys_gettimeofday(TimeVal *t) { return CALL(78, t, 0, 0, 0); }
long sys_munmap(void *p, DWORD bytes) { return CALL(91, p, bytes, 0, 0); }
long sys_ftruncate(int fd, DWORD size) { return CALL(93, fd, size, 0, 0); }
long sys_getpriority(void) { return CALL(96, 0, 0, 0, 0); }
long sys_statfs(const char *path, StatFs *s) { return CALL(99, path, s, 0, 0); }
long sys_stat(const char *path, Stat *s) { return CALL(106, path, s, 0, 0); }
long sys_lstat(const char *path, Stat *s) { return CALL(107, path, s, 0, 0); }
long sys_wait(int pid, int *status) { return CALL(114, pid, status, 0, 0); }
long sys_fstat(int fd, Stat *s) { return CALL(108, fd, s, 0, 0); }
long sys_fsync(int fd) { return CALL(118, fd, 0, 0, 0); }
long sys_uname(char *names) { return CALL(122, names, 0, 0, 0); }
long sys_getdents(int fd, void *p, DWORD n) { return CALL(141, fd, p, n, 0); }
long sys_die_with_parent(void) { return CALL(172, 1, SIGKILL, 0, 0); }
long sys_mincore(void *p, DWORD n, BYTE *pages) { return CALL(219, p, n, pages, 0); }

long sys_times(void)
{
    long used[4];
    return CALL(43, used, 0, 0, 0);
}

long sys_nanosleep(long seconds, long nanos)
{
    long t[2];
    t[0] = seconds;
    t[1] = nanos;
    return CALL(162, t, 0, 0, 0);
}

/* The old call, with its six values in memory. */
void *sys_mmap(DWORD bytes, int protection, int flags, int fd)
{
    long a[6];
    a[0] = 0;
    a[1] = (long)bytes;
    a[2] = protection;
    a[3] = flags;
    a[4] = fd;
    a[5] = 0;
    return (void *)CALL(90, a, 0, 0, 0);
}

void signal_return(void);

long set_signal(int signal, void (*handler)(int))
{
    struct {
        void (*handler)(int);
        DWORD flags;
        void (*restorer)(void);
        DWORD mask[2];
    } a;
    a.handler = handler;
    a.flags = 0x04000000;            /* SA_RESTORER */
    a.restorer = signal_return;
    a.mask[0] = a.mask[1] = 0;
    return CALL(174, signal, &a, 0, 8);
}

void sleep_ms(DWORD ms)
{
    sys_nanosleep((long)(ms / 1000), (long)(ms % 1000) * 1000000);
}

void *big_block(DWORD bytes)
{
    void *p = sys_mmap(bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1);
    return FAILED(p) ? NULL : p;
}

int read_file(const char *path, char *to, int size)
{
    int fd = (int)sys_open(path, O_RDONLY, 0), n = 0;
    to[0] = 0;
    if (fd < 0) return 0;
    while (n < size - 1) {
        long got = sys_read(fd, to + n, (DWORD)(size - 1 - n));
        if (got == -EINTR) continue;
        if (got <= 0) break;
        n += (int)got;
    }
    to[n] = 0;
    sys_close(fd);
    return n;
}

const char *environment(const char *name)
{
    char **e;
    int n = length(name);
    for (e = g_environment; *e; e++) if (starts(*e, name) && (*e)[n] == '=') return *e + n + 1;
    return "";
}

/* The compiler calls these two by itself. */
void *memcpy(void *to, const void *from, unsigned int n)
{
    BYTE *a = to;
    const BYTE *b = from;
    if (!(((DWORD)a | (DWORD)b) & 3))
        for (; n >= 4; n -= 4, a += 4, b += 4) *(DWORD *)(void *)a = *(const DWORD *)(const void *)b;
    while (n--) *a++ = *b++;
    return to;
}

void *memset(void *to, int c, unsigned int n)
{
    BYTE *a = to;
    DWORD word = (DWORD)(c & 255) * 0x01010101;
    for (; n && (DWORD)a & 3; n--) *a++ = (BYTE)c;
    for (; n >= 4; n -= 4, a += 4) *(DWORD *)(void *)a = word;
    while (n--) *a++ = (BYTE)c;
    return to;
}

/* libgcc calls this on a divide by zero, which never happens here. */
int raise(int signal)
{
    return (int)sys_kill((int)sys_getpid(), signal);
}
