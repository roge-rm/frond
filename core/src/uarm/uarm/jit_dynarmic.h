// dynarmic JIT for ordinary guest code (trial, FROND_DYNARMIC builds only).
// The JIT holds no guest state between runs: CPU.cpp passes the registers and CPSR in
// and takes them back after every run. Each CPU has one JIT per privilege level; jitRun
// picks by cpuJitPrivileged, and the other calls here go to both.
#ifndef _JIT_DYNARMIC_H_
#define _JIT_DYNARMIC_H_

#include <cstddef>
#include <cstdint>

struct ArmCpu;
struct FrondJit;
struct Pxa270wmmx;

enum FrondJitStop {
    FROND_JIT_BUDGET,     // ran out of cycles, or the privilege changed
    FROND_JIT_INTERPRET,  // regs[15] is an instruction the interpreter has to run, or one
                          // whose unaligned data access the JIT refused
    FROND_JIT_HALT,       // a callback set the slow path
    FROND_JIT_FAULT,      // a data access faulted; the guest state is not exact
    FROND_JIT_COLD,       // regs[15] starts code not compiled yet, for the interpreter to run
                          // up to its next taken branch
    FROND_JIT_ABORT,      // regs[15] is a load or store whose access failed after it ran in
                          // the JIT up to there; the CPU takes the data abort jitLastAbort
                          // gives without running it again
    FROND_JIT_QUEUED,     // PXA270 async compilation pending, with a longer branch retry budget
    FROND_JIT_TAIL,       // the run stopped where its block no longer fit the budget: the interpreter
                          // runs the rest of it
};

// The failed access behind FROND_JIT_ABORT: its address, fault status, size in bytes and
// direction.
struct FrondJitAbort {
    uint32_t addr;
    uint8_t fsr, size;
    bool write;
};

FrondJit *jitCreate(ArmCpu *cpu, bool singleStep);
FrondJit *jitCreate(ArmCpu *cpu, bool singleStep, bool arm926Blocks);
// The Treo 650 needs a timer check at every instruction during boot. Zero uses the usual limit.
uint32_t cpuJitTreoBlockLimit(const ArmCpu *cpu);
// Sync mode for JITs made after this: each block is compiled where it was asked for, on the
// compile thread with the guest thread waiting, so Fast runs repeat exactly (FROND_JIT_SYNC=1
// does the same). Without it, blocks compile in the background and runs don't repeat.
void jitSetSync(bool sync);
// A board's own hot count (times a block's start is reached before it's compiled), in place of
// kHot. FROND_JIT_HOT and the single-step JIT keep theirs.
void jitSetHot(FrondJit *jit, uint32_t hot);
// PXA270 boards running Linux (the SL-C3000): user code is kept by TTB, so a process switch keeps the
// other processes' blocks. FROND_JIT_TTB_TAGS=0 turns it off, for measuring.
void jitSetTtbTags(FrondJit *jit, bool on);
void jitExecutionCounts(const FrondJit* jit, uint64_t* blocks, uint64_t* instructions);
void jitSetExecutionCounts(FrondJit* jit, uint64_t blocks, uint64_t instructions);
void jitDestroy(FrondJit *jit);
// Drops the code and makes the levels again, for a change to what their dynarmic configs read (late charges).
void jitRemakeLevels(FrondJit *jit);
// From a callback: the run ends at the next link, or carries on when none is running.
void jitEndRun(FrondJit *jit);
const FrondJitAbort &jitLastAbort(const FrondJit *jit);
// The first access the last run refused without a fault status (an ARM920T lean path exit), or null. The run
// stopped at its instruction (FROND_JIT_INTERPRET) without running it.
const FrondJitAbort *jitLastRefused(const FrondJit *jit);
// Runs up to about cycles clocks, each instruction charged its cost model cost (1 with the model
// off, 1 when its condition fails). Returns the clocks run, at most
// cycles - 1 + jitMaxUnchecked(jit) x the largest instruction cost for cycles >= 1.
uint32_t jitRun(FrondJit *jit, uint32_t *regs, uint32_t &cpsr, uint32_t cycles, int &stop);
// Taken branches before a FROND_JIT_QUEUED retry.
unsigned jitQueuedBranches(const FrondJit *jit);
// The instructions the last jitRun ran, a Thumb pair counted 2 (ARM920T); its clocks elsewhere.
bool jitArm926Plain(uint32_t word, bool thumb, uint32_t pc);
const uint32_t* cpuArm926JitLine(ArmCpu*, uint32_t va);
bool cpuArm926JitWord(ArmCpu*, uint32_t va, uint32_t* word);
bool cpuArm926JitPrimeLine(ArmCpu*, uint32_t pc);
bool cpuArm926JitPlain(uint32_t word);
bool cpuArm926JitBlockWord(uint32_t word, bool cacheRuns);
bool cpuArm926JitCacheRuns();
bool cpuArm1136JitPlain(uint32_t word, bool thumb, uint32_t pc);
bool cpuArm1136CallStopAt(const ArmCpu* cpu, uint32_t pc, bool thumb);
uint32_t cpuArm1136JitKernelStep(ArmCpu* cpu, uint32_t* regs, uint32_t& cpsr, uint32_t word);
bool cpuArm1136JitLine(ArmCpu* cpu, uint32_t va, uint32_t* words);
bool cpuArm1136JitMemory(ArmCpu* cpu, uint32_t va, unsigned size, void* data, bool write);
void jitArm1136Context(FrondJit* jit, uint32_t fetchKey);
void jitArm1136DropSlot(void* jit, unsigned slot);
uint8_t* cpuArm1136DataPage(ArmCpu* cpu, uint32_t va, bool write, unsigned& slot);
bool cpuArm1136FetchLine(ArmCpu* cpu, uint32_t pc, bool thumb);
bool cpuArm926JitMemory(ArmCpu*, uint32_t va, unsigned size, void* data, bool write);
namespace Dynarmic::A32 { struct FrondArm926ReadLine; }
using FrondArm926ReadLine = Dynarmic::A32::FrondArm926ReadLine;
bool cpuArm926JitRead(ArmCpu*, uint32_t va, unsigned size, void* data, FrondArm926ReadLine*, uint64_t* hits);
bool cpuArm926JitWrite(ArmCpu*, uint32_t va, unsigned size, void* data, FrondArm926ReadLine*);
void jitArm926Context(FrondJit*, uint32_t tlbWrites, uint32_t permGen, uint32_t pid, uint32_t dataControl);
void jitArm926GuestInvalidate(FrondJit*, uint32_t mva, uint32_t size);
uint32_t jitArm926Run(FrondJit*, uint32_t* regs, uint32_t& cpsr, uint32_t cycles,
                       uint32_t line, const uint32_t* words);
