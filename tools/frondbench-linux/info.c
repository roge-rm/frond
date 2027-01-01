/* What the device is. Nothing here names its owner or its serial number. */
#include "bench.h"

char g_device[48];

/* The kernel calls each Zaurus by the name its makers gave the board. */
static const struct { const char *board, *device; } boards[] = {
    { "Spitz", "Sharp Zaurus SL-C3000" }, { "Akita", "Sharp Zaurus SL-C1000" }, { "Borzoi", "Sharp Zaurus SL-C3100" },
    { "Terrier", "Sharp Zaurus SL-C3200" }, { "Corgi", "Sharp Zaurus SL-C700" }, { "Shepherd", "Sharp Zaurus SL-C750" },
    { "Husky", "Sharp Zaurus SL-C760" }, { "Boxer", "Sharp Zaurus SL-C860" },
};

/* The text after "KEY  : " in a file of the kernel's, as an info line. */
static void info_line(const char *key, const char *file, const char *label)
{
    const char *p = find(file, label);
    if (!p) return;
    p += length(label);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    info(key, p);
}

static void info_processor(void)
{
    static const struct { const char *key, *label; } lines[] = {
        { "cpu.name", "\nProcessor" }, { "cpu.bogomips", "\nBogoMIPS" }, { "cpu.features", "\nFeatures" },
        { "cpu.part", "\nCPU part" }, { "cpu.revision", "\nCPU revision" }, { "cpu.icache", "\nI size" },
        { "cpu.dcache", "\nD size" }, { "board", "\nHardware" },
    };
    /* Kernels that can change the clock say what it is in one of these. */
    static const char *const clocks[] = { "/proc/sys/cpu/0/speed", "/proc/cpufreq" };
    static char b[2048];
    DWORD i;
    BOOL given = FALSE;
    b[0] = '\n';
    read_file("/proc/cpuinfo", b + 1, sizeof b - 1);
    info("cpu.family", CPU_FAMILY);
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++) info_line(lines[i].key, b, lines[i].label);
    for (i = 0; i < sizeof boards / sizeof boards[0]; i++)
        if (find(b, boards[i].board)) join(g_device, boards[i].device, "");
    if (!g_device[0]) join(g_device, "Linux handheld", "");
    for (i = 0; i < 2; i++) {
        char *p = b;
        if (!read_file(clocks[i], b, sizeof b)) continue;
        for (; *p; p++) if (*p == '\n' && p[1]) *p = ' ';
        info("cpu.clock_from_os", b);
        given = TRUE;
    }
    if (!given) info("cpu.clock_from_os", "not given");
}

/* The programs running, as any of them can get in the way of a test. */
static void info_running(void)
{
    static char entries[2048];
    int fd = (int)sys_open("/proc", O_RDONLY | O_DIRECTORY, 0);
    long got;
    if (fd < 0) return;
    info_begin("running");
    while ((got = sys_getdents(fd, entries, sizeof entries)) > 0) {
        long at = 0;
        while (at < got) {
            /* inode, offset, length of the entry, name */
            const char *name = entries + at + 10;
            char path[PATH_SIZE], stat[128];
            if (*name >= '1' && *name <= '9') {
                char *p, *end;
                Text t;
                text_begin(&t, path, sizeof path);
                add_text(&t, "/proc/");
                add_text(&t, name);
                add_text(&t, "/stat");
                read_file(path, stat, sizeof stat);
                for (p = stat; *p && *p != '('; p++) ;
                for (end = p; *end && *end != ')'; end++) ;
                if (*p && *end) {
                    *end = 0;
                    add_clean(&g_results, p + 1);
                    add_text(&g_results, " ");
                }
            }
            at += *(WORD *)(void *)(entries + at + 8);
        }
    }
    line_end();
    sys_close(fd);
}

void run_info(void)
{
    static char b[1024];
    static char names[6 * 65];
    const char *p;
    long nice;
    info("program", "FrondBench Linux " VERSION_TEXT);
    info("built", "gcc " __VERSION__ " -O2");
    info("system", "Linux");
    g_device[0] = 0;
    if (sys_uname(names) >= 0) {
        info("os", names + 2 * 65);
        info("os.build", names + 3 * 65);
    }
    info_processor();
    info("device", g_device);
    if (read_file("/proc/driver/rtc", b, sizeof b) && (p = find(b, "rtc_date"))) info_line("date", p, "rtc_date");
    info_number("page.size", 4096);
    if (read_file("/proc/meminfo", b, sizeof b)) {
        info_begin("ram");
        add_text(&g_results, "total=");
        p = find(b, "MemTotal:");
        add_number(&g_results, p ? number_at(p + 9) : 0);
        add_text(&g_results, "K free=");
        p = find(b, "MemFree:");
        add_number(&g_results, p ? number_at(p + 8) : 0);
        add_text(&g_results, "K");
        line_end();
    }
    info("power", read_file("/proc/apm", b, sizeof b) ? b : "not given");
    nice = 20 - sys_getpriority();
    info_begin("nice");
    if (nice < 0) add_text(&g_results, "-");
    add_number(&g_results, (U64)(nice < 0 ? -nice : nice));
    line_end();
    info("user", sys_getuid() ? "ordinary" : "root");
    info_running();
}
