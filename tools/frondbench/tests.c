/* Processor, memory, system call and screen tests. */
#include "detail.h"
#include "native.h"
#include <PceNativeCall.h>
#include <PalmOSGlue.h>

/* ---- the ARM part ---- */

static struct { UInt32 op, loops, block, from, bytes, value; } nativeIn;
static MemHandle nativeHandle, codeHandle;
static NativeFuncType *native;
static UInt32 nativeCode;

void closeNative(void)
{
    if (nativeHandle) {
        if (native) MemHandleUnlock(nativeHandle);
        DmReleaseResource(nativeHandle);
    }
    if (codeHandle) {
        if (nativeCode) MemHandleUnlock(codeHandle);
        DmReleaseResource(codeHandle);
    }
    nativeHandle = codeHandle = 0;
    native = 0;
    nativeCode = 0;
}

void openNative(void)
{
    Char text[12];
    if (!onArm) return;
    nativeHandle = DmGetResource('armc', 1);
    codeHandle = DmGetResource('armc', 2);
    if (nativeHandle) native = MemHandleLock(nativeHandle);
    if (codeHandle) nativeCode = (UInt32)MemHandleLock(codeHandle);
    /* ARM code has to start at a multiple of four. Where it lies in a cache line can change a test a little. */
    if (((UInt32)native | nativeCode) & 3) {
        closeNative();
        info("native", "not aligned");
        return;
    }
    StrPrintF(text, "%u %u", (UInt16)((UInt32)native & 31), (UInt16)(nativeCode & 31));
    info("native.offset_in_line", text);
}

static UInt32 callNative(UInt32 op, UInt32 loops, UInt32 block, UInt32 from, UInt32 bytes, UInt32 value)
{
    nativeIn.op = op;
    nativeIn.loops = loops;
    nativeIn.block = block;
    nativeIn.from = from;
    nativeIn.bytes = bytes;
    nativeIn.value = value;
    return PceNativeCall(native, &nativeIn);
}

typedef struct { UInt32 op, block, from, bytes, value; } Native;

static Boolean w_native(void *c, UInt32 n)
{
    Native *p = c;
    callNative(p->op, n, p->block, p->from, p->bytes, p->value);
    return true;
}

static void nativeTest(const Char *name, UInt32 op, UInt32 units, UInt32 value)
{
    Native p;
    p.op = op;
    p.block = p.from = p.bytes = 0;
    p.value = value;
    test(name, 1, "op", units, 0, w_native, &p, 0);
}

static void nativeCodeTest(const Char *name, UInt32 bytes)
{
    Native p;
    p.op = N_CODE;
    p.block = nativeCode;
    p.from = p.value = 0;
    p.bytes = bytes;
    test(name, 1, "op", bytes / 4, 0, w_native, &p, 0);
}

/* ---- clocks and the processor ---- */

static Boolean w_clock(void *c, UInt32 n)
{
    (void)c;
    if (onArm) callNative(N_ADD, n, 0, 0, 0, 0);
    else c_shift63(n);
    return true;
}

/*
 * The clock worked out from ARM adds of one cycle, or on a 68k from shifts by 63 places, which are 134 clocks for one
 * word read from memory.
 */
void clockSpeed(const Char *name)
{
    UInt32 ns100;
    Char text[40];
    if (onArm && !native) return;
    /* The time of 1024 adds, or of 64 shifts. */
    ns100 = test(joined(name, ".run"), 1, "loop", 1, onArm ? 0 : 1, w_clock, 0, 0);
    if (!ns100) return;
    ns100 = (UInt32)((onArm ? 1024 * 100000000ULL : 64 * 134 * 100000000ULL) / ns100);
    StrCopy(text, name);
    value(text, ns100, ns100, ns100, "kHz");
}

/* Counts seconds of the real-time clock against ticks, busy or asleep. */
static void rtcTest(const Char *name, Boolean asleep)
{
    UInt32 s = TimGetSeconds(), from, to = 0, n;
    Int16 i;
    if (stopped) return;
    showLine(4, name);
    while (TimGetSeconds() == s) ;
    from = TimGetTicks();
    for (i = 0; i < 5; i++) {
        poll();
        if (stopped) return;
        s = TimGetSeconds();
        if (asleep) SysTaskDelay(SysTicksPerSecond() * 9 / 10);
        while (TimGetSeconds() == s) ;
        to = TimGetTicks();
    }
    n = (UInt32)(5000000ULL * 1000000 / ((UInt64)(to - from) * tickUs));
    value(name, n, n, n, "ppm");
}

