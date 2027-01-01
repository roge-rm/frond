/* The detailed run: the clock, the three passes, the result lines and where they are saved. */
#include "detail.h"
#include <PalmOSGlue.h>
#include <VFSMgr.h>

#define PASSES 3
#define TARGET_US 200000UL       /* one pass of a test whose loop count is picked by time */
#define SLOW_US 4000000UL        /* a fixed test slower than this gets one pass */
#define ALL_TEXT 28000UL
#define MEMO_TEXT 3800           /* of the 4 KB a Memo may have */

Boolean stopped, onArm;
UInt32 tickUs;
static Boolean quit;
static Char *results;
static UInt32 used;
static Boolean overflowed;
static UInt32 pollsPerTick, loopCost;
static UInt16 testsDone;
static UInt32 startTicks, startSeconds, partTicks, partSeconds;
static Char stamp[16];           /* 20261231-131041, when the run started */
static Char fileName[64];
static UInt16 fileVolume;       /* the card with the results file, 0 until there is one */
static UInt32 saved;             /* how much of the results is in it */

/* ---- text ---- */

/* Adds a whole line or nothing. The last 64 bytes are kept for the end line. */
static void addLine(const Char *text)
{
    UInt32 n = StrLen(text);
    if (used + n + 2 > ALL_TEXT - (StrNCompare(text, "end ", 4) ? 64 : 0)) {
        overflowed = true;
        return;
    }
    MemMove(results + used, text, n);
    used += n;
    results[used++] = '\n';
    results[used] = 0;
}

const Char *joined(const Char *a, const Char *b)
{
    static Char text[40];
    StrCopy(text, a);
    StrCat(text, b);
    return text;
}

static Char *addNumber(Char *to, UInt64 n)
{
    Char digits[21];
    Int16 i = 20;
    digits[20] = 0;
    do {
        UInt64 tenth = n / 10;
        digits[--i] = (Char)('0' + (Int16)(n - tenth * 10));
        n = tenth;
    } while (n);
    StrCopy(to, digits + i);
    return to + StrLen(to);
}

/* n is the number times 10^decimals. */
static Char *addFixed(Char *to, UInt64 n, Int16 decimals)
{
    UInt32 scale = decimals == 1 ? 10 : 100;
    to = addNumber(to, n / scale);
    *to++ = '.';
    n %= scale;
    if (decimals == 2 && n < 10) *to++ = '0';
    return addNumber(to, n);
}

void info(const Char *key, const Char *text)
{
    Char line[160];
    StrPrintF(line, "info %s ", key);
    StrNCat(line, text, sizeof line);
    addLine(line);
}

void infoNumber(const Char *key, UInt32 n)
{
    Char text[12];
    StrPrintF(text, "%lu", n);
    info(key, text);
}

static const Char *family(void)
{
    return onArm ? "arm" : "68k";
}

void value(const Char *name, UInt32 low, UInt32 mid, UInt32 high, const Char *unit)
{
    Char line[120];
    StrPrintF(line, "value %s 1 %s %lu %lu %lu ", name, family(), low, mid, high);
    StrCat(line, unit);
    StrCat(line, " -");
    addLine(line);
}

void skip(const Char *name, UInt16 version, const Char *reason)
{
    Char line[160];
    if (stopped) return;
    StrPrintF(line, "skip %s %u %s ", name, version, family());
    StrCat(line, reason);
    addLine(line);
}

/* ---- events and the screen ---- */

void handleEvent(EventType *event)
{
    if (event->eType == penDownEvent) stopped = true;
    else if (event->eType == appStopEvent) stopped = quit = true;
    /* The power key, low battery warnings and the other apps' keys still work. */
    else if (event->eType == keyDownEvent) SysHandleEvent(event);
}

void poll(void)
{
    EventType event;
    EvtResetAutoOffTimer();
    do {
        EvtGetEvent(&event, 0);
        handleEvent(&event);
    } while (event.eType != nilEvent);
}

