/* What the kernel costs: calls, signals, switches, new processes, sleeps and pages. */
#include "bench.h"

#define PAGES 256
#define PAGE 4096

static volatile long v_result;

static BOOL w_getpid(void *c, DWORD n)
{
    (void)c;
    while (n--) v_result = sys_getpid();
    return TRUE;
}

static BOOL w_time(void *c, DWORD n)
{
    TimeVal t;
    (void)c;
    while (n--) sys_gettimeofday(&t);
    return TRUE;
}

static BOOL w_stat(void *c, DWORD n)
{
    Stat s;
    while (n--) if (sys_stat(c, &s) < 0) return FALSE;
    return TRUE;
}

static BOOL w_open(void *c, DWORD n)
{
    while (n--) {
        int fd = (int)sys_open(c, O_RDONLY, 0);
        if (fd < 0) return FALSE;
        sys_close(fd);
    }
    return TRUE;
}

/* Data through a pipe and back out in one process, no switch. */
typedef struct {
    int fds[2];
    DWORD bytes;
    BYTE data[PAGE];
} Pipe;

static BOOL w_pipe(void *c, DWORD n)
{
    Pipe *p = c;
    while (n--) {
        if (sys_write(p->fds[1], p->data, p->bytes) != (long)p->bytes) return FALSE;
        if (sys_read(p->fds[0], p->data, p->bytes) != (long)p->bytes) return FALSE;
    }
    return TRUE;
}

static void on_signal(int signal)
{
    v_result = signal;
}

static BOOL w_signal(void *c, DWORD n)
{
    int me = (int)sys_getpid();
    (void)c;
    while (n--) sys_kill(me, SIGUSR1);
    return TRUE;
}

static BOOL w_sleep(void *c, DWORD n)
{
    (void)c;
    while (n-- && !g_stop) sleep_ms(1);
    return TRUE;
}

/* Pages the kernel hands out when they are first touched. */
static BOOL w_fault(void *c, DWORD n)
{
    (void)c;
    while (n--) {
        DWORD i;
        BYTE *p = big_block(PAGES * PAGE);
        if (!p) return FALSE;
        for (i = 0; i < PAGES; i++) *(volatile BYTE *)(p + i * PAGE) = 1;
        sys_munmap(p, PAGES * PAGE);
    }
    return TRUE;
}

/* The same without the touching. */
static BOOL w_map(void *c, DWORD n)
{
    (void)c;
    while (n--) {
        BYTE *p = big_block(PAGES * PAGE);
        if (!p) return FALSE;
        sys_munmap(p, PAGES * PAGE);
    }
    return TRUE;
}

/* One byte each way between this program and a second one or a thread. */
typedef struct {
    int ping[2], pong[2];
} Pair;

static BOOL one_byte(int fd, BOOL out)
{
    BYTE b = 0;
    long r;
    do r = out ? sys_write(fd, &b, 1) : sys_read(fd, &b, 1); while (r == -EINTR);
    return r == 1;
}

static BOOL w_pair(void *c, DWORD n)
{
    Pair *p = c;
    while (n--) if (!one_byte(p->ping[1], TRUE) || !one_byte(p->pong[0], FALSE)) return FALSE;
    return TRUE;
}

static int answer(void *c)
{
    Pair *p = c;
    BYTE b;
    /* A thread shares the pipes, so it never sees them end. */
    sys_die_with_parent();
    if (sys_getppid() == 1) return 0;
    for (;;) {
        long r = sys_read(p->ping[0], &b, 1);
        if (r == -EINTR) continue;
        if (r != 1 || b) return 0;
        if (!one_byte(p->pong[1], TRUE)) return 0;
    }
}

static BOOL open_pair(Pair *p)
{
    if (sys_pipe(p->ping) < 0) return FALSE;
    if (sys_pipe(p->pong) >= 0) return TRUE;
    sys_close(p->ping[0]);
    sys_close(p->ping[1]);
    return FALSE;
}