static Boolean w_loop(void *c, UInt32 n) { (void)c; c_loop(n); return true; }

void runClocks(void)
{
    UInt32 each;
    rtcTest("clock.rtc_per_tick", false);
    rtcTest("clock.rtc_per_tick.idle", true);
    /* Every 68k loop's own cost, so it has to be known first. */
    each = test(onArm ? "pace.cpu.loop" : "cpu.loop", 1, "op", 1, 0, w_loop, 0, 0);
    setLoopCost(each);
}

typedef struct { void (*run)(UInt32 loops, UInt32 value); UInt32 value; } Loops;

static Boolean w_loops(void *c, UInt32 n)
{
    Loops *p = c;
    p->run(n, p->value);
    return true;
}

static const Char *own(const Char *name)
{
    return onArm ? joined("pace.", name) : name;
}

#define OP(name, function, units, number) do { \
    Loops p; \
    p.run = (void (*)(UInt32, UInt32))function; \
    p.value = number; \
    test(own(name), 1, "op", units, 1, w_loops, &p, 0); \
} while (0)

/* The operands go through volatiles so the compiler can't work any of this out itself. */
static volatile UInt32 v_u32[2] = { 0xfffffff0UL, 10 };
static volatile UInt32 v_sink;

static Boolean w_div32(void *c, UInt32 n)
{
    UInt32 a = v_u32[0], b = v_u32[1], sum = 0;
    (void)c;
    while (n--) sum += a-- / b;
    v_sink = sum;
    return true;
}

#define HEAP_READ_ONLY 0x0001    /* of MemHeapFlags, not in the SDK's headers */

/* The biggest piece of ROM a resource holds, up to `enough`. Resources in ROM are in a heap marked read-only. */
static const UInt8 *romPiece(UInt32 enough, UInt32 *size)
{
    static const UInt8 *found;
    static UInt32 foundSize;
    UInt16 i, databases = DmNumDatabases(0);
    if (foundSize >= enough) {
        *size = foundSize;
        return found;
    }
    for (i = 0; i < databases && foundSize < enough; i++) {
        LocalID id = DmGetDatabase(0, i);
        UInt16 attributes = 0, r, count;
        DmOpenRef db;
        if (!id || DmDatabaseInfo(0, id, 0, &attributes, 0, 0, 0, 0, 0, 0, 0, 0, 0)) continue;
        if (!(attributes & dmHdrAttrResDB) || !(attributes & dmHdrAttrReadOnly)) continue;
        db = DmOpenDatabase(0, id, dmModeReadOnly);
        if (!db) continue;
        count = DmNumResources(db);
        for (r = 0; r < count && foundSize < enough; r++) {
            MemHandle h = DmGetResourceIndex(db, r);
            UInt32 n;
            const UInt8 *p;
            if (!h) continue;
            p = MemHandleLock(h);
            if (p && !(MemHeapFlags(MemPtrHeapID((MemPtr)p)) & HEAP_READ_ONLY)) p = 0;
            n = p ? MemPtrSize((MemPtr)p) : 0;
            MemHandleUnlock(h);
            DmReleaseResource(h);
            if (n > foundSize) {
                /* ROM doesn't move, so it can be read after this. */
                found = p;
                foundSize = n;
            }
        }
        DmCloseDatabase(db);
    }
    *size = foundSize;
    return found;
}

/* An rts somewhere in ROM. Whatever it belongs to, calling it only returns. */
static const void *romReturn(void)
{
    UInt32 size, i, enough;
    for (enough = 4096; enough <= 65536UL; enough *= 2) {
        const UInt16 *p = (const UInt16 *)romPiece(enough, &size);
        if (!p || (UInt32)p & 1) continue;
        for (i = 0; i < size / 2; i++) if (p[i] == 0x4e75) return p + i;
    }
    return 0;
}