uint32_t jitLastInstructions(const FrondJit *jit);
// Whether the last jitRun ended with FROND_JIT_BUDGET at a privilege change (an exception return, MSR CPSR or
// SWI), with the CPU now at the other level.
bool jitLastSwitched(const FrondJit *jit);
// ARM920T: FCSE PID tags handed out since the last restart, and the restarts (every tag taken, code dropped).
unsigned jitPidTags(const FrondJit *jit, uint64_t *restarts);
// Most instructions generated code runs between two budget checks: no block is longer and
// every link checks. 0 means no limit (FROND_JIT_MAX_UNCHECKED=0, for measuring only).
uint32_t jitMaxUnchecked(const FrondJit *jit);
// Inside jitRun, from a memory read callback: the cycles the run has charged so far, its
// finished blocks (a block's cycles count at its end).
uint32_t jitRanNow(const FrondJit *jit);
// jitRanNow plus, inside a memory callback, the current block's cycles through the accessing instruction:
// the interpreter's clock for that access.
uint32_t jitRanThroughNow(const FrondJit *jit);
// The same in instructions (ARM920T ticks' low half; clocks elsewhere).
uint32_t jitRanInstructionsNow(const FrondJit *jit);
// MRC and MCR p15 c3 (domain access control) run in privileged mode from generated code, in
// every JIT so far (tests).
uint64_t jitDomainCalls();
// MSR CPSRs the in-place check sent to the interpreter, in every JIT so far (tests).
uint64_t jitPsrInterprets();
// ARM920T kernel words run in generated code (cpuJitKernelOps), all JITs: MSR CPSRs the in-place check turned
// down or the callback took, and FCSE PID writes and TLB invalidates (tests).
void jitKernelCalls(uint64_t *psr, uint64_t *cp15);
// XScale WinCE coprocessor words run in generated code (jitCpSlotWordXscaleCe), all JITs (tests and stats).
uint64_t jitXscaleCeCalls();
// XScale WinCE MSR CPSRs run in place and LDM^s with PC run in generated code (cpuSetJitXscaleKernelOps), all JITs.
uint64_t jitXscaleMsrCalls();
uint64_t jitXscaleLdmCalls();
// ARM920T FCSE PID writes and ARM920T and XScale TLB invalidates whose run went on (Env::PidInRun,
// Env::TlbFlushInRun), all JITs.
uint64_t jitPidWritesInRun();
uint64_t jitTlbFlushesInRun();
// ARM920T data and prefetch aborts the CPU took right after a run instead of leaving them to the step
// (cpuArm920RunJit), all JITs: noted by the CPU, read by tests.
void jitNoteAbortTaken(bool fetch);
// FROND_JIT_STATS counts of the interpreter exits (jit_kernel_stats.h): the clocks of each cycle call, each exit's word
// before and after it, and what followed (JitKernelStats::Outcome).
struct JitKernelNote;
bool jitKernelStatsOn();
void jitKernelNoteClocks(uint64_t clocks, uint32_t coreKHz);
int jitKernelNoteWord(const JitKernelNote &before, const JitKernelNote &after, bool waiting, bool first);
void jitKernelNoteOutcome(int cls, int outcome);
void jitAbortsTaken(uint64_t *data, uint64_t *fetch);
// ARM920T code page entries given their store word mask (frond_write_words), the store callbacks and the stores
// that dropped translated code, all JITs (tests).
void jitStoreWordStats(uint64_t *maps, uint64_t *writes, uint64_t *codeDrops);
// XScale read-only entries given a store word mask behind the cost hint (frond_hint_write_words), all JITs (tests).
uint64_t jitHintWordMaps();
// Cost hint page drops that walked the line entries and those that didn't, MapHintWords' refused stores and the
// stores it skipped for a page marked refused, all JITs (tests).
void jitHintDropStats(uint64_t *walks, uint64_t *skips, uint64_t *refusals, uint64_t *refusalSkips);
// Runs that left a block at a failed access (a guest abort or a refused access), all JITs.
uint64_t jitFaultExits();
// Blocks translated so far, every JIT in the process.
uint64_t jitTranslated();
// Blocks translated at 32 MB and up so far, every JIT in the process (tests).
uint64_t jitHighTranslated();
// Shared high code (FROND_JIT_SHARED_HIGH) for JITs made from now on (tests); returns the setting before.
bool jitSetSharedHigh(bool on);
// Memory read and write callbacks, all JITs (tests).
uint64_t jitMemoryCallbacks();
// Whether JITs made from now on check the data cache hint (cpuJitCostHint) when memory is charged.
// Without it every load and store goes to the callbacks then (tests). On by default.
void jitSetCostHint(bool on);
// Compile thread counts (A32::Jit::GetCompileStats): stale, ahead compiled, ahead used.
void jitCompileCounts(const FrondJit *jit, uint64_t *stale, uint64_t *aheadCompiled, uint64_t *aheadUsed);
// Code cache size in bytes for JITs made after this (tests); 0 for the default.
void jitSetCodeCacheSize(size_t bytes);
// Whole code cache clears so far, asked for or for lack of space, both privilege levels.
uint64_t jitCacheClears(const FrondJit *jit);
// Translated code is dropped when the RAM it came from is written (jitCodeWritten) or its
// mapping changes, so the guest's I-cache invalidations only matter for code from pages
// writes can't be seen on.
void jitInvalidate(FrondJit *jit, uint32_t va, uint32_t size);
// pc is the guest instruction being run when it was asked for, for the stats.
void jitGuestInvalidateAll(FrondJit *jit, uint32_t pc);
// Host side changes (reset, session load, PACE and peephole patching): drops everything.
void jitClear(FrondJit *jit);
// Whether the XScale JIT is in its FCSE mode (PID-tagged blocks, from the guest's first nonzero PID).
bool jitXscaleFcse(const FrondJit *jit);
// Count CPAR writes and changes to iWMMXt permissions.
void jitCparWritten(bool changed);
// For tests: whether the iWMMXt slot gives a callback for the ARM word (CDP, MCR, MRC, MCRR,
// MRRC, LDC or STC on coprocessor 0 or 1), as it would when dynarmic compiles it.
bool jitWmmxCompiles(FrondJit *jit, uint32_t word);
// A store to [offset, offset + size) of a flagged line of the RAM page at hostPage: drops the blocks
// whose code it overlaps. The page's flags are set again from the code left before the next run
// (cpuJitSetCodeLines). False if the JIT holds no code from the page.
bool jitCodeWritten(FrondJit *jit, uint8_t *hostPage, uint32_t offset, uint32_t size);
// ARM920T Fast blocks: a store to [pa, pa + size) on a marked line of a RAM page code was translated
// from. The same, by physical page. data: the bytes being stored while the page still holds the old ones,
// or null.
void jitCodeWrittenPa(FrondJit *jit, uint32_t pa, uint32_t size, const void *data = nullptr);
// Stores that changed a table word a kept page entry's walk read, over every JIT so far.
uint64_t jitKeepStoreDrops();
// Code pages dropped for a changed mapping, over every JIT so far.
uint64_t jitMapDrops();
// PXA270 TTB tags taken back from the least recently run TTB (jitSetTtbTags).
uint64_t jitTtbEvicts();
uint64_t jitPageResumes();
// ARM920T FCSE page guard exits, and parked pages resumed without one (by the store that put their entry back or
// their PID's return) or kept live by the word hide (their entry put back as it was), all JITs (tests).
void jitPageGuardStats(uint64_t *guardExits, uint64_t *parkedResumes);
// Word hide: entries hidden by slot clears and shown again, and the code side's hides, put-backs as the copy held
// and stale-copy checks, CheckHidden's gated pages and the pages parked ones resumed at their word's restore (both
// levels, all JITs; tests).
struct JitWordHideStats {
    uint64_t hidden, shown, codeHides, codeBacks, codeSyncs, codeGates, fillResumes;
};
JitWordHideStats jitWordHideStats();
// Sends stores to the RAM pages in [host, host + size) back through the callbacks.
void jitArm1136ReservePage(FrondJit* jit, uint8_t* host);
void jitWriteProtect(FrondJit *jit, const uint8_t *host, uint32_t size);
// The same for the one RAM page at hostPage, after a line of it was flagged.
void jitWriteProtectPage(FrondJit *jit, uint8_t *hostPage);

