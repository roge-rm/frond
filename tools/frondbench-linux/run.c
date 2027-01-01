/* The clock, the three passes and the result lines. The same way of timing as FrondBench for Windows CE. */
#include "bench.h"

#define TARGET_US 200000       /* one pass of a test whose loop count is picked by time */
#define SLOW_US 8000000        /* a fixed test slower than this gets one pass */

volatile int g_stop;
static char g_buffer[49152];
Text g_results = { g_buffer, sizeof g_buffer, 0 };
#define MOST_KEPT 192
static struct {
    char name[32];
    U64 ns;
} g_kept[MOST_KEPT];
static int g_keptCount;

void results_begin(void)
{
    g_results.used = 0;
    g_keptCount = 0;
    add_text(&g_results, "FrondBench-results 1\n");
}

void line_end(void)
{
    add_text(&g_results, "\n");
}

void info_begin(const char *key)
{
    add_text(&g_results, "info ");
    add_text(&g_results, key);
    add_text(&g_results, " ");
}

void info(const char *key, const char *text)
{
    if (!text[0]) return;
    info_begin(key);
    add_clean(&g_results, text);
    line_end();
}

void info_number(const char *key, U64 n)
{
    info_begin(key);
    add_number(&g_results, n);
    line_end();
}

U64 now_us(void)
{
    TimeVal t;
    sys_gettimeofday(&t);
    return (U64)(DWORD)t.seconds * 1000000 + (DWORD)t.micros;
}

static void begin(const char *kind, const char *name, int version)
{
    add_text(&g_results, kind);
    add_text(&g_results, name);
    add_text(&g_results, " ");
    add_number(&g_results, (U64)version);
    add_text(&g_results, " " CPU_FAMILY " ");
}

void skip(const char *name, int version, const char *reason)
{
    if (g_stop) return;
    begin("skip ", name, version);
    add_text(&g_results, reason);
    line_end();
}

static void three(U64 a, U64 b, U64 c)
{
    add_number(&g_results, a);
    add_text(&g_results, " ");
    add_number(&g_results, b);
    add_text(&g_results, " ");
    add_number(&g_results, c);
    add_text(&g_results, " ");
}

static void sort(U64 *us, int n)
{
    int i, j;
    for (i = 1; i < n; i++)
        for (j = i; j > 0 && us[j - 1] > us[j]; j--) {
            U64 t = us[j];
            us[j] = us[j - 1];
            us[j - 1] = t;
        }
}

U64 result_of(const char *name)
{
    int i;
    for (i = 0; i < g_keptCount; i++) if (same(g_kept[i].name, name)) return g_kept[i].ns;
    return 0;
}

static void keep(const char *name, U64 ns)
{
    Text t;
    if (g_keptCount == MOST_KEPT) return;
    text_begin(&t, g_kept[g_keptCount].name, sizeof g_kept[0].name);
    add_text(&t, name);
    g_kept[g_keptCount++].ns = ns;
}

static U64 report(const char *name, int version, const char *unit, U64 work, U64 *us, int passes, const char *with)
{
    U64 ns;
    sort(us, passes);
    if (passes < PASSES) us[1] = us[2] = us[0];
    if (!us[1]) us[1] = 1;
    ns = us[1] * 10000000 / work;
    begin("test ", name, version);
    add_number(&g_results, work);
    add_text(&g_results, " ");
    add_text(&g_results, unit);
    add_text(&g_results, " ");
    add_number(&g_results, (U64)passes);
    add_text(&g_results, " ");
    three(us[0], us[1], us[2]);
    add_fixed(&g_results, work * 10000000 / us[1], 1);
    add_text(&g_results, " ");
    add_fixed(&g_results, (ns + 50) / 100, 2);
    add_text(&g_results, " ");
    add_text(&g_results, with ? with : "-");
    line_end();
    if (!ns) ns = 1;
    keep(name, ns);
    return ns;
}

U64 test(const char *name, int version, const char *unit, DWORD unitsPerLoop, Work work, void *context, const char *with)
{
    U64 us[PASSES], t;
    DWORD loops = 1, most = 0x40000000 / unitsPerLoop;
    int i, tries;
    if (g_stop) return 0;
    show_test(name);
    /* Grow the count until it takes long enough to scale from. */
    for (;;) {
        U64 want;
        t = now_us();
        if (!work(context, loops)) {
            skip(name, version, "failed");
            return 0;
        }
        t = now_us() - t;
        if (g_stop) return 0;
        if (t >= TARGET_US / 8 || loops >= most) break;
        want = t < 1000 ? (U64)loops * 16 : (U64)loops * (TARGET_US / 4) / t + 1;
        loops = want > most ? most : (DWORD)want;
    }
    if (t < TARGET_US * 2) {
        U64 want = (U64)loops * TARGET_US / (t ? t : 1);
        loops = want < 1 ? 1 : want > most ? most : (DWORD)want;
    }
    /* Another program taking its turn in the count above leaves it too low, so passes that come out short are done again. */
    for (tries = 0;; tries++) {
        U64 longest = 0, want;
        for (i = 0; i < PASSES; i++) {
            t = now_us();
            if (!work(context, loops)) {
                skip(name, version, "failed");
                return 0;
            }
            us[i] = now_us() - t;
            if (us[i] > longest) longest = us[i];
            if (g_stop) return 0;
        }
        if (longest >= TARGET_US / 2 || loops >= most || tries == 4) break;
        want = (U64)loops * TARGET_US / (longest > 200 ? longest : 200);
        loops = want > most ? most : (DWORD)want + 1;
    }
    return report(name, version, unit, (U64)loops * unitsPerLoop, us, PASSES, with);
}

U64 test_fixed(const char *name, int version, const char *unit, DWORD units, Work prepare, Work work, void *context, const char *with)
{
    U64 us[PASSES], t;
    int i;
    if (g_stop) return 0;
    show_test(name);
    for (i = 0; i < PASSES; i++) {
        if (prepare && !prepare(context, 1)) {
            skip(name, version, "failed");
            return 0;
        }
        t = now_us();
        if (!work(context, 1)) {
            skip(name, version, "failed");
            return 0;
        }
        us[i] = now_us() - t;
        if (g_stop) return 0;
        if (!i && us[0] > SLOW_US) {
            i = 1;
            break;
        }
    }
    return report(name, version, unit, units, us, i, with);
}

void value(const char *name, int version, U64 low, U64 mid, U64 high, const char *unit)
{
    begin("value ", name, version);
    three(low, mid, high);
    add_text(&g_results, unit);
    add_text(&g_results, " -");
    line_end();
}