static void cpu68k(void)
{
    const void *rom;
    OP("cpu.add", c_add, 256, 0);
    OP("cpu.add16", c_add16, 256, 0);
    OP("cpu.nop", c_nop, 256, 0);
    OP("cpu.logic", c_logic, 256, 0);
    OP("cpu.shift.1", c_shift1, 256, 0);
    OP("cpu.shift.8", c_shift8, 256, 0);
    OP("cpu.shift.63", c_shift63, 64, 0);
    OP("cpu.mulu16.zeros", c_mulu, 256, 0);
    OP("cpu.mulu16.ones", c_mulu, 256, 0xffff);
    OP("cpu.muls16", c_muls, 256, 0x5555);
    OP("cpu.mul32", c_mul32, 32, 0x87654321UL);
    OP("cpu.divu16", c_divu, 128, 0);
    OP("cpu.divs16", c_divs, 128, 0);
    test(own("cpu.div.u32"), 1, "op", 1, 0, w_div32, 0, 0);
    OP("cpu.dbra", c_dbra, 256, 0);
    OP("cpu.branch.taken", c_branch, 64, 0);
    OP("cpu.branch.not", c_nottaken, 256, 0);
    OP("cpu.call", c_call, 64, 0);
    if (onArm) return;
    /* The same call to an rts in RAM and in ROM, so the difference is two words read from ROM. */
    OP("cpu.call.ram", c_callptr, 64, 0);
    rom = romReturn();
    if (rom) OP("cpu.call.rom", c_callptr, 64, (UInt32)rom);
    else skip("cpu.call.rom", 1, "no code found in ROM");
}

static void cpuArm(void)
{
    nativeTest("cpu.add", N_ADD, 1024, 0);
    nativeTest("cpu.logic", N_LOGIC, 1024, 0);
    nativeTest("cpu.shift", N_SHIFT, 1024, 0);
    nativeTest("cpu.mul.small", N_MUL, 1024, 0x55);
    nativeTest("cpu.mul.large", N_MUL, 1024, 0x87654321UL);
    nativeTest("cpu.mull.small", N_MULL, 1024, 0x55);
    nativeTest("cpu.mull.large", N_MULL, 1024, 0x87654321UL);
    nativeTest("cpu.loop", N_LOOP, 1, 0);
    nativeTest("cpu.branch.taken", N_BRANCH, 64, 0);
    nativeTest("cpu.branch.not", N_NOTTAKEN, 256, 0);
    nativeTest("cpu.call", N_CALL, 64, 0);
    nativeCodeTest("cpu.code.4k", 4096);
    nativeCodeTest("cpu.code.8k", 8192);
    nativeCodeTest("cpu.code.16k", 16384);
    nativeCodeTest("cpu.code.32k", 32768UL);
    nativeCodeTest("cpu.code.60k", 61440UL);
}

void runCpu(void)
{
    if (native) cpuArm();
    cpu68k();
}

/* ---- memory ---- */

typedef struct {
    void (*pass)(void *p, UInt32 bytes, UInt32 passes);
    void (*copy)(void *to, const void *from, UInt32 bytes, UInt32 passes);
    UInt8 *p, *from;
    UInt32 bytes;
} Block;

static Boolean w_pass(void *c, UInt32 n)
{
    Block *b = c;
    b->pass(b->p, b->bytes, n);
    return true;
}

static Boolean w_copy(void *c, UInt32 n)
{
    Block *b = c;
    b->copy(b->p, b->from, b->bytes, n);
    return true;
}

static Boolean w_move(void *c, UInt32 n)
{
    Block *b = c;
    while (n--) MemMove(b->p, b->from, b->bytes);
    return true;
}

static Boolean w_set(void *c, UInt32 n)
{
    Block *b = c;
    while (n--) MemSet(b->p, b->bytes, 0x55);
    return true;
}

static Boolean w_compare(void *c, UInt32 n)
{
    Block *b = c;
    while (n--) if (MemCmp(b->p, b->from, b->bytes)) return false;
    return true;
}

static Boolean w_chase(void *c, UInt32 n)
{
    c_chase(n, c);
    return true;
}

/* Each pass has a loop turn for 128 bytes and one of its own. */
static void passTest(const Char *name, void (*pass)(void *, UInt32, UInt32), const void *p, UInt32 bytes)
{
    Block b;
    b.pass = pass;
    b.p = (UInt8 *)p;
    b.bytes = bytes;
    test(own(name), 1, "byte", bytes, bytes / 128 + 1, w_pass, &b, 0);
}

static void copyTest(const Char *name, void (*copy)(void *, const void *, UInt32, UInt32), void *to, const void *from, UInt32 bytes)
{
    Block b;
    b.copy = copy;
    b.p = to;
    b.from = (UInt8 *)from;
    b.bytes = bytes;
    test(own(name), 1, "byte", bytes, bytes / 128 + 1, w_copy, &b, 0);
}

