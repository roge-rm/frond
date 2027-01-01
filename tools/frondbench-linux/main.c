/* The start, the order of the tests and the results file. */
#include "bench.h"

#define RUNNING "/tmp/frondbench.pid"

static BOOL g_terminal;
static char g_file[PATH_SIZE];
static DWORD g_saved;          /* how much of the results is in that file */

static void say(const char *s)
{
    if (g_terminal) sys_write(1, s, (DWORD)length(s));
}

void show_test(const char *name)
{
    if (g_terminal) {
        say("  ");
        say(name);
        say("\n");
    } else {
        banner(name, "FrondBench. Tap its icon again to stop.");
    }
    /* Lets other programs finish what they were at. */
    sleep_ms(20);
}

void show_warning(const char *text)
{
    say(text);
    say(g_terminal ? " Ctrl+C stops it.\n" : "");
    if (!g_terminal) banner(text, "");
    sleep_ms(2000);
}

static void on_stop(int signal)
{
    (void)signal;
    g_stop = 1;
}

/* Adds the results from g_saved on where the file is at. */
static BOOL write_rest(int fd)
{
    while (g_saved < g_results.used) {
        long r = sys_write(fd, g_results.text + g_saved, g_results.used - g_saved);
        if (r == -EINTR) continue;
        if (r <= 0) return FALSE;
        g_saved += (DWORD)r;
    }
    return sys_fsync(fd) >= 0;
}

/*
 * Whether the file has what this run has saved so far and nothing else, and so also its run.id line. Another card in the
 * same place can have a file of the same name. The inode number doesn't tell: on a card the kernel makes up new ones.
 */
static BOOL is_ours(int fd)
{
    char b[512];
    DWORD at = 0;
    for (;;) {
        long r = sys_read(fd, b, sizeof b), i;
        if (r == -EINTR) continue;
        if (r <= 0) return !r && at && at == g_saved;
        if ((DWORD)r > g_saved - at) return FALSE;
        for (i = 0; i < r; i++) if (b[i] != g_results.text[at++]) return FALSE;
    }
}