// Provided by CPU.cpp for the JIT's callbacks. Accesses use the current privilege. On a
// guest fault they return false with *fsr set; an access not aligned to its size is
// refused without trying it, with *fsr 0, for the interpreter.
bool cpuJitRead(ArmCpu *cpu, uint32_t va, unsigned size, void *buf, uint_fast8_t *fsr);
bool cpuJitWrite(ArmCpu *cpu, uint32_t va, unsigned size, const void *buf, uint_fast8_t *fsr);
// A device page noted by an earlier callback: the access goes straight to its handler, with its
// result in *ok. 1 if it did, 2 if it did and cpuJitPageGen no longer gives gen, 0 for anything
// else, which takes cpuJitRead or cpuJitWrite.
int cpuJitIoRead(ArmCpu *cpu, uint32_t va, unsigned size, void *buf, bool *ok, uint64_t gen);
int cpuJitIoWrite(ArmCpu *cpu, uint32_t va, unsigned size, const void *buf, bool *ok, uint64_t gen);
// ARM920T Fast blocks: a store to a page an earlier one sent to the lean write callback. 1 taken, -1 refused (an exit
// with no fault), 0 for cpuJitWrite. ranNow is jitRanNow's count.
int cpuJitLeanDeviceWrite(ArmCpu *cpu, uint32_t va, unsigned size, uint32_t value, uint32_t ranNow);
bool cpuJitCodePageWrite(ArmCpu *cpu, uint32_t va, unsigned size, uint32_t value);
// ARM920T Fast blocks: right after cpuJitCodePageWrite took a store at va, the store word mask (16 u64, a bit per
// 4-byte word) of its RAM page, when host is that page: the words translated code or the lean path's decoded lines
// came from and the page table words the JIT watches, kept up to date in place while the JIT lives. Also right after
// a store through the slow path to a page whose 1 KB subpages don't all take stores in this mode, with those subpages'
// words set too. Null otherwise.
const uint64_t *cpuJitStoreWords(ArmCpu *cpu, uint32_t va, const uint8_t *host);
bool cpuJitFetch(ArmCpu *cpu, uint32_t va, uint32_t *word);
// ARM920T Fast blocks: as cpuJitFetch, at an MVA (no FCSE relocation). False on other cores.
bool cpuJitFetchMva(ArmCpu *cpu, uint32_t mva, uint32_t *word);
// ARM920T Fast blocks: the word at a physical address in RAM or ROM, whatever maps it.
bool cpuJitFetchPa(ArmCpu *cpu, uint32_t pa, uint32_t *word);
// While on, cpuJitFetch reads only RAM and ROM; a fetch from anything else fails and is
// noted for cpuJitRefused (turning it on clears that). For code compiled ahead, which the
// guest may never run, so no device sees a read the guest didn't make.
void cpuJitMemoryOnly(ArmCpu *cpu, bool on);
// Code fetches walk the page tables without filling the TLB until turned off (host-timed code checks).
void cpuJitFetchNoFill(ArmCpu *cpu, bool on);
bool cpuJitRefused(const ArmCpu *cpu);
// Whether the JIT may run the instruction at pc (word is the aligned word holding it).
bool cpuJitPlain(ArmCpu *cpu, uint32_t pc, uint32_t word, bool thumb);
// WinCE slot HLE (wince_hle.h): the slot routine whose head is at pc when Fast may run it natively, 0 for none;
// the host address of an instruction word (ARM920T Fast blocks), valid to the end of its 4 KB page; the calls run
// natively since start (clears, of those with nothing to clear, restores) and those that ran the real code.
int cpuJitWinceHleHead(ArmCpu *cpu, uint32_t pc, uint32_t word);
// Whether pc is the head of one of the LZX decoder's loops that Fast runs natively, how often it did, the instructions
// those stood for and how often it left them to the guest's code.
bool cpuJitLzxHead(ArmCpu *cpu, uint32_t pc);
void jitLzxHleCalls(uint64_t *calls, uint64_t *instructions, uint64_t *fallbacks);
const uint8_t *cpuJitHostWords(ArmCpu *cpu, uint32_t va, uint32_t *pa = nullptr);  // pa: its physical address
// Whether a word store at va now would land in plain memory with no abort (ARM920T Fast blocks); the physical
// address the code map and jitCodeWrittenPa use for pa (RAM mirrors folded to their first copy).
bool cpuJitStoreAllowed(ArmCpu *cpu, uint32_t va);
uint32_t cpuJitFoldPa(const ArmCpu *cpu, uint32_t pa);
void jitWinceHleCalls(uint64_t *clears, uint64_t *empty, uint64_t *restores, uint64_t *fallbacks);
// Data aborts whose handler and slot restore Fast ran natively (wince_hle.h, every kernel in kKernels).
uint64_t jitWinceHleAborts();
// WinCE API trap prefetch aborts taken inside Fast runs (FROND_WINCE_API).
uint64_t jitWinceTrapAborts();
// Data aborts of generated code taken inside the run (Env::AbortInRun): all of them, those whose handler and slot
// restore ran there with the access tried again, and those that ended the run at the vector.
void jitWinceDataAbortsInRun(uint64_t *taken, uint64_t *restored, uint64_t *ended);
// The slot cache's filled entries stashed by the HLE's clear, put back by its restore and dropped as changed.
void jitWinceSlotCache(uint64_t *stashed, uint64_t *unstashed, uint64_t *misses);
// WinCE slot gates: code pages the slot HLE's clear suspended, those its restore resumed and those it left.
void jitWinceSlotGates(uint64_t *gated, uint64_t *resumed, uint64_t *misses);
// Host address of the readable RAM or ROM page holding va, or null.
uint8_t *cpuJitReadPage(ArmCpu *cpu, uint32_t va);
// Host address of the RAM page holding va if the guest may store there now, marked dirty
// (and the frame buffer, where it overlaps) as if all of it was written, or null.
uint8_t *cpuJitWritePage(ArmCpu *cpu, uint32_t va);
// StrongARM only, after a successful read or write page lookup to install a direct entry.
void cpuJitNoteSaDataPage(ArmCpu *cpu, uint32_t va, bool write);
// XScale: host address of the RAM page holding va when its 4 KB small page has a different AP for each 1 KB
// subpage (the TLB doesn't hold it, so every access walks), each subpage allows the access in this mode and they
// map one physical page. Marked dirty for write as cpuJitWritePage does. Null otherwise. The JIT keeps such an
// entry only while its walk's table words are watched (cpuJitPageWords).
uint8_t *cpuJitSubpagedPage(ArmCpu *cpu, uint32_t va, bool write);
// XScale, right after a store at va the MMU allowed: when va's page is a plain RAM page at host (the JIT's read-only
// entry) with 1 KB subpages of which some but not all take stores in this mode, the page's store word mask in
// mask (16 u64, a bit per 4-byte word): the words of the subpages that take none and of the lines the JIT watches
// (code and table flags). In *allowed the subpages that take stores (bit q for subpage q). The page is marked
// dirty as cpuJitWritePage does. False otherwise, and for pages holding frame buffer bytes; *allowed is 15 when it
// refused because every subpage takes stores.
bool cpuJitSubpagedStoreWords(ArmCpu *cpu, uint32_t va, const uint8_t *host, uint64_t *mask, uint32_t *allowed);
// Physical address of va by the page tables, without touching the TLBs, and in *access the
// domain and AP of its page (MMU_ACCESS_*, see mmuTranslateCodeAccess), also on a fault.
bool cpuJitCodePa(ArmCpu *cpu, uint32_t va, uint32_t *pa, uint32_t *access);
// The same, remembering the page table words the walk read in memo (an MmuCodeWalkMemo) on the ARM920T with
// Fast blocks, so a walk over unchanged tables is a compare.
struct MmuCodeWalkMemo;
bool cpuJitCodePaMemo(ArmCpu *cpu, uint32_t va, uint32_t *pa, uint32_t *access, MmuCodeWalkMemo *memo);
// The physical page (pa >> 12) memo's walk found, folded as cpuJitCodePaMemo gives it, or ~0u for a fault.
uint32_t cpuJitMemoPage(ArmCpu *cpu, const MmuCodeWalkMemo *memo);
// The translation table base the MMU walks now (MMU_DISABLED_TTP with the MMU off).
uint32_t cpuJitTtb(ArmCpu *cpu);
// mmuTlbLive of the CPU's MMU.
void cpuJitWalkMemo(ArmCpu *cpu, uint32_t va, MmuCodeWalkMemo *memo);  // va's walk into memo, whatever the TLB holds
struct MmuPageMapping;
uint32_t cpuJitTlbOtherPages(ArmCpu *cpu, const MmuPageMapping *pages, uint32_t n, uint32_t *other);  // mmuTlbOtherPages
bool cpuJitTlbLive(ArmCpu *cpu, uint32_t va);
// mmuSetFillWatch and mmuWatchedFills of the CPU's MMU.
void cpuJitSetFillWatch(ArmCpu *cpu, const uint8_t *pages);
uint32_t cpuJitWatchedFills(ArmCpu *cpu, const uint32_t **pages);
// ARM920T Fast blocks: marks the page table word at pa in the code map, so a store to it from any path comes
// back through jitCodeWrittenPa. False if there is no code map to mark.
bool cpuJitWatchTableWord(ArmCpu *cpu, uint32_t pa);
// Whether code from a page with that access may be fetched now, in the current mode.
bool cpuJitAccessReadable(ArmCpu *cpu, uint32_t access);
// Domains, S and R: what cpuJitAccessReadable depends on besides the access and the
// privilege.
uint64_t cpuJitPermContext(ArmCpu *cpu);
// Host page holding the code at pa: RAM or ROM's peephole copy, null for anything else. For
// RAM, *lines gets the page's code flags, one per 64 bytes: set one and the first write to
// that line comes back through jitCodeWritten. Null for ROM.
// rom identifies immutable pages supplied by the Fast block memory map.
uint8_t *cpuJitWatchCode(ArmCpu *cpu, uint32_t pa, uint8_t **lines, bool &rom);
// ARM920T Fast blocks: translation read the code word at pa, in a page cpuJitWatchCode marked. A store to its
// 64-byte line drops the page's code; stores to the page's other lines don't.
void cpuJitNoteArm920Code(ArmCpu *cpu, uint32_t pa);
// ARM920T: the MVA of va under the current FCSE PID (va itself for other cores).
uint32_t cpuJitCodeMva(const ArmCpu *cpu, uint32_t va);
bool cpuJitXscale(const ArmCpu *cpu);
void cpuJitForgetTableLines(ArmCpu *cpu);
void jitTableWordsWritten(FrondJit *j, uint32_t pa, uint32_t size, const void *data);
// XScale store word masks (cpuJitSubpagedStoreWords): a table word newly watched at offset of hostPage, whose line was
// already flagged, and the table, kept-entry and HLE words the JIT watches on physical page pa (dirty table lines whole), ORed into words (16).
void jitHintWordWatched(FrondJit *j, uint8_t *hostPage, uint32_t offset);
void jitTableWatchedWords(FrondJit *j, uint32_t pa, uint64_t *words);
// After a store dropped code from a page, its marks become what the JIT's live blocks still hold code
// from. ARM920T Fast blocks: the page at pa, words a bit per 4-byte word (16 of them; none unmarks the
// page). Otherwise the RAM page's line flags at hostPage, lines a bit per 64-byte line, after which the
// fetch buffers are watched again and the idle, delay and poll matches on the page are dropped.
void cpuJitSetArm920CodeWords(ArmCpu *cpu, uint32_t pa, const uint64_t *words);
void cpuJitSetCodeLines(ArmCpu *cpu, uint8_t *hostPage, uint8_t *flags, uint64_t lines);
// Stops watching every RAM page.
void cpuJitForgetCode(ArmCpu *cpu);
// Moves on with every TLB flush, which every mapping change goes through.
uint32_t cpuJitMapGen(ArmCpu *cpu);
// Moves on whenever cpuJitReadPage could answer differently at the same privilege, and with
// every domain (DACR) change. The top 32 bits (the epoch) move on with every change but a
// domain change: while they
// stay, a page table entry filled with cpuJitReadPage or cpuJitWritePage stays right
// unless its page's domain changed.
uint64_t cpuJitPageGen(ArmCpu *cpu);
// The host TLB's epoch and its flushes for PID changes and guest TLB invalidations (each one epoch step).
void cpuJitSoftFlushes(ArmCpu *cpu, uint32_t *epoch, uint32_t *pid, uint32_t *tlb);
// ARM920T Fast blocks: the host addresses of the table words a walk of va's page reads now, into words, for a JIT
// page table entry at hostPage that is kept over PID changes and guest TLB invalidations while those words hold.
// Their physical addresses go in pas. The count, 0 with the MMU off, or -1 when the walk doesn't give hostPage with
// the access allowed, or a live TLB entry for the page differs from the walk in domain, AP or page (an entry from a
// stale TLB entry), a word isn't plain RAM or there are more than kJitPageWords.
constexpr int kJitPageWords = 4;
int cpuJitPageWords(ArmCpu *cpu, uint32_t va, const uint8_t *hostPage, bool write, const uint8_t **words,
                    uint32_t *pas);