static const Char *clockText(void)
{
    static Char text[lineLength];
    UInt32 s = (TimGetTicks() - startTicks) / SysTicksPerSecond();
    StrPrintF(text, "%u tests in %lu:%s%lu", testsDone, s / 60, s % 60 < 10 ? "0" : "", s % 60);
    return text;
}

static void showTest(const Char *name)
{
    showLine(4, name);
    showLine(6, clockText());
    poll();
}

void showPart(const Char *name)
{
    static UInt16 number;
    Char text[lineLength];
    if (!StrCompare(name, "Clocks")) number = 0;
    StrPrintF(text, "Part %u of 7: %s", ++number, name);
    showLine(2, text);
}

/* ---- timing ---- */

/* Waits for the next tick and counts the looks at the clock until then. */
UInt32 waitTick(UInt32 *polls)
{
    UInt32 t = TimGetTicks(), n = 0, u;
    while ((u = TimGetTicks()) == t) n++;
    *polls = n;
    return u;
}

/* How often the clock can be looked at in a tick, to time what is left of a pass's last tick. */
static void measurePolls(void)
{
    UInt32 n, sum = 0;
    Int16 i;
    waitTick(&n);
    for (i = 0; i < 32; i++) {
        waitTick(&n);
        sum += n;
    }
    pollsPerTick = (sum + 16) / 32;
    if (!pollsPerTick) pollsPerTick = 1;
}

/* Runs work from the edge of a tick. Returns false when it fails. */
static Boolean timed(Work work, void *context, UInt32 loops, UInt32 *us)
{
    UInt32 polls, start = waitTick(&polls), end, left;
    Boolean ok = work(context, loops);
    end = waitTick(&polls);
    left = polls >= pollsPerTick ? tickUs : (UInt32)((UInt64)polls * tickUs / pollsPerTick);
    *us = (end - start) * tickUs - left;
    return ok;
}

void setLoopCost(UInt32 ns100)
{
    loopCost = ns100;
}

static UInt32 report(const Char *name, UInt16 version, const Char *unit, UInt64 work, UInt32 *us, UInt16 passes, const Char *with)
{
    Char line[200], *p;
    UInt64 ns;
    Int16 i, j;
    for (i = 1; i < passes; i++)
        for (j = i; j > 0 && us[j - 1] > us[j]; j--) {
            UInt32 t = us[j];
            us[j] = us[j - 1];
            us[j - 1] = t;
        }
    if (passes < PASSES) us[1] = us[2] = us[0];
    for (i = 0; i < PASSES; i++) if (!us[i]) us[i] = 1;
    ns = (UInt64)us[1] * 10000000 / work;
    StrPrintF(line, "test %s %u %s ", name, version, family());
    p = addNumber(line + StrLen(line), work);
    StrPrintF(p, " %s %u %lu %lu %lu ", unit, passes, us[0], us[1], us[2]);
    p = addFixed(p + StrLen(p), work * 10000000 / us[1], 1);
    *p++ = ' ';
    p = addFixed(p, (ns + 50) / 100, 2);
    *p++ = ' ';
    StrCopy(p, with ? with : "-");
    addLine(line);
    testsDone++;
    ns = (ns + 50) / 100;
    return ns ? (UInt32)ns : 1;
}