/* Starts a file with a new name in that folder: frondbench-DEVICE-DATE.txt, with -2 and up when it's taken. */
static BOOL new_file(const char *folder)
{
    char base[PATH_SIZE], b[256];
    const char *p;
    Text t;
    int i, n;
    text_begin(&t, base, sizeof base - 16);
    add_text(&t, folder);
    add_text(&t, "/frondbench-");
    for (i = 0; g_device[i]; i++) {
        char out[2] = {0, 0}, c = g_device[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        out[0] = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ? c : '-';
        add_text(&t, out);
    }
    if (read_file("/proc/driver/rtc", b, sizeof b) && (p = find(b, "rtc_date")) && (p = find(p, "20")) && length(p) >= 10) {
        char date[12] = "-";
        for (i = 0; i < 10; i++) date[i + 1] = p[i];
        date[11] = 0;
        add_text(&t, date);
    }
    for (n = 1; n < 100; n++) {
        int fd;
        text_begin(&t, g_file, sizeof g_file);
        add_text(&t, base);
        if (n > 1) {
            add_text(&t, "-");
            add_number(&t, (U64)n);
        }
        add_text(&t, ".txt");
        fd = (int)sys_open(g_file, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        if (fd >= 0) {
            Stat made, there;
            g_saved = 0;
            if (write_rest(fd)) {
                sys_close(fd);
                return TRUE;
            }
            /* Full, or gone. Takes away what was just made here. */
            if (sys_fstat(fd, &made) >= 0 && sys_lstat(g_file, &there) >= 0 && made.device == there.device
                && made.inode == there.inode) sys_unlink(g_file);
            sys_close(fd);
            break;
        }
        if (fd != -EEXIST) break;
    }
    g_file[0] = 0;
    return FALSE;
}

/* Adds the new results to this run's file. The file is never cut short, so one that isn't ours can't lose anything. */
static BOOL write_file(void)
{
    BOOL ok;
    int fd;
    if (!g_file[0] || (fd = (int)sys_open(g_file, O_RDWR | O_NOFOLLOW, 0)) < 0) return FALSE;
    ok = is_ours(fd) && write_rest(fd);
    return sys_close(fd) >= 0 && ok;
}

static BOOL save_in_documents(void)
{
    return new_file("/home/zaurus/Documents") || new_file("/hdd3/Documents") || new_file("/home/zaurus");
}

/* Writes what there is so far, to a new file in the documents when the card is gone or is another one. */
void save_results(void)
{
    if (!write_file()) save_in_documents();
}

static void first_file(void)
{
    int i;
    for (i = 0; i < g_volumeCount; i++)
        if (g_volumes[i].tag[0] == 'c' && new_file(g_volumes[i].path)) return;
    save_in_documents();
}

/* The processor's speed is measured between the parts, in case the system changes it as it goes. */
static U64 g_slowest, g_fastest;
static void check_speed(const char *name)
{
    U64 khz = run_clock_speed(name);
    if (!khz) return;
    if (!g_slowest || khz < g_slowest) g_slowest = khz;
    if (khz > g_fastest) g_fastest = khz;
}

static BOOL speed_changed(void)
{
    return g_fastest > g_slowest + g_slowest / 20;
}

static void summary_rate(Text *t, const char *label, const char *name, const char *unit)
{
    U64 ns = result_of(name);
    if (!ns) return;
    add_text(t, label);
    add_fixed(t, (U64)100000000 / ns, 1);
    add_text(t, unit);
}

static void summary(void)
{
    static char b[1024];
    Text t;
    U64 ns = result_of("cpu.add");
    text_begin(&t, b, sizeof b);
    add_text(&t, g_stop ? "Stopped\n" : "Done\n");
    if (ns) {
        add_text(&t, "Processor about ");
        add_number(&t, (10000000 + ns / 2) / ns);
        add_text(&t, " MHz\n");
    }
    if (speed_changed()) add_text(&t, "The processor changed speed.\n");
    summary_rate(&t, "Memory read ", "mem.read32.1m", " MB/s\n");
    summary_rate(&t, "Memory write ", "mem.write32.1m", " MB/s\n");
    summary_rate(&t, "Memory copy ", "mem.copy32.1m", " MB/s\n");
    summary_rate(&t, "Screen write ", "screen.direct.write.full", " Mpixel/s\n");
    summary_rate(&t, "Internal disk write ", "disk.hdd.write.64k", " MB/s\n");
    summary_rate(&t, "Internal disk read ", "disk.hdd.read.64k", " MB/s\n");
    summary_rate(&t, "Card write ", "disk.card.write.64k", " MB/s\n");
    summary_rate(&t, "Card read ", "disk.card.read.64k", " MB/s\n");
    if (g_cardLost) add_text(&t, "The card was taken out.\n");
    add_text(&t, g_file[0] ? "Saved to " : "The results couldn't be saved.");
    add_text(&t, g_file);
    add_text(&t, "\n");
    say(b);
    if (!g_terminal) {
        /* The folder is enough here, the name doesn't fit. */
        banner(!g_file[0] ? "FrondBench couldn't save its results." : g_stop ? "FrondBench stopped. The results are in"
               : "FrondBench is done. The results are in", !g_file[0] ? "" : starts(g_file, "/mnt/card") ? "the SD card."
               : starts(g_file, "/mnt/cf") ? "the CF card." : starts(g_file, "/home/zaurus/D") || starts(g_file, "/hdd3")
               ? "the Documents folder." : "/home/zaurus.");
        sleep_ms(g_stop ? 3000 : 15000);
        banner_end();
    }
}

/*
 * The launcher shows a moving picture and starts nothing else until a program's window opens, and this one has none. So
 * the system's own message tool is asked to say that it has started. FALSE when that didn't work.
 */
static BOOL launcher_told(void)
{
    static char *const arguments[] = { "qcop", "QPE/System", "notBusy(QString)", "frondbench", NULL };
    char tool[PATH_SIZE];
    int status = 1;
    long id;
    join(tool, environment("QPEDIR"), "/bin/qcop");
    id = sys_fork();
    if (!id) {
        sys_execve(tool, arguments, g_environment);
        sys_exit(1);
    }
    if (id > 0) while (sys_wait((int)id, &status) == -EINTR) ;
    return !status;
}

/* A line no other run has: the time in seconds and microseconds, and the process. */
static void run_id(void)
{
    TimeVal t;
    sys_gettimeofday(&t);
    info_begin("run.id");
    add_hex(&g_results, (DWORD)t.seconds);
    add_text(&g_results, "-");
    add_hex(&g_results, (DWORD)t.micros);
    add_text(&g_results, "-");
    add_hex(&g_results, (DWORD)sys_getpid());
    line_end();
}

/* How long a part of the run took by the kernel's ticks, its time of day and the real-time clock. */
static void part(const char *name)
{
    static long ticks;
    static DWORD seconds;
    static U64 us;
    long t = sys_times();
    DWORD s = rtc_seconds();
    U64 u = now_us();
    if (name) {
        info_begin(name);
        add_text(&g_results, "ticks_ms=");
        add_number(&g_results, (U64)(DWORD)(t - ticks) * 10);
        add_text(&g_results, " used_ms=");
        add_number(&g_results, (u - us) / 1000);
        add_text(&g_results, " clock_s=");
        add_number(&g_results, (s + 86400 - seconds) % 86400);
        line_end();
    }
    ticks = t;
    seconds = s;
    us = u;
}

static void run(BOOL storage)
{
    long ticks = sys_times();
    DWORD seconds = rtc_seconds(), ran, slept;
    results_begin();
    run_id();
    find_volumes();
    clean_volumes();
    run_info();
    info("run", storage ? "full" : "quick");
    info("started_from", g_terminal ? "terminal" : "icon");
    first_file();
    if (!g_file[0]) say("There is nowhere to save the results.\n");
    if (!g_terminal) {
        int i, wait = launcher_told() ? 5 : 30;     /* its picture takes time from the tests */
        banner("Starting", "FrondBench. Tap its icon again to stop.");
        for (i = 0; i < wait && !g_stop; i++) sleep_ms(1000);
    }
    run_clocks();
    part(NULL);
    check_speed("cpu.clock.start");
    run_cpu();
    check_speed("cpu.clock.after_cpu");
    part("run.part.cpu");
    run_memory();
    check_speed("cpu.clock.after_memory");
    part("run.part.memory");
    save_results();
    run_system();
    check_speed("cpu.clock.after_system");
    part("run.part.system");
    run_screen();
    check_speed("cpu.clock.after_screen");
    part("run.part.screen");
    save_results();
    if (storage) {
        run_storage();
        check_speed("cpu.clock.after_storage");
        part("run.part.storage");
    }
    check_speed("cpu.clock.end");
    /* The ticks stand still while the device is off, the real-time clock runs on. */
    ran = (DWORD)(sys_times() - ticks) / 100;
    slept = seconds ? (rtc_seconds() + 86400 - seconds) % 86400 : 0;
    slept = slept > ran && slept < 43200 ? slept - ran : 0;
    info_number("run.seconds", ran);
    if (slept > 5 && slept > ran / 20) info_number("run.asleep_seconds", slept);
    if (speed_changed()) info("run.speed", "the processor changed speed during the run");
    if (g_cardLost) info("run.note", "card taken out");
    add_text(&g_results, g_stop ? "end stopped" : "end finished");
    line_end();
    save_results();
    clean_volumes();
    summary();
}

/* The process that wrote the file, or 0 when it's gone or was something else. */
static int other_run(void)
{
    char b[128];
    Text t;
    DWORD pid;
    if (!read_file(RUNNING, b, sizeof b) || !(pid = number_at(b)) || pid > 99999) return 0;
    text_begin(&t, b, sizeof b);
    add_text(&t, "/proc/");
    add_number(&t, pid);
    add_text(&t, "/stat");
    return read_file(b, b, sizeof b) && find(b, "(frondbench") ? (int)pid : 0;
}

static BOOL only_run(void)
{
    char b[16];
    Text t;
    int fd, other = other_run();
    if (other) {
        /* The same icon starts and stops it. */
        if (g_terminal) say("FrondBench is already running.\n");
        else {
            sys_kill(other, SIGINT);
            launcher_told();
        }
        return FALSE;
    }
    sys_unlink(RUNNING);
    fd = (int)sys_open(RUNNING, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd >= 0) {
        text_begin(&t, b, sizeof b);
        add_number(&t, (U64)sys_getpid());
        sys_write(fd, b, t.used);
        sys_close(fd);
    }
    return TRUE;
}

static int start(int count, char **arguments)
{
    char modes[64];
    BOOL storage = TRUE;
    g_terminal = sys_ioctl(1, 0x5401, modes) >= 0;     /* TCGETS */
    if (count > 1 && same(arguments[1], "-nothing")) return 0;
    if (count > 1 && same(arguments[1], "quick")) storage = FALSE;
    else if (count > 1 && g_terminal) {     /* the launcher adds some of its own */
        say("FrondBench " VERSION_TEXT "\nfrondbench        times everything\nfrondbench quick  leaves out storage\n");
        return 1;
    }
    if (!only_run()) return 1;
    set_signal(SIGINT, on_stop);
    set_signal(SIGTERM, on_stop);
    set_signal(SIGHUP, on_stop);
    set_signal(SIGPIPE, (void (*)(int))1);
    say("FrondBench " VERSION_TEXT ". Ctrl+C stops it.\n");
    run(storage);
    sys_unlink(RUNNING);
    return g_stop ? 130 : 0;
}

/* From start.S, with the stack as the kernel left it: the argument count, the arguments, 0, the environment, 0. */
void begin(long *stack);
void begin(long *stack)
{
    char **arguments = (char **)(stack + 1);
    g_environment = arguments + stack[0] + 1;
    sys_exit(start((int)stack[0], arguments));
}