// The MMU TLB entry for va: domain << 2 and what it allows while its domain is a client
// (mmuPageClientAccess). -1 if the TLB doesn't hold va.
int cpuJitPageClientAccess(ArmCpu *cpu, uint32_t va, bool privileged);
bool cpuJitSlowPath(ArmCpu *cpu);
// Where that flag is kept, for the CPU's life.
const uint32_t *cpuJitSlowPathSlot(ArmCpu *cpu);
// Status registers for MRS and MSR in generated code. The SPSR is read and written in
// place (an MSR writes all of it, as in the interpreter). cpuJitSetCpsr runs an MSR CPSR
// with the field mask as the interpreter does, from cpsr (the JIT's current CPSR) and the
// JIT's registers, switching their banked r8-r14 on a mode change. Returns the new CPSR.
uint32_t *cpuJitSpsr(ArmCpu *cpu);
// ARM920T Fast blocks: where generated code notes an access pc (cpuArm920SetJitAccessPcs), and whether pc is one.
uint32_t *cpuJitAccessPcSlot(ArmCpu *cpu);
bool cpuJitAccessPcMarked(const ArmCpu *cpu, uint32_t pc);
bool cpuJitAccessPcsStartBlocks(const ArmCpu *cpu);
uint32_t cpuJitSetCpsr(ArmCpu *cpu, uint32_t *regs, uint32_t cpsr, uint32_t mask, uint32_t value);
// For the fork's in-place MSR CPSR (psr_inline_interrupt_mask): the waiting IRQ and FIQ
// counts as one word, 0 when none is waiting, and the word whose bytes 2 and 3 are the
// CPU's I and F (generated code writes them so cpuIrq sees the masks mid-run).
uint32_t *cpuJitWaitingWord(ArmCpu *cpu);
uint32_t *cpuJitInterruptMaskWord(ArmCpu *cpu);
// MOVS PC or SUBS PC: CPSR = SPSR in any mode and PC = target, as in the interpreter.
uint32_t cpuJitExceptionReturn(ArmCpu *cpu, uint32_t *regs, uint32_t cpsr, uint32_t target);
bool cpuJitPrivileged(ArmCpu *cpu);
// Whether pc is where the software blit's host version can go on from (blit_hle.h).
bool cpuJitAtBlit(const ArmCpu *cpu, uint32_t pc);
// Whether the CPU's Fast blocks take the kernel words (jitCp15KernelWord920, exception returns, LDM^ with PC).
bool cpuJitKernelOps(const ArmCpu *cpu);
// The iWMMXt unit, or null on a CPU without one.
Pxa270wmmx *cpuJitWmmx(ArmCpu *cpu);
// For tests: jitWmmxCompiles on the CPU's JIT, false without one.
bool cpuJitWmmxCompiles(ArmCpu *cpu, uint32_t word);
// MCR p15, 0, Rd, c7, c5, 1 (I-cache line invalidate) as the interpreter runs it,
// privileged modes only.
void cpuJitIcacheInvalLine(ArmCpu *cpu, uint32_t va);
// The domain access control register (MRC and MCR p15, 0, Rd, c3), privileged modes only.
uint32_t cpuJitGetDomain(ArmCpu *cpu);
void cpuJitSetDomain(ArmCpu *cpu, uint32_t value);
// Any other p15 slot instruction (jitCp15SlotWord) through the CPU's coprocessor 15
// handler, as the interpreter runs it, privileged modes only. *value holds Rd for an MCR
// and gets the result of an MRC. False where the interpreter would raise undefined.
bool cpuJitCp15Xfer(ArmCpu *cpu, uint32_t word, uint32_t *value);
// The ARM925T Nokias: page entries and code pages are kept over a whole TLB flush while the table words behind them
// are as they were.
bool cpuJitKeepsTables(const ArmCpu *cpu);
// ARM925T: the host page of on-chip RAM at va, after an access cpuJitIoRead or cpuJitIoWrite took. As cpuJitReadPage
// and cpuJitWritePage otherwise. Null for a device page.
uint8_t *cpuJitSramPage(ArmCpu *cpu, uint32_t va, bool write);
// MRC p7 (jitCpSlotWordXscaleCe) through the CPU's coprocessor 7 handler, as the interpreter runs it: false when
// CPAR bit 7 is clear or the handler refuses the word, where the interpreter raises undefined.
bool cpuJitCp7Xfer(ArmCpu *cpu, uint32_t word, uint32_t *value);
// SWI from generated code as the interpreter takes it, with regs[15] past the SWI and
// cpsr the JIT's: enters SVC at the SWI vector, switching the banked r8-r14 in regs and
// setting regs[15] to the vector. Returns the new CPSR.
uint32_t cpuJitSwi(ArmCpu *cpu, uint32_t *regs, uint32_t cpsr);
// ARM920T Fast blocks: the prefetch abort of the fetch at regs[15] taken inside a run, by the interpreter step the
// run's end would make. regs and cpsr are the run's, updated. Its clocks, or 0 when it can't go here.
uint32_t cpuJitFetchAbortInRun(ArmCpu *cpu, uint32_t *regs, uint32_t *cpsr);
// ARM920T Fast blocks: the data abort of the single access load or store at regs[15] whose access (addr, size,
// write) the MMU faults, taken inside a run by the interpreter step the run's end would make. As
// cpuJitFetchAbortInRun otherwise.
uint32_t cpuJitDataAbortInRun(ArmCpu *cpu, uint32_t *regs, uint32_t *cpsr, uint32_t addr, uint32_t size, bool write);
// ARM920T Fast blocks: whether an SWI returning to returnPc ends the run at the vector (cpuArm920SetJitSwiHalt).
bool cpuJitSwiHalts(const ArmCpu *cpu, uint32_t returnPc);