UInt32 test(const Char *givenName, UInt16 version, const Char *unit, UInt32 units, UInt32 turns, Work work, void *context, const Char *with)
{
    UInt32 us[PASSES], t, loops = 1, most = 0x40000000UL / units;
    Char name[40];
    Int16 i, tries;
    StrCopy(name, givenName);
    if (stopped) return 0;
    showTest(name);
    if (stopped) return 0;
    for (;;) {
        UInt64 want;
        if (!timed(work, context, loops, &t)) {
            skip(name, version, "failed");
            return 0;
        }
        if (t >= TARGET_US / 8 || loops >= most) break;
        want = t < 1000 ? (UInt64)loops * 16 : (UInt64)loops * (TARGET_US / 4) / t + 1;
        loops = want > most ? most : (UInt32)want;
    }
    if (t < TARGET_US * 2) {
        UInt64 want = (UInt64)loops * TARGET_US / (t ? t : 1);
        loops = want < 1 ? 1 : want > most ? most : (UInt32)want;
    }
    /* Something else taking its turn in the count above leaves it too low, so passes that come out short are done again. */
    for (tries = 0;; tries++) {
        UInt32 longest = 0;
        UInt64 want;
        for (i = 0; i < PASSES; i++) {
            poll();
            if (stopped) return 0;
            if (!timed(work, context, loops, &us[i])) {
                skip(name, version, "failed");
                return 0;
            }
            if (us[i] > longest) longest = us[i];
        }
        if (longest >= TARGET_US / 2 || loops >= most || tries == 4) break;
        want = (UInt64)loops * TARGET_US / (longest > 200 ? longest : 200);
        loops = want > most ? most : (UInt32)want + 1;
    }
    if (turns) {
        t = (UInt32)((UInt64)loops * turns * loopCost / 100000);
        for (i = 0; i < PASSES; i++) us[i] = us[i] > t ? us[i] - t : 1;
    }
    return report(name, version, unit, (UInt64)loops * units, us, PASSES, with);
}

/* Card drivers can hold up the ticks, so a test that took much longer by the real-time clock goes by that. */
void testFixed(const Char *givenName, const Char *unit, UInt32 units, Work prepare, Work work, void *context, const Char *with)
{
    UInt32 us[PASSES], seconds;
    Char name[40];
    UInt16 i;
    Char line[60];
    Boolean byClock = false;
    StrCopy(name, givenName);
    if (stopped) return;
    showTest(name);
    for (i = 0; i < PASSES; i++) {
        poll();
        if (stopped) return;
        if (prepare && !prepare(context, 1)) {
            skip(name, 1, "failed");
            return;
        }
        seconds = TimGetSeconds();
        if (!timed(work, context, 1, &us[i])) {
            skip(name, 1, "failed");
            return;
        }
        seconds = TimGetSeconds() - seconds;
        if (seconds < 4000 && seconds > us[i] / 1000000 + 2) {
            us[i] = seconds * 1000000;
            byClock = true;
        }
        if (!i && us[0] > SLOW_US) {
            i = 1;
            break;
        }
    }
    report(name, 1, unit, units, us, i, with);
    if (byClock) {
        StrPrintF(line, "timed_by_clock.%s", name);
        info(line, "yes");
    }
}

void part(const Char *name)
{
    UInt32 t = TimGetTicks(), s = TimGetSeconds();
    Char text[60];
    if (name && !stopped) {
        StrPrintF(text, "ticks_ms=%lu clock_s=%lu", (UInt32)((UInt64)(t - partTicks) * tickUs / 1000), s - partSeconds);
        info(name, text);
    }
    partTicks = t;
    partSeconds = s;
}

/* ---- what the device is, without its owner or serial number ---- */

static void codeText(Char *out, UInt16 feature)
{
    UInt32 id;
    Int16 i;
    if (FtrGet(sysFtrCreator, feature, &id)) {
        StrCopy(out, "none");
        return;
    }
    for (i = 0; i < 4; i++) {
        Char c = (Char)(id >> (24 - 8 * i));
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) {
            StrPrintF(out, "%lx", id);
            return;
        }
        out[i] = c;
    }
    out[4] = 0;
}