/* A ring through the first long of each 32 bytes, in FrondBench's fixed random order. */
static void ringTest(const Char *name, UInt8 *p, UInt32 count)
{
    UInt32 i, seed = 12345;
    if (stopped) return;
    for (i = 0; i < count; i++) *(UInt32 *)(p + i * 32) = i;
    for (i = count - 1; i > 0; i--) {
        UInt32 t, *a = (UInt32 *)(p + i * 32), *b;
        seed = seed * 1103515245UL + 12345;
        b = (UInt32 *)(p + (seed >> 8) % i * 32);
        t = *a;
        *a = *b;
        *b = t;
    }
    for (i = 0; i < count; i++) {
        UInt32 *a = (UInt32 *)(p + i * 32);
        *a = (UInt32)(p + *a * 32);
    }
    test(own(name), 1, "op", 64, 1, w_chase, p, 0);
}

static void memory68k(UInt8 *a, UInt8 *b, UInt32 size)
{
    const UInt8 *rom;
    UInt32 romSize;
    Block m;
    passTest("mem.read8.4k", c_read8, a, 4096);
    passTest("mem.read16.4k", c_read16, a, 4096);
    passTest("mem.read32.4k", c_read32, a, 4096);
    passTest("mem.readmulti.4k", c_readm, a, 4096);
    passTest("mem.write8.4k", c_write8, a, 4096);
    passTest("mem.write16.4k", c_write16, a, 4096);
    passTest("mem.write32.4k", c_write32, a, 4096);
    passTest("mem.writemulti.4k", c_writem, a, 4096);
    copyTest("mem.copy8.4k", c_copy8, a, b, 4096);
    copyTest("mem.copy16.4k", c_copy16, a, b, 4096);
    copyTest("mem.copy32.4k", c_copy32, a, b, 4096);
    ringTest("mem.latency.4k", a, 4096 / 32);
    if (size >= 32768UL) ringTest("mem.latency.32k", a, 32768UL / 32);
    rom = romPiece(4096, &romSize);
    if (rom && romSize >= 4100) {
        rom += -(UInt32)rom & 3;
        passTest("mem.rom.read8.4k", c_read8, rom, 4096);
        passTest("mem.rom.read16.4k", c_read16, rom, 4096);
        passTest("mem.rom.read32.4k", c_read32, rom, 4096);
        copyTest("mem.rom.copy32.4k", c_copy32, a, rom, 4096);
    } else {
        skip(own("mem.rom.read32.4k"), 1, "no big enough piece of ROM found");
    }
    /* Palm OS's own, whichever processor they are written for. */
    m.p = a;
    m.from = b;
    m.bytes = 4096;
    test("mem.memmove.4k", 1, "byte", 4096, 0, w_move, &m, 0);
    m.bytes = 64;
    test("mem.memmove.64", 1, "call", 1, 0, w_move, &m, 0);
    m.bytes = 4096;
    test("mem.memset.os.4k", 1, "byte", 4096, 0, w_set, &m, 0);
    MemSet(b, 4096, 0x55);
    test("mem.memcmp.4k", 1, "byte", 4096, 0, w_compare, &m, 0);
}

static void nativeMemory(const Char *base, const Char *size, UInt32 op, const void *p, const void *from, UInt32 bytes)
{
    Native n;
    Boolean strides = op == N_READSTRIDE || op == N_WRITESTRIDE, writes = op >= N_WRITE8;
    n.op = op;
    n.block = (UInt32)p;
    n.from = (UInt32)from;
    n.bytes = bytes;
    n.value = 1;
    test(joined(base, size), writes && bytes <= 32768UL ? 2 : 1, strides ? "op" : "byte", strides ? bytes / 32 : bytes, 0,
         w_native, &n, 0);
}

static void nativeRing(const Char *base, const Char *size, UInt8 *p, UInt32 count, UInt32 step)
{
    Native n;
    if (stopped) return;
    callNative(N_RING, count, (UInt32)p, 0, 0, step);
    n.op = N_CHASE;
    n.block = (UInt32)p;
    n.from = n.bytes = n.value = 0;
    test(joined(base, size), 1, "op", 64, 0, w_native, &n, 0);
}