// The p15 instructions the JIT's p15 slot runs, by word (cond and Rd not checked): MRC and
// MCR p15, 0, Rd, c3 (domain access control), MCR c7, c5, 1 (I-cache line invalidate),
// MRC of c0 (ID, cache type), c1 (control) and c2 (translation table base), and the MCR c7
// cache operations the interpreter does nothing for. Each ends its block.
inline bool jitCp15SlotWord(uint32_t w) {
    if ((w & 0x0fe00f10) != 0x0e000f10) return false;  // MCR or MRC p15 with opc1 0
    const uint32_t crn = (w >> 16) & 15, crm = w & 15, op2 = (w >> 5) & 7;
    if (crn == 3) return true;
    if (w & (1u << 20)) return (crn == 0 && crm == 0 && op2 <= 1) || (crn == 1 && crm == 0 && op2 == 0) || crn == 2;
    if (crn != 7) return false;
    switch ((crm << 3) | op2) {
        case (5 << 3) | 1:   // invalidate I-cache line
        case (2 << 3) | 5:   // allocate D-cache line
        case (5 << 3) | 6:   // flush BTB
        case (6 << 3) | 0:   // invalidate D-cache
        case (6 << 3) | 1:   // invalidate D-cache line
        case (6 << 3) | 2:   // invalidate D-cache by set and way
        case (10 << 3) | 0:  // clean D-cache
        case (10 << 3) | 1:  // clean D-cache line
        case (10 << 3) | 2:  // clean D-cache by set and way
        case (10 << 3) | 4:  // drain write buffer
        case (14 << 3) | 2:  // clean and invalidate D-cache line
            return true;
    }
    return false;
}