/* The memory, clock and LCD settings Palm OS has made, on the two processors that have these. They are only read. */
static void infoRegisters(UInt32 processor)
{
    /* The last two are only on the VZ. */
    static const UInt16 words[] = { 0xf200, 0xf202, 0xf110, 0xf112, 0xf114, 0xf116, 0xfc00, 0xfc02, 0xfc04, 0xf10a };
    static const UInt16 bytes[] = { 0xfa05, 0xfa20, 0xfa25, 0xfa27, 0xfa29 };
    Char text[150], one[14];
    UInt16 i, count = sizeof words / sizeof words[0];
    processor &= sysFtrNumProcessorMask;
    if (processor != sysFtrNumProcessorEZ && processor != sysFtrNumProcessorVZ) return;
    if (processor == sysFtrNumProcessorEZ) count -= 2;
    text[0] = 0;
    for (i = 0; i < count; i++) {
        StrPrintF(one, "%x=%x ", words[i], *(volatile UInt16 *)(0xffff0000UL | words[i]));
        StrCat(text, one);
    }
    info("registers.memory", text);
    text[0] = 0;
    for (i = 0; i < sizeof bytes / sizeof bytes[0]; i++) {
        StrPrintF(one, "%x=%x ", bytes[i], (UInt16)*(volatile UInt8 *)(0xffff0000UL | bytes[i]));
        StrCat(text, one);
    }
    info("registers.lcd", text);
}

static void runInfo(void)
{
    UInt32 rom = 0, processor = 0, romSize = 0, ramSize = 0, freeBytes = 0, most = 0;
    Char text[80], company[12], device[12];
    DateTimeType d;
    UInt16 warn, critical, volts;
    Int16 maxTicks;
    SysBatteryKind kind;
    Boolean plugged;
    UInt8 percent;
    FtrGet(sysFtrCreator, sysFtrNumROMVersion, &rom);
    FtrGet(sysFtrCreator, sysFtrNumProcessorID, &processor);
    codeText(company, sysFtrNumOEMCompanyID);
    codeText(device, sysFtrNumOEMDeviceID);
    info("program", "FrondBench Palm " versionText);
    info("built", "gcc " __VERSION__ " -O2");
    info("system", "Palm OS");
    StrPrintF(text, "%s %s", company, device);
    info("device", text);
    StrPrintF(text, "%d.%d.%d", sysGetROMVerMajor(rom), sysGetROMVerMinor(rom), sysGetROMVerFix(rom));
    info("os", text);
    TimSecondsToDateTime(TimGetSeconds(), &d);
    StrPrintF(text, "%d-%s%d-%s%d", d.year, d.month < 10 ? "0" : "", d.month, d.day < 10 ? "0" : "", d.day);
    info("date", text);
    StrPrintF(stamp, "%d%s%d%s%d-", d.year, d.month < 10 ? "0" : "", d.month, d.day < 10 ? "0" : "", d.day);
    StrPrintF(stamp + StrLen(stamp), "%s%d%s%d%s%d", d.hour < 10 ? "0" : "", d.hour, d.minute < 10 ? "0" : "", d.minute,
              d.second < 10 ? "0" : "", d.second);
    StrPrintF(text, "%s-%lx", stamp, TimGetTicks());
    info("run.id", text);
    info("cpu.family", family());
    StrPrintF(text, "%lx", processor);
    info("cpu.type", text);
    infoRegisters(processor);
    MemCardInfo(0, 0, 0, 0, 0, &romSize, &ramSize, &freeBytes);
    StrPrintF(text, "total=%luK free=%luK", ramSize >> 10, freeBytes >> 10);
    info("ram", text);
    infoNumber("rom.kb", romSize >> 10);
    MemHeapFreeBytes(MemHeapID(0, 0), &freeBytes, &most);
    StrPrintF(text, "total=%luK free=%luK largest=%luK", MemHeapSize(MemHeapID(0, 0)) >> 10, freeBytes >> 10, most >> 10);
    info("ram.dynamic", text);
    volts = SysBatteryInfo(false, &warn, &critical, &maxTicks, &kind, &plugged, &percent);
    StrPrintF(text, "%s %u.%s%uV %u", plugged ? "ac" : "battery", volts / 100, volts % 100 < 10 ? "0" : "", volts % 100,
              (UInt16)percent);
    StrCat(text, "%");
    info("power", text);
    infoNumber("clock.ticks_per_second", SysTicksPerSecond());
    infoNumber("clock.polls_per_tick", pollsPerTick);
    StrPrintF(fileName, "/frondbench-%s-%s-%s.txt", company, device, stamp);
}