static void nativeWidths(const Char *size, UInt8 *a, UInt8 *b, UInt32 n)
{
    nativeMemory("mem.read8.", size, N_READ8, a, 0, n);
    nativeMemory("mem.read16.", size, N_READ16, a, 0, n);
    nativeMemory("mem.write8.", size, N_WRITE8, a, 0, n);
    nativeMemory("mem.write16.", size, N_WRITE16, a, 0, n);
    nativeMemory("mem.writestride.", size, N_WRITESTRIDE, a, 0, n);
    nativeMemory("mem.readmulti.", size, N_READM, a, 0, n);
    nativeMemory("mem.writemulti.", size, N_WRITEM, a, 0, n);
    nativeMemory("mem.copymulti.", size, N_COPYM, a, b, n);
}

static void memoryArm(UInt8 *a, UInt32 largest)
{
    static const struct { Char text[6]; UInt32 bytes; } sizes[] = {
        { "1k", 1024 }, { "4k", 4096 }, { "8k", 8192 }, { "16k", 16384 }, { "32k", 32768UL }, { "64k", 65536UL },
        { "256k", 262144UL }, { "1m", 1048576UL },
    };
    const UInt8 *rom;
    UInt32 romSize;
    UInt16 i;
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        const Char *s = sizes[i].text;
        UInt32 n = sizes[i].bytes;
        if (n > largest) {
            skip(joined("mem.read32.", s), 1, "not enough free memory");
            continue;
        }
        nativeMemory("mem.read32.", s, N_READ32, a, 0, n);
        nativeMemory("mem.write32.", s, N_WRITE32, a, 0, n);
        nativeMemory("mem.copy32.", s, N_COPY32, a, a + largest, n);
        nativeMemory("mem.readstride.", s, N_READSTRIDE, a, 0, n);
        nativeRing("mem.latency.", s, a, n / 32, 32);
    }
    nativeWidths("4k", a, a + largest, 4096);
    if (largest >= 1048576UL) nativeWidths("1m", a, a + largest, 1048576UL);
    else if (largest >= 262144UL) nativeWidths("256k", a, a + largest, 262144UL);
    /* One line in each of 64 pages: the lines fit any data cache, the pages don't fit a small TLB. */
    if (largest * 2 >= 64 * 4128UL) nativeRing("mem.latency.", "64pages", a, 64, 4128);
    else skip("mem.latency.64pages", 1, "not enough free memory");
    /* Past the data cache, so from the ROM itself. */
    rom = romPiece(49152UL + 32, &romSize);
    if (rom && romSize >= 49152UL + 32) {
        rom += -(UInt32)rom & 31;
        nativeMemory("mem.rom.read32.", "4k", N_READ32, rom, 0, 4096);
        nativeMemory("mem.rom.read32.", "48k", N_READ32, rom, 0, 49152UL);
        nativeMemory("mem.rom.readstride.", "48k", N_READSTRIDE, rom, 0, 49152UL);
    } else {
        skip("mem.rom.read32.48k", 1, "no big enough piece of ROM found");
    }
}

/* Two blocks, and never more than half of what is free. */
void runMemory(void)
{
    UInt32 largest, freeBytes = 0, most = 0;
    UInt8 *all = 0, *a;
    if (stopped) return;
    MemHeapFreeBytes(MemHeapID(0, 0), &freeBytes, &most);
    if (native) {
        for (largest = 1048576UL; largest > 16384 && most / 4 < largest; largest /= 4) ;
        all = MemGluePtrNew(largest * 2 + 32);
        if (all) {
            a = all + (-(UInt32)all & 31);
            MemSet(a, largest * 2, 0x55);
            memoryArm(a, largest);
            MemPtrFree(all);
        } else {
            skip("mem.read32.4k", 1, "not enough free memory");
        }
    }
    largest = most / 2 >= 36864UL + 32 ? 36864UL : 8192;
    all = MemPtrNew(largest + 32);
    if (!all) {
        skip(own("mem.read32.4k"), 1, "not enough free memory");
        return;
    }
    a = all + (-(UInt32)all & 31);
    MemSet(a, largest, 0x55);
    memory68k(a, a + 4096, largest);
    MemPtrFree(all);
}

/* ---- Palm OS ---- */