// The cache cleans and the branch buffer flush the ARM925T's handler does nothing for (MCR p15 with cond and Rd not
// checked). In privileged code they need no call and don't end their block.
inline bool jitCp15QuietWord925(uint32_t w) {
    if ((w & 0x0fff0f10) != 0x0e070f10) return false;
    const uint32_t crm = w & 15, op2 = (w >> 5) & 7;
    return (crm == 14 && op2 == 2) || (crm == 10 && (op2 <= 2 || op2 == 4)) || (crm == 5 && op2 == 6);
}

// WinCE's abort handler words on the XScale (cpuSetJitXscaleKernelOps): MRC p15 c5, c6 and c13 (fault status,
// fault address, FCSE PID), MRC p15 c15 c0 (the h4350's CPAR read alias), MRC and MCR p15 c15 c1 (CPAR) and MRC p7
// c4 with any CRm (PSFS). Each ends its block, as the p15 slot's words do.
inline bool jitCpSlotWordXscaleCe(uint32_t w) {
    if ((w & 0x0fff0ff0) == 0x0e140710) return true;     // MRC p7, 0, Rd, c4, CRm, 0
    if ((w & 0x0fe00ff0) != 0x0e000f10) return false;    // MCR or MRC p15, 0, Rd, CRn, CRm, 0
    const uint32_t crn = (w >> 16) & 15, crm = w & 15;
    if (!(w & (1u << 20))) return crn == 15 && crm == 1;
    return (crm == 0 && (crn == 5 || crn == 6 || crn == 13)) || (crn == 15 && crm <= 1);
}

