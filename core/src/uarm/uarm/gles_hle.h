#ifndef FROND_GLES_HLE_H
#define FROND_GLES_HLE_H

#include <cstdint>

// Fast only: Dell's OpenGL ES driver (libGLES_CL.dll, A12 build) replaced at its exports (doc: step-gles-hle-plan).
// An export's entry pc is recognised when its 4 KB text page hashes as in the known build, so any other build
// or a patched DLL runs the guest code. On (the X51v's Fast default, or FROND_GLES_HLE=1) runs GL ES on the host GPU
// (gles_hle_calls.cpp) for the contexts made while it's on; FROND_GLES_HLE=trace counts the calls by export and
// passes them on (printed at exit), 0 is off. FROND_GLES_HLE_DEBUG=1 prints every call with its arguments.

struct ArmCpu;

namespace gleshle {

enum class Mode : uint8_t { off, trace, on };
// The switch: off until the machine's setting comes in through SetMachineSetting (on for an X51v in Fast unless
// turned off), FROND_GLES_HLE over both when set. It picks where new contexts go; contexts already on the host
// (made while on, or from a loaded session) stay there.
extern Mode mode;
inline Mode ModeNow() { return mode; }
void SetMode(Mode m);
// The machine's setting at start: on or off, unless FROND_GLES_HLE is set.
void SetMachineSetting(bool on);
// FROND_GLES_HLE is set (a test run: the exit summaries print).
bool EnvSet();
// Whether the hooks ask at all: the switch isn't off, or some context is on the host.
extern bool armed;
inline bool Armed() { return armed; }
// The interpreter's hook (CPU_exec.inc, gles_hle_interp.h): on while some context is on the host, so a session
// with host contexts keeps them in Exact or without the JIT.
extern bool interpreterArmed;

// The DLL loads at the same address in every process: the low 25 bits of a pc under the FCSE.
constexpr uint32_t kTextStart = 0x1621000, kTextEnd = 0x163b390;
inline bool InText(uint32_t pc) { return (pc & 0x01ffffffu) - kTextStart < kTextEnd - kTextStart; }

constexpr unsigned kExports = 102;
struct Export {
    uint32_t va;
    const char *name;
};
extern const Export kExportTable[kExports];

// The export whose entry is at va (low 25 bits), or -1.
int ExportAt(uint32_t va);

// The export whose entry is at pc, when the HLE is armed for this cpu and pc's page matches the known build;
// -1 otherwise. compile: check the page now (block compile), else trust a check of the same physical page.
int EntryAt(ArmCpu *cpu, uint32_t pc, bool compile);

// A call reaching an export (r: r0-r15 as the guest has them). Returns true when the HLE ran it (r0 and the
// pc set, clocks charged in *clocks); false passes it on to the guest code.
bool Call(ArmCpu *cpu, int index, uint32_t *r, uint32_t cpsr, uint64_t *clocks);

// A call Call passed on from the JIT's fallback: the interpreter step at pc then runs the guest's instruction
// without asking again (TakePass true once).
void Pass(uint32_t pc);
bool TakePass(uint32_t pc);

// The X51v's 2700G local memory, for the HLE's frames: write takes a physical address, dirty marks the screen
// changed. One board at a time.
using LocalWrite = bool (*)(void *owner, uint32_t pa, const void *data, uint32_t bytes);
using LocalDirty = void (*)(void *owner);
void SetLocalMemory(void *owner, LocalWrite write, LocalDirty dirty);

// Host frames queued for local memory and not written yet. The 2700G model calls ResolveLocal before it or the
// CPU reads or writes [first, end) of local memory (physical addresses): it waits for the host GPU and writes the
// queued frames that overlap, oldest first, so the guest sees them as if written at eglSwapBuffers.
// ResolveLocal(0, ~0u) writes them all.
extern bool localPending;
void ResolveLocalSlow(uint32_t first, uint32_t end);
inline void ResolveLocal(uint32_t first, uint32_t end) {
    if (localPending) ResolveLocalSlow(first, end);
}

// Forgets every context, thread and surface, host ones dropped on the renderer (the 2700G's reset).
void ResetContexts();

// Recomputes armed and interpreterArmed after the switch or the host contexts change (gles_hle_calls.cpp).
void UpdateArmed();

// Inside the HLE: counts a call for the census (gles_hle.cpp).
void CountCall(int index, const uint32_t *r);

}  // namespace gleshle

#endif