static Boolean w_tick(void *c, UInt32 n) { (void)c; while (n--) v_sink = TimGetTicks(); return true; }
static Boolean w_strlen(void *c, UInt32 n) { while (n--) v_sink = StrLen(c); return true; }
static Boolean w_feature(void *c, UInt32 n)
{
    UInt32 v;
    (void)c;
    while (n--) FtrGet(sysFtrCreator, sysFtrNumROMVersion, &v);
    return true;
}

static Boolean w_heap(void *c, UInt32 n)
{
    (void)c;
    while (n--) {
        MemPtr p = MemPtrNew(64);
        if (!p) return false;
        MemPtrFree(p);
    }
    return true;
}

static Boolean w_lock(void *c, UInt32 n)
{
    while (n--) {
        MemHandleLock(c);
        MemHandleUnlock(c);
    }
    return true;
}

static Boolean w_event(void *c, UInt32 n)
{
    EventType e;
    while (n-- && !stopped) {
        EvtGetEvent(&e, *(Int32 *)c);
        if (e.eType != nilEvent) handleEvent(&e);
    }
    return true;
}

static Boolean w_post(void *c, UInt32 n)
{
    EventType e;
    (void)c;
    while (n-- && !stopped) {
        MemSet(&e, sizeof e, 0);
        e.eType = firstUserEvent;
        EvtAddEventToQueue(&e);
        EvtGetEvent(&e, 0);
        if (e.eType != nilEvent) handleEvent(&e);
    }
    return true;
}

static Boolean w_delay(void *c, UInt32 n)
{
    while (n--) SysTaskDelay(*(Int32 *)c);
    return true;
}

static Boolean w_nothing(void *c, UInt32 n)
{
    (void)c;
    nativeIn.op = N_NOTHING;
    while (n--) PceNativeCall(native, &nativeIn);
    return true;
}

void runSystem(void)
{
    Int32 ticks = 0;
    MemHandle h;
    test("sys.call.tick", 1, "call", 1, 0, w_tick, 0, 0);
    test("sys.call.strlen", 1, "call", 1, 0, w_strlen, "FrondBench", 0);
    test("sys.call.feature", 1, "call", 1, 0, w_feature, 0, 0);
    test("sys.heap.64", 1, "call", 1, 0, w_heap, 0, 0);
    h = MemHandleNew(64);
    if (h) {
        test("sys.handle.lock", 1, "call", 1, 0, w_lock, h, 0);
        MemHandleFree(h);
    }
    test("sys.event.none", 1, "call", 1, 0, w_event, &ticks, 0);
    test("sys.event.post", 1, "event", 1, 0, w_post, 0, 0);
    ticks = 1;
    test("sys.event.wait1", 1, "call", 1, 0, w_event, &ticks, 0);
    test("sys.delay1", 1, "call", 1, 0, w_delay, &ticks, 0);
    ticks = 10;
    test("sys.delay10", 1, "call", 1, 0, w_delay, &ticks, 0);
    if (native) test("sys.call.native", 1, "call", 1, 0, w_nothing, 0, 0);
}

/* ---- the screen ---- */

typedef struct {
    WinHandle display, source;
    Coord width, height;         /* of the screen */
    Coord w, h;                  /* of one operation */
    UInt32 count;
    Char with[12];               /* its depth, as the work of all drawing depends on it */
} Screen;

/* Small operations step across the screen, each at an even place. */
static void place(Screen *s, Coord *x, Coord *y)
{
    UInt32 n = s->count++;
    UInt16 across = (UInt16)((s->width - 16) / s->w), down = (UInt16)((s->height - 16) / s->h);
    if (s->w == s->width) {
        *x = *y = 0;
        return;
    }
    *x = (Coord)((UInt16)(n % across) * s->w);
    *y = (Coord)((UInt16)(n / across % down) * s->h);
}

static Boolean w_fill(void *c, UInt32 n)
{
    Screen *s = c;
    RectangleType r;
    while (n--) {
        Coord x, y;
        place(s, &x, &y);
        RctSetRectangle(&r, x, y, s->w, s->h);
        if (n & 1) WinDrawRectangle(&r, 0);
        else WinEraseRectangle(&r, 0);
    }
    return true;
}

static Boolean w_blit(void *c, UInt32 n)
{
    Screen *s = c;
    RectangleType r;
    RctSetRectangle(&r, 0, 0, s->w, s->h);
    while (n--) {
        Coord x, y;
        place(s, &x, &y);
        WinCopyRectangle(s->source, s->display, &r, x, y, winPaint);
    }
    return true;
}

