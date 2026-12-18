#include "gles_hle.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "CPU.h"
#include "CPU_internal.h"
#include "jit_dynarmic.h"

namespace gleshle {

// Dell Axim X51v A12, libGLES_CL.dll at 0x1620000 (IMGFS module), exports by address.
const Export kExportTable[kExports] = {
    {0x16222c8, "glDepthMask"},
    {0x162231c, "glColorMask"},
    {0x1622360, "glStencilMask"},
    {0x1622380, "glClearColorx"},
    {0x1622450, "glClearDepthx"},
    {0x1622490, "glClearStencil"},
    {0x16224b0, "glSampleCoveragex"},
    {0x16224f8, "glPixelStorei"},
    {0x1622e0c, "glScissor"},
    {0x1623064, "glClear"},
    {0x1623128, "glViewport"},
    {0x1623260, "glDepthRangex"},
    {0x16232a8, "glFrustumx"},
    {0x1623540, "glOrthox"},
    {0x162369c, "glLoadMatrixx"},
    {0x16236f4, "glMultMatrixx"},
    {0x162374c, "glRotatex"},
    {0x1623a4c, "glScalex"},
    {0x1623ab4, "glTranslatex"},
    {0x1623b1c, "glPopMatrix"},
    {0x1623b40, "glPushMatrix"},
    {0x1623b64, "glLoadIdentity"},
    {0x1623e5c, "glMatrixMode"},
    {0x1624154, "glFinish"},
    {0x1624180, "glFlush"},
    {0x1624194, "glGetError"},
    {0x1624450, "glGetIntegerv"},
    {0x16247b0, "glGetString"},
    {0x1624864, "glHint"},
    {0x16248c8, "glLineWidthx"},
    {0x16249f8, "glPointSizex"},
    {0x1625a40, "glEnable"},
    {0x1625d50, "glDisable"},
    {0x1626060, "glAlphaFuncx"},
    {0x16260fc, "glBlendFunc"},
    {0x1626284, "glCullFace"},
    {0x1626300, "glDepthFunc"},
    {0x1626364, "glFrontFace"},
    {0x16263c8, "glLogicOp"},
    {0x1626430, "glPolygonOffsetx"},
    {0x1626494, "glShadeModel"},
    {0x1626504, "glStencilFunc"},
    {0x1626550, "glStencilOp"},
    {0x16266c4, "glActiveTexture"},
    {0x1627114, "glGenTextures"},
    {0x1627168, "glTexEnvxv"},
    {0x1627364, "glTexEnvx"},
    {0x1627580, "glTexParameterx"},
    {0x1627fd8, "glBindTexture"},
    {0x1628028, "glTexImage2D"},
    {0x1628334, "glTexSubImage2D"},
    {0x162866c, "glCompressedTexImage2D"},
    {0x1628b50, "glCompressedTexSubImage2D"},
    {0x1628ce0, "glCopyTexImage2D"},
    {0x1628ff8, "glCopyTexSubImage2D"},
    {0x1629350, "glDeleteTextures"},
    {0x162ac84, "glLightModelxv"},
    {0x162ad20, "glLightModelx"},
    {0x162af2c, "glLightxv"},
    {0x162af60, "glLightx"},
    {0x162b12c, "glMaterialxv"},
    {0x162b160, "glMaterialx"},
    {0x162c098, "glClientActiveTexture"},
    {0x162c0dc, "glEnableClientState"},
    {0x162c190, "glDisableClientState"},
    {0x162c244, "glColor4x"},
    {0x162c284, "glMultiTexCoord4x"},
    {0x162c2e8, "glNormal3x"},
    {0x162c320, "glColorPointer"},
    {0x162c3c4, "glNormalPointer"},
    {0x162c47c, "glTexCoordPointer"},
    {0x162c53c, "glVertexPointer"},
    {0x162c9a4, "glDrawArrays"},
    {0x162ca48, "glDrawElements"},
    {0x162cf80, "eglGetError"},
    {0x162cfa0, "eglGetDisplay"},
    {0x162d06c, "eglInitialize"},
    {0x162d148, "eglTerminate"},
    {0x162d218, "eglQueryString"},
    {0x162d2f4, "eglGetProcAddress"},
    {0x162d33c, "eglGetConfigs"},
    {0x162d424, "eglChooseConfig"},
    {0x162d6f4, "eglGetConfigAttrib"},
    {0x162d7d0, "eglCreateWindowSurface"},
    {0x162d958, "eglCreatePixmapSurface"},
    {0x162db08, "eglCreatePbufferSurface"},
    {0x162ddf8, "eglDestroySurface"},
    {0x162def0, "eglQuerySurface"},
    {0x162e0a0, "eglCreateContext"},
    {0x162e248, "eglDestroyContext"},
    {0x162e328, "eglMakeCurrent"},
    {0x162e5e4, "eglGetCurrentContext"},
    {0x162e614, "eglGetCurrentSurface"},
    {0x162e690, "eglGetCurrentDisplay"},
    {0x162e6d8, "eglQueryContext"},
    {0x162e7ac, "eglWaitGL"},
    {0x162e7dc, "eglWaitNative"},
    {0x162e83c, "eglSwapBuffers"},
    {0x162e914, "eglCopyBuffers"},
    {0x1631dc8, "glFogxv"},
    {0x1631e28, "glFogx"},
    {0x1633270, "glReadPixels"},
};

namespace {

// FNV-1a 64 of each text page as the known build has it (the last one only up to the text's end).
struct Page {
    uint32_t va, bytes;
    uint64_t hash;
};
constexpr Page kPages[] = {
    {0x1621000, 4096, 0x46291fa5e67c8c4cull},
    {0x1622000, 4096, 0x2d875e42cdaa9b8cull},
    {0x1623000, 4096, 0x96f70f41fc651d31ull},
    {0x1624000, 4096, 0x5eb62fd444d95ea0ull},
    {0x1625000, 4096, 0x5c84fb21968355ddull},
    {0x1626000, 4096, 0x9a5e07836f766d70ull},
    {0x1627000, 4096, 0x629a29d6f1af0bbeull},
    {0x1628000, 4096, 0x422c1d92311a6d8full},
    {0x1629000, 4096, 0x6f2672a7713589f5ull},
    {0x162a000, 4096, 0x0e9297a87be4a834ull},
    {0x162b000, 4096, 0xaacf0b54a8311502ull},
    {0x162c000, 4096, 0x8f09ba3177994a73ull},
    {0x162d000, 4096, 0xc8eac23a3ec043cfull},
    {0x162e000, 4096, 0x1aac4c0c32478928ull},
    {0x162f000, 4096, 0x2046af063122acc3ull},
    {0x1630000, 4096, 0x9e91ce78432df399ull},
    {0x1631000, 4096, 0x76700a06b21cb526ull},
    {0x1632000, 4096, 0x534ed2b4b666e9d1ull},
    {0x1633000, 4096, 0x95374d809e31f918ull},
    {0x1634000, 4096, 0xa1114fa49b4cac3cull},
    {0x1635000, 4096, 0xfaff469c946d4107ull},
    {0x1636000, 4096, 0x318f5b760d8a0ed8ull},
    {0x1637000, 4096, 0x1ba116b17935690aull},
    {0x1638000, 4096, 0xb5d0f084787f0d20ull},
    {0x1639000, 4096, 0xc3d5bd0892f47200ull},
    {0x163a000, 4096, 0x7fd3dc75a268a50aull},
    {0x163b000, 912, 0xb5694a66176b3eb5ull},
};
constexpr unsigned kPageCount = sizeof kPages / sizeof kPages[0];

Mode ReadMode() {
    const char *v = getenv("FROND_GLES_HLE");
    if (!v || !*v || !strcmp(v, "0")) return Mode::off;
    if (!strcmp(v, "trace")) return Mode::trace;
    return Mode::on;
}


// The physical page each text page last matched at, 1 for none (pages are 4 KB aligned).
uint32_t verified[kPageCount];
bool verifiedInit = [] {
    std::fill(std::begin(verified), std::end(verified), 1u);
    return true;
}();

struct Census {
    uint64_t calls[kExports] = {};
    uint64_t vertices = 0, foreign = 0;
    ~Census() {
        // Printed for test runs only (FROND_GLES_HLE set).
        if (mode == Mode::off || !EnvSet()) return;
        uint64_t total = 0;
        for (uint64_t c : calls) total += c;
        int swap = ExportAt(0x162e83c);
        const uint64_t frames = swap >= 0 ? calls[swap] : 0;
        fprintf(stderr, "gles hle: %s, %" PRIu64 " calls, %" PRIu64 " swaps, %" PRIu64
                        " array vertices, %" PRIu64 " foreign pages\n",
                mode == Mode::trace ? "trace" : "on", total, frames, vertices, foreign);
        std::vector<unsigned> order;
        for (unsigned i = 0; i < kExports; i++)
            if (calls[i]) order.push_back(i);
        std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b) { return calls[a] > calls[b]; });
        for (unsigned i : order)
            fprintf(stderr, "gles hle:   %-26s %10" PRIu64 "  %8.1f a frame\n", kExportTable[i].name, calls[i],
                    frames ? double(calls[i]) / double(frames) : 0.0);
    }
} census;