static void close_pair(Pair *p)
{
    BYTE quit = 1;
    /* A byte that isn't 0 ends the other side, which shares its files with this one when it's a thread. */
    sys_write(p->ping[1], &quit, 1);
}

static void wait_for(long pid)
{
    int status;
    while (sys_wait((int)pid, &status) == -EINTR) ;
}

static void switches(BOOL thread)
{
    const char *name = thread ? "sys.pipe.thread" : "sys.pipe.process";
    Pair p;
    BYTE *stack = NULL;
    long id;
    int i;
    if (g_stop) return;
    if (!open_pair(&p)) {
        skip(name, 1, "no pipes left");
        return;
    }
    if (thread) {
        stack = big_block(16384);
        id = stack ? start_thread(stack + 16384, answer, &p) : -1;
    } else {
        id = sys_fork();
        if (!id) {
            sys_close(p.ping[1]);
            sys_close(p.pong[0]);
            sys_exit(answer(&p));
        }
        /* Each keeps only its own ends, so either one sees the end of the pipe when the other is gone. */
        sys_close(p.ping[0]);
        sys_close(p.pong[1]);
        p.ping[0] = p.pong[1] = -1;
    }
    if (id > 0) {
        test(name, 1, "switch", 2, w_pair, &p, NULL);
        close_pair(&p);
        wait_for(id);
    } else {
        skip(name, 1, thread ? "can't start a thread" : "can't start a second program");
    }
    if (stack) sys_munmap(stack, 16384);
    for (i = 0; i < 2; i++) {
        if (p.ping[i] >= 0) sys_close(p.ping[i]);
        if (p.pong[i] >= 0) sys_close(p.pong[i]);
    }
}

static BOOL w_fork(void *c, DWORD n)
{
    (void)c;
    while (n-- && !g_stop) {
        long id = sys_fork();
        if (!id) sys_exit(0);
        if (id < 0) return FALSE;
        wait_for(id);
    }
    return TRUE;
}

/* This program again, told to end at once. */
static BOOL w_exec(void *c, DWORD n)
{
    static char *const arguments[] = { "frondbench", "-nothing", NULL };
    (void)c;
    while (n-- && !g_stop) {
        long id = sys_fork();
        if (!id) {
            sys_execve("/proc/self/exe", arguments, g_environment);
            sys_exit(1);
        }
        if (id < 0) return FALSE;
        wait_for(id);
    }
    return TRUE;
}

static void pipes(void)
{
    static Pipe p;
    if (g_stop) return;
    if (sys_pipe(p.fds) < 0) {
        skip("sys.pipe.1", 1, "no pipes left");
        return;
    }
    p.bytes = 1;
    test("sys.pipe.1", 1, "call", 2, w_pipe, &p, NULL);
    p.bytes = PAGE;
    test("sys.pipe.4k", 1, "byte", PAGE, w_pipe, &p, NULL);
    sys_close(p.fds[0]);
    sys_close(p.fds[1]);
}

void run_system(void)
{
    test("sys.call.getpid", 1, "call", 1, w_getpid, NULL, NULL);
    test("sys.call.time", 1, "call", 1, w_time, NULL, NULL);
    test("sys.call.stat", 1, "call", 1, w_stat, "/dev/null", NULL);
    test("sys.call.open", 1, "call", 1, w_open, "/dev/null", NULL);
    pipes();
    set_signal(SIGUSR1, on_signal);
    test("sys.signal", 1, "call", 1, w_signal, NULL, NULL);
    switches(TRUE);
    switches(FALSE);
    test("sys.fork", 1, "call", 1, w_fork, NULL, NULL);
    test("sys.exec", 1, "call", 1, w_exec, NULL, NULL);
    test("sys.sleep1", 1, "call", 1, w_sleep, NULL, NULL);
    test("sys.page.map", 1, "call", 1, w_map, NULL, NULL);
    test("sys.page.fault", 1, "page", PAGES, w_fault, NULL, NULL);
}