/* ---- saving ---- */

/* A name no file has yet, as a clock that was reset can give the same time twice. */
static Boolean freeName(UInt16 volume)
{
    FileRef file;
    UInt16 n, end = StrLen(fileName) - 4;
    for (n = 1; n < 100; n++) {
        if (n > 1) StrPrintF(fileName + end, "-%u.txt", n);
        if (VFSFileOpen(volume, fileName, vfsModeRead, &file)) return true;
        VFSFileClose(file);
    }
    return false;
}

/* Adds the results from `saved` on where the file is at, and closes it. */
static Boolean writeRest(FileRef file)
{
    UInt32 done = 0;
    Err error = VFSFileWrite(file, used - saved, results + saved, &done);
    saved += done;
    return VFSFileClose(file) == errNone && !error && saved == used;
}

/* Opens the results file when it has what this run has saved so far and nothing else, as a card put in later can have one
   of the same name. Leaves it at its end. */
static Boolean openOwn(UInt16 volume, FileRef *file)
{
    Char b[128];
    UInt32 at, done, size = 0;
    if (VFSFileOpen(volume, fileName, vfsModeReadWrite, file)) return false;
    if (saved && !VFSFileSize(*file, &size) && size == saved) {
        for (at = 0; at < saved; at += done) {
            done = 0;
            VFSFileRead(*file, sizeof b, b, &done);
            if (!done || done > saved - at || MemCmp(b, results + at, done)) break;
        }
        if (at == saved) return true;
    }
    VFSFileClose(*file);
    return false;
}

/* Adds the new results to the file from the last time, or starts one with a new name. Never touches another file. */
static Boolean saveOnCard(void)
{
    FileRef file;
    Int16 i;
    if (fileVolume) return openOwn(fileVolume, &file) && writeRest(file);
    for (i = 0; i < cardCount; i++) {
        UInt16 volume = cards[i].volume;
        if (!freeName(volume) || VFSFileCreate(volume, fileName)) continue;
        saved = 0;
        if (VFSFileOpen(volume, fileName, vfsModeWrite, &file)) continue;
        if (writeRest(file)) {
            fileVolume = volume;
            return true;
        }
        /* Full. Takes away the part that was just made. */
        if (openOwn(volume, &file)) {
            VFSFileClose(file);
            VFSFileDelete(volume, fileName);
        }
    }
    return false;
}

void saveSoFar(void)
{
    if (cardCount) saveOnCard();
}

/* The end of the piece of the results that starts at `from`, on a line's end. */
static UInt32 pieceEnd(UInt32 from)
{
    UInt32 end = from + MEMO_TEXT;
    if (end >= used) return used;
    while (end > from && results[end - 1] != '\n') end--;
    return end;
}

/* Memos numbered in order. Returns how many, 0 when there is nowhere to put them or not all fit. */
static UInt16 saveInMemos(void)
{
    DmOpenRef db;
    LocalID id;
    UInt16 count = 0, i, index;
    UInt32 from, ids[16];
    Boolean ok = true;
    id = DmFindDatabase(0, "MemosDB-PMem");
    if (!id) id = DmFindDatabase(0, "MemoDB");
    db = id ? DmOpenDatabase(0, id, dmModeReadWrite) : 0;
    if (!db) return 0;
    for (from = 0; from < used; from = pieceEnd(from)) count++;
    if (count > 16) ok = false;
    for (i = 0, from = 0; ok && i < count; i++) {
        UInt32 end = pieceEnd(from), head;
        Char title[60];
        MemHandle record;
        MemPtr p;
        StrPrintF(title, "FrondBench-part %u of %u %s\n", i + 1, count, stamp);
        head = StrLen(title);
        index = dmMaxRecordIndex;
        record = DmNewRecord(db, &index, head + end - from + 1);
        if (!record) {
            ok = false;
            break;
        }
        DmRecordInfo(db, index, 0, &ids[i], 0);
        p = MemHandleLock(record);
        DmWrite(p, 0, title, head);
        DmWrite(p, head, results + from, end - from);
        DmSet(p, head + end - from, 1, 0);
        MemHandleUnlock(record);
        DmReleaseRecord(db, index, true);
        from = end;
    }
    /* Part of the results is no use, so take back what was made here. */
    if (!ok) while (i > 0) if (!DmFindRecordByID(db, ids[--i], &index)) DmRemoveRecord(db, index);
    DmCloseDatabase(db);
    return ok ? count : 0;
}