/* The whole screen up 8 lines, or a small piece from one place to another. */
static Boolean w_scroll(void *c, UInt32 n)
{
    Screen *s = c;
    RectangleType r, empty;
    while (n--) {
        Coord x, y;
        place(s, &x, &y);
        RctSetRectangle(&r, x, y, s->w, s->h);
        if (s->w == s->width) WinScrollRectangle(&r, winUp, 8, &empty);
        else WinCopyRectangle(s->display, s->display, &r, x + 8, y + 8, winPaint);
    }
    return true;
}

#define LINE "The quick brown fox jumps"
#define LINE_LENGTH 25

static Boolean w_text(void *c, UInt32 n)
{
    Screen *s = c;
    while (n--) WinDrawChars(LINE, LINE_LENGTH, 0, (Coord)((UInt16)(s->count++ % (UInt16)(s->height / s->h)) * s->h));
    return true;
}

static Boolean w_pixel(void *c, UInt32 n)
{
    Screen *s = c;
    while (n--) WinDrawPixel((Coord)((UInt16)n % (UInt16)s->width), 5);
    return true;
}

static Boolean w_window(void *c, UInt32 n)
{
    (void)c;
    while (n--) {
        Err error;
        WinHandle w = WinCreateOffscreenWindow(32, 32, screenFormat, &error);
        if (!w) return false;
        WinDeleteWindow(w, false);
    }
    return true;
}

static void drawTest(const Char *name, Screen *s, Coord w, Coord h, Work work)
{
    s->w = w;
    s->h = h;
    s->count = 0;
    test(name, 1, "pixel", (UInt32)w * h, 0, work, s, s->with);
}

static void bothSizes(const Char *base, Screen *s, Work work)
{
    drawTest(joined(base, ".full"), s, s->width, s->height, work);
    drawTest(joined(base, ".32x32"), s, 32, 32, work);
}

/* Only the characters are drawn. ../frondbench-ce's screen.text also fills the rest of the row. */
static void textTest(const Char *name, Screen *s)
{
    s->w = s->width;
    s->h = FntLineHeight();
    s->count = 0;
    test(name, 1, "char", LINE_LENGTH, 0, w_text, s, s->with);
}

/* Adds up a row of the screen's memory. */
static UInt32 rowSum(const UInt8 *row, UInt16 bytes)
{
    UInt32 sum = 0;
    while (bytes--) sum = sum * 31 + *row++;
    return sum;
}

/*
 * Writes over the screen's memory once drawing with Palm OS has changed its first, middle and last row, so it's surely
 * the screen. What was there is put back, as a wide screen also shows things that aren't this app's. The size is rounded
 * down to whole turns of the loops. These are per byte, so screens of any depth compare.
 */
static void directTests(Screen *s)
{
    BitmapType *bitmap = WinGetBitmap(s->display);
    RectangleType all;
    Coord width = 0, height = 0;
    UInt16 rowBytes = 0, depth;
    UInt32 bytes, erased[3], i;
    UInt8 *p, *before;
    Boolean same = true;
    Char text[60];
    if (stopped) return;
    if (!bitmap) {
        skip("screen.memory", 1, "no way to the screen's memory");
        return;
    }
    BmpGlueGetDimensions(bitmap, &width, &height, &rowBytes);
    depth = BmpGlueGetBitDepth(bitmap);
    p = (UInt8 *)BmpGetBits(bitmap);
    bytes = (UInt32)rowBytes * (UInt16)height;
    StrPrintF(text, "width=%d height=%d depth=%u pitch=%u", width, height, depth, rowBytes);
    info("screen.memory", text);
    if (!p || (UInt32)p & (onArm ? 3 : 1) || !depth || bytes < 1024 || bytes > 400000UL) {
        skip("screen.memory", 1, "its layout isn't known");
        return;
    }
    RctSetRectangle(&all, 0, 0, s->width, s->height);
    WinEraseRectangle(&all, 0);
    for (i = 0; i < 3; i++) erased[i] = rowSum(p + (UInt32)rowBytes * ((height - 1) * i / 2), rowBytes);
    WinDrawRectangle(&all, 0);
    for (i = 0; i < 3; i++) if (rowSum(p + (UInt32)rowBytes * ((height - 1) * i / 2), rowBytes) == erased[i]) same = false;
    if (!same) {
        skip("screen.memory", 1, "drawing doesn't show in all of its memory");
        return;
    }
    bytes &= ~127UL;
    before = MemPtrNew(bytes);
    if (before) MemMove(before, p, bytes);
    else if (width > s->width) {
        skip("screen.memory", 1, "not enough free memory");
        return;
    }
    if (native) {
        Native n;
        n.block = (UInt32)p;
        n.from = n.value = 0;
        n.bytes = bytes;
        n.op = N_WRITE32;
        test("screen.memory.write32", 1, "byte", bytes, 0, w_native, &n, 0);
        n.op = N_WRITE16;
        test("screen.memory.write16", 1, "byte", bytes, 0, w_native, &n, 0);
        n.op = N_READ32;
        test("screen.memory.read32", 1, "byte", bytes, 0, w_native, &n, 0);
    } else {
        Block b;
        b.p = (UInt8 *)p;
        b.bytes = bytes;
        b.pass = c_write32;
        test("screen.memory.write32", 1, "byte", bytes, bytes / 128 + 1, w_pass, &b, 0);
        b.pass = c_write16;
        test("screen.memory.write16", 1, "byte", bytes, bytes / 128 + 1, w_pass, &b, 0);
        b.pass = c_write8;
        test("screen.memory.write8", 1, "byte", bytes, bytes / 128 + 1, w_pass, &b, 0);
        b.pass = c_read32;
        test("screen.memory.read32", 1, "byte", bytes, bytes / 128 + 1, w_pass, &b, 0);
    }
    if (before) {
        MemMove(p, before, bytes);
        MemPtrFree(before);
    }
}