bool PageMatches(ArmCpu *cpu, uint32_t pageMva, const Page &p) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t off = 0; off < p.bytes; off += 4) {
        uint32_t w;
        if (!cpuJitFetch(cpu, pageMva + off, &w)) return false;
        for (unsigned b = 0; b < 4; b++) h = (h ^ ((w >> (8 * b)) & 0xff)) * 0x100000001b3ull;
    }
    return h == p.hash;
}

}  // namespace

Mode mode = ReadMode();
bool armed = mode != Mode::off;
bool interpreterArmed = false;

void SetMode(Mode m) {
    mode = m;
    UpdateArmed();
}

bool EnvSet() {
    const char *v = getenv("FROND_GLES_HLE");
    return v && *v;
}

void SetMachineSetting(bool on) {
    if (!EnvSet()) SetMode(on ? Mode::on : Mode::off);
}

int ExportAt(uint32_t va) {
    va &= 0x01ffffffu;
    const Export *e = std::lower_bound(std::begin(kExportTable), std::end(kExportTable), va,
                                       [](const Export &x, uint32_t v) { return x.va < v; });
    return e != std::end(kExportTable) && e->va == va ? int(e - kExportTable) : -1;
}

int EntryAt(ArmCpu *cpu, uint32_t pc, bool compile) {
    if (!armed || cpu->delayProfile != CpuDelayProfile::x51v || !InText(pc) || (pc & 3)) return -1;
    const int index = ExportAt(pc);
    if (index < 0) return -1;
    const unsigned page = ((pc & 0x01ffffffu) - kTextStart) >> 12;
    // Under the FCSE the MMU sees pc with the PID put in below 32 MB.
    const uint32_t mva = pc < 0x02000000u ? pc | cpuGetPid(cpu) : pc;
    uint32_t pa = 0, access;
    if (!cpuJitCodePa(cpu, mva, &pa, &access)) return -1;
    pa &= ~0xfffu;
    if (!compile && verified[page] == pa) return index;
    if (!PageMatches(cpu, pc & ~0xfffu, kPages[page])) {
        census.foreign++;
        verified[page] = 1u;
        return -1;
    }
    verified[page] = pa;
    return index;
}

namespace {
uint32_t passPc = 1;
}

void Pass(uint32_t pc) { passPc = pc; }

bool TakePass(uint32_t pc) {
    if (passPc != pc) return false;
    passPc = 1;
    return true;
}

void CountCall(int index, const uint32_t *r) {
    census.calls[index]++;
    const uint32_t va = kExportTable[index].va;
    if (va == 0x162c9a4) census.vertices += r[2];       // glDrawArrays(mode, first, count)
    else if (va == 0x162ca48) census.vertices += r[1];  // glDrawElements(mode, count, type, indices)
}

}  // namespace gleshle