// XScale3 auxiliary control and cache operations in addition to the shared PXA slot.
inline bool jitCp15SlotWord310(uint32_t w) {
    if ((w & 0x0fef0fff) == 0x0e010f30) return true;  // auxiliary control
    if ((w & 0x0fff0fff) == 0x0e070f3e) return true;  // clean and invalidate D-cache line
    if ((w & 0x0fff0f10) != 0x0e270f10) return false;
    const uint32_t crm = w & 15;
    return crm == 7 || crm == 11 || crm == 15;
}

// The ARM920T's p15 slot in Fast blocks: jitCp15SlotWord's words, MRC of c5, c6 and c13 (fault status,
// fault address, FCSE PID: an abort handler's reads), MCR c7, c14, 1 (clean and invalidate D-cache line,
// through the handler as c7, c10, 1 is), and MCR c7, c5, 0 and c7, c5, 2 (I-cache invalidate, all and by
// index), which Fast blocks ignore as they watch code by physical page.
inline bool jitCp15SlotWord920(uint32_t w) {
    if (jitCp15SlotWord(w)) return true;
    if ((w & 0x0fff0fff) == 0x0e070f3e) return true;  // MCR p15, 0, Rd, c7, c14, 1
    if ((w & 0x0ff00fff) == 0x0e100f10) {  // MRC p15, 0, Rd, CRn, c0, 0
        const uint32_t crn = (w >> 16) & 15;
        return crn == 5 || crn == 6 || crn == 13;
    }
    if ((w & 0x0fff0f1f) != 0x0e070f15) return false;
    const uint32_t op2 = (w >> 5) & 7;
    return op2 == 0 || op2 == 2;
}