void runScreen(void)
{
    Screen s;
    UInt32 version = 0, width = 0, height = 0, depth = 0;
    WinHandle old = WinGetDrawWindow();
    Boolean native2 = false;
    Boolean colour = false;
    RectangleType r;
    UInt16 coordinates = 0;
    Err error;
    Char text[60];
    FontID font;
    Int16 i;
    if (stopped) return;
    MemSet(&s, sizeof s, 0);
    s.display = WinGetDisplayWindow();
    WinSetDrawWindow(s.display);
    font = FntSetFont(stdFont);
    /* One coordinate for each pixel, where Palm OS can. */
    FtrGet(sysFtrCreator, sysFtrNumWinVersion, &version);
    if (version >= 4) {
        coordinates = WinSetCoordinateSystem(kCoordinatesNative);
        native2 = true;
    }
    WinGetDisplayExtent(&s.width, &s.height);
    WinScreenMode(winScreenModeGet, &width, &height, &depth, &colour);
    StrPrintF(text, "width=%d height=%d depth=%lu", s.width, s.height, depth);
    info("screen", text);
    StrPrintF(s.with, "depth=%lu", depth);
    infoNumber("screen.text_height", FntLineHeight());

    bothSizes("screen.fill", &s, w_fill);
    s.source = WinCreateOffscreenWindow(s.width, s.height, screenFormat, &error);
    if (s.source) {
        WinSetDrawWindow(s.source);
        RctSetRectangle(&r, 0, 0, s.width, s.height);
        WinEraseRectangle(&r, 0);
        for (i = 0; i < 8; i++) {
            RctSetRectangle(&r, (Coord)(i * (s.width / 8)), 0, (Coord)(s.width / 16), s.height);
            WinDrawRectangle(&r, 0);
        }
        WinSetDrawWindow(s.display);
        bothSizes("screen.blit", &s, w_blit);
    } else {
        skip("screen.blit.full", 1, "not enough memory");
    }
    bothSizes("screen.move", &s, w_scroll);
    textTest("screen.chars", &s);
    s.w = s.width;
    test("screen.pixel", 1, "call", 1, 0, w_pixel, &s, s.with);
    if (s.source) {
        /* The same drawing into memory. */
        WinSetDrawWindow(s.source);
        bothSizes("window.fill", &s, w_fill);
        textTest("window.chars", &s);
        WinSetDrawWindow(s.display);
        WinDeleteWindow(s.source, false);
    }
    test("window.create.32x32", 1, "call", 1, 0, w_window, 0, s.with);
    directTests(&s);

    RctSetRectangle(&r, 0, 0, s.width, s.height);
    WinEraseRectangle(&r, 0);
    if (native2) WinSetCoordinateSystem(coordinates);
    FntSetFont(font);
    WinSetDrawWindow(old);
}
