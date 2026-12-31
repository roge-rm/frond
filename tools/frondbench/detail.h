/*
 * The detailed run: one test for each cost, so a real device and Frond can be compared. The results format is the one
 * in ../frondbench-ce/bench.h, and a test has the same name as there when its work is the same.
 *
 * cpu.*, mem.*     The device's own processor. On a 68k these are cpu-68k.S, with the time of the loop taken off. On
 *                  Palm OS 5 they are ../frondbench-ce/cpu-arm.S, called through PceNativeCall.
 * pace.*           The 68k loops on Palm OS 5, so the time of its 68k emulation.
 * Anything else    Calls to Palm OS from 68k code.
 *
 * cpu.div16 has a move.l in front of each divide. cpu.shift.N moves by N places. *.zeros and *.ones are the bits in the
 * number multiplied by.
 */
#ifndef FRONDBENCH_DETAIL_H
#define FRONDBENCH_DETAIL_H

#include <PalmOS.h>

#define appCreator 'FBnc'
#define versionText "1.2"
#define tempName "FrondBenchTemp"
#define tempType 'TEMP'
#define lineLength 40

typedef unsigned long long UInt64;

/* frondbench.c */
void showLine(Int16 row, const Char *text);

/* detail.c */
typedef Boolean (*Work)(void *context, UInt32 loops);
extern Boolean stopped;          /* by a tap or because another app was opened */
extern Boolean onArm;            /* Palm OS 5 */
extern UInt32 tickUs;
Boolean runDetailed(void);       /* true when the app has to quit */
void cleanUp(void);              /* deletes what a cut-off run left */
void poll(void);                 /* looks at the waiting events. Never while timing. */
void handleEvent(EventType *event);
void info(const Char *key, const Char *text);
void infoNumber(const Char *key, UInt32 n);
void value(const Char *name, UInt32 low, UInt32 mid, UInt32 high, const Char *unit);
void skip(const Char *name, UInt16 version, const Char *reason);
/*
 * Three passes of as many loops as take about a fifth of a second. A loop is `units` of work, and `turns` 68k loop
 * instructions whose time is taken off. Returns nanoseconds a unit times 100, 0 if skipped.
 */
UInt32 test(const Char *name, UInt16 version, const Char *unit, UInt32 units, UInt32 turns, Work work, void *context, const Char *with);
/* Three passes of fixed work, or one if it's slow. prepare may be 0 and isn't timed. */
void testFixed(const Char *name, const Char *unit, UInt32 units, Work prepare, Work work, void *context, const Char *with);
UInt32 waitTick(UInt32 *polls);
void setLoopCost(UInt32 ns100);
const Char *joined(const Char *a, const Char *b);
void part(const Char *name);     /* the end of a part, and how long it took by both clocks */
void showPart(const Char *name);
void saveSoFar(void);

/* tests.c */
void runClocks(void);
void runCpu(void);
void runMemory(void);
void runSystem(void);
void runScreen(void);
void openNative(void);
void closeNative(void);
void clockSpeed(const Char *name);

/* store.c */
#define maxCards 3
typedef struct {
    UInt16 volume;
    Char tag[8];                 /* card, card2... */
} Card;
extern Card cards[maxCards];
extern Int16 cardCount;
#define IN_CARDS __attribute__((section("cardtest")))
void findCards(void) IN_CARDS;
extern const Char *dbName;      /* of the test database, 0 when other apps have all the names */
void pickDatabase(void);         /* deletes what a cut-off run left and sets dbName */
void cleanDatabase(void);
void cleanCards(void) IN_CARDS;
void runDatabase(void);
void runCards(void) IN_CARDS;

/* cpu-68k.S. How much one loop does is on the right. */
#define IN_CPU68K __attribute__((section("cpu68k")))
void c_loop(UInt32 loops) IN_CPU68K;                   /* 1 */
void c_add(UInt32 loops) IN_CPU68K;                    /* 256 */
void c_add16(UInt32 loops) IN_CPU68K;                  /* 256 */
void c_nop(UInt32 loops) IN_CPU68K;                    /* 256 */
void c_logic(UInt32 loops) IN_CPU68K;                  /* 256 */
void c_shift1(UInt32 loops) IN_CPU68K;                 /* 256 */
void c_shift8(UInt32 loops) IN_CPU68K;                 /* 256 */
void c_shift63(UInt32 loops) IN_CPU68K;                /* 64 */
void c_mulu(UInt32 loops, UInt32 by) IN_CPU68K;        /* 256 */
void c_muls(UInt32 loops, UInt32 by) IN_CPU68K;        /* 256 */
void c_mul32(UInt32 loops, UInt32 by) IN_CPU68K;       /* 32 */
void c_divu(UInt32 loops) IN_CPU68K;                   /* 128 */
void c_divs(UInt32 loops) IN_CPU68K;                   /* 128 */
void c_dbra(UInt32 loops) IN_CPU68K;                   /* 256 */
void c_branch(UInt32 loops) IN_CPU68K;                 /* 64 */
void c_nottaken(UInt32 loops) IN_CPU68K;               /* 256 */
void c_call(UInt32 loops) IN_CPU68K;                   /* 64 */
void c_callptr(UInt32 loops, const void *to) IN_CPU68K;    /* 64 */
void c_read8(void *p, UInt32 bytes, UInt32 passes) IN_CPU68K;   /* bytes is a multiple of 128 for all of these */
void c_read16(void *p, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_read32(void *p, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_readm(void *p, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_write8(void *p, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_write16(void *p, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_write32(void *p, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_writem(void *p, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_copy8(void *to, const void *from, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_copy16(void *to, const void *from, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_copy32(void *to, const void *from, UInt32 bytes, UInt32 passes) IN_CPU68K;
void c_chase(UInt32 loops, void *start) IN_CPU68K;     /* 64 */

#endif