// ARM920T Fast blocks without a cost model (cpuJitKernelOps): MCR p15, 0, Rd, c13, c0, 0 (FCSE PID) and the c8
// TLB invalidates the ARM920T takes (all: c5, c6 or c7 with op2 0; one entry: c5 or c6 with op2 1). Each ends
// the run after it, so the next run starts under the new PID or mappings.
inline bool jitCp15KernelWord920(uint32_t w) {
    if ((w & 0x0fff0fff) == 0x0e0d0f10) return true;
    if ((w & 0x0fff0f10) != 0x0e080f10) return false;
    const uint32_t crm = w & 15, op2 = (w >> 5) & 7;
    return (op2 == 0 && crm >= 5 && crm <= 7) || (op2 == 1 && (crm == 5 || crm == 6));
}

// The ARM710T's p15 slot: the ARM920T's words less the ones its coprocessor 15 makes undefined but the
// slot's own callbacks would run: c3 with CRm or op2 not 0, and MCR c7, c5, 1. Those go to the interpreter.
inline bool jitCp15SlotWord710(uint32_t w) {
    if (!jitCp15SlotWord920(w)) return false;
    const uint32_t crn = (w >> 16) & 15, crm = w & 15, op2 = (w >> 5) & 7;
    if (crn == 3) return crm == 0 && op2 == 0;
    return !(!(w & (1u << 20)) && crn == 7 && crm == 5 && op2 == 1);
}

#endif