/* ---- the run ---- */

void cleanUp(void)
{
    pickDatabase();
    findCards();
    cleanCards();
}

static void ending(const Char *line)
{
    Char text[lineLength];
    UInt16 memos;
    addLine(line);
    if (saveOnCard()) {
        showLine(7, "Saved on the card, in the top folder:");
        showLine(8, fileName + 1);
        return;
    }
    memos = saveInMemos();
    if (!memos) {
        showLine(7, "Not saved. No card, and no room or app");
        showLine(8, "for Memos.");
        return;
    }
    StrPrintF(text, "Saved in %u Memos, FrondBench-part", memos);
    showLine(7, text);
}

Boolean runDetailed(void)
{
    UInt32 processor = 0;
    EventType event;
    Int16 row;
    stopped = quit = overflowed = false;
    used = 0;
    testsDone = 0;
    fileVolume = 0;
    for (row = 0; row <= 10; row++) showLine(row, 0);
    results = MemPtrNew(ALL_TEXT);
    if (!results) {
        showLine(0, "Not enough free memory");
        return false;
    }
    FtrGet(sysFtrCreator, sysFtrNumProcessorID, &processor);
    onArm = sysFtrNumProcessorIsARM(processor);
    tickUs = 1000000UL / SysTicksPerSecond();
    startTicks = TimGetTicks();
    startSeconds = TimGetSeconds();
    showLine(0, "Detailed run, tap the screen to stop");
    cleanUp();
    measurePolls();
    addLine("FrondBench-results 1");
    runInfo();
    info("run", "full");
    openNative();
    part(0);
    showPart("Clocks");
    runClocks();
    clockSpeed("cpu.clock.start");
    part("run.part.clocks");
    showPart("Processor");
    runCpu();
    part("run.part.cpu");
    showPart("Memory");
    runMemory();
    clockSpeed("cpu.clock.after_memory");
    part("run.part.memory");
    showPart("Palm OS");
    runSystem();
    part("run.part.system");
    showPart("Databases");
    runDatabase();
    part("run.part.database");
    saveSoFar();
    showPart("Screen");
    runScreen();
    part("run.part.screen");
    /* The screen tests drew over everything. */
    FrmDrawForm(FrmGetActiveForm());
    for (row = 0; row <= 10; row++) showLine(row, 0);
    showLine(0, "Detailed run, tap the screen to stop");
    showPart("Card");
    saveSoFar();
    runCards();
    part("run.part.card");
    clockSpeed("cpu.clock.end");
    closeNative();
    cleanDatabase();
    cleanCards();
    infoNumber("run.seconds", (TimGetTicks() - startTicks) / SysTicksPerSecond());
    infoNumber("run.clock_seconds", TimGetSeconds() - startSeconds);
    if (overflowed) info("run.note", "some lines didn't fit");
    showLine(2, stopped ? "Stopped" : "Finished");
    showLine(4, 0);
    showLine(6, clockText());
    ending(stopped ? "end stopped" : "end finished");
    MemPtrFree(results);
    results = 0;
    /* The tap that stopped it isn't for a button. */
    if (stopped && !quit) {
        Coord x, y;
        Boolean down;
        do {
            SysTaskDelay(1);
            EvtGetPen(&x, &y, &down);
        } while (down);
    }
    EvtFlushPenQueue();
    EvtResetAutoOffTimer();
    if (quit) {
        MemSet(&event, sizeof event, 0);
        event.eType = appStopEvent;
        EvtAddEventToQueue(&event);
    }
    return quit;
}
