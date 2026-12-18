// The GLES HLE's calls (gles_hle.h): GL ES 1.0 state kept per guest context on the emulation thread, draws
// recorded into a frame for the host renderer (gles_hle_gl.h), the frame written into the guest's back buffer
// before the guest's own eglSwapBuffers flips it. EGL stays in the guest; its calls are watched on the way in.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "CPU.h"
#include "gles_hle.h"
#include "gles_hle_charges.h"
#include "gles_hle_gl.h"
#include "gles_hle_state.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"
#include "mbx2700g_pvrtc.h"

namespace gleshle {
namespace {

// GL ES 1.0 enums used here.
enum : uint32_t {
    kPoints = 0, kTriangleFan = 6,
    kByte = 0x1400, kUnsignedByte = 0x1401, kShort = 0x1402, kUnsignedShort = 0x1403, kFloat = 0x1406,
    kFixed = 0x140C,
    kModelview = 0x1700, kProjection = 0x1701, kTexture = 0x1702,
    kTexture2d = 0x0DE1, kCullFace = 0x0B44, kLighting = 0x0B50, kColorMaterial = 0x0B57, kFog = 0x0B60,
    kDepthTest = 0x0B71, kStencilTest = 0x0B90, kNormalize = 0x0BA1, kAlphaTest = 0x0BC0, kBlend = 0x0BE2,
    kScissorTest = 0x0C11, kPolygonOffsetFill = 0x8037, kRescaleNormal = 0x803A, kLight0 = 0x4000,
    kVertexArray = 0x8074, kNormalArray = 0x8075, kColorArray = 0x8076, kTexCoordArray = 0x8078,
    kTexture0 = 0x84C0,
    kAmbient = 0x1200, kDiffuse = 0x1201, kSpecular = 0x1202, kPosition = 0x1203, kSpotDirection = 0x1204,
    kSpotExponent = 0x1205, kSpotCutoff = 0x1206, kConstantAtt = 0x1207, kLinearAtt = 0x1208,
    kQuadraticAtt = 0x1209, kEmission = 0x1600, kShininess = 0x1601, kAmbientAndDiffuse = 0x1602,
    kLightModelTwoSide = 0x0B52, kLightModelAmbient = 0x0B53,
    kFogDensity = 0x0B62, kFogStart = 0x0B63, kFogEnd = 0x0B64, kFogMode = 0x0B65, kFogColor = 0x0B66,
    kExp = 0x0800, kExp2 = 0x0801, kLinear = 0x2601,
    kTexEnvMode = 0x2200, kTexEnvColor = 0x2201, kReplace = 0x1E01, kModulate = 0x2100, kDecal = 0x2101,
    kAdd = 0x0104,
    kNearest = 0x2600, kLinearFilter = 0x2601, kMagFilter = 0x2800, kMinFilter = 0x2801, kWrapS = 0x2802,
    kWrapT = 0x2803, kRepeat = 0x2901, kNearestMipmapLinear = 0x2702,
    kAlpha = 0x1906, kRgb = 0x1907, kRgba = 0x1908, kLuminance = 0x1909, kLuminanceAlpha = 0x190A,
    k4444 = 0x8033, k5551 = 0x8034, k565 = 0x8363,
    kUnpackAlignment = 0x0CF5, kPackAlignment = 0x0D05,
    kFlat = 0x1D00,
    kLess = 0x0201, kAlways = 0x0207, kOne = 1, kZero = 0, kBack = 0x0405, kCcw = 0x0901, kKeep = 0x1E00,
    kDepthBit = 0x100, kStencilBit = 0x400, kColorBit = 0x4000,
};

constexpr uint32_t kSwapBuffers = 0x162e83c;

float X(uint32_t v) { return float(int32_t(v)) / 65536.0f; }

struct Matrix {
    float m[16];
    static Matrix Identity() {
        Matrix r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
        return r;
    }
    Matrix operator*(const Matrix &b) const {
        Matrix r;
        for (int c = 0; c < 4; c++)
            for (int i = 0; i < 4; i++) {
                float s = 0;
                for (int k = 0; k < 4; k++) s += m[k * 4 + i] * b.m[c * 4 + k];
                r.m[c * 4 + i] = s;
            }
        return r;
    }
    void Apply(const float in[4], float out[4]) const {
        for (int i = 0; i < 4; i++)
            out[i] = m[i] * in[0] + m[4 + i] * in[1] + m[8 + i] * in[2] + m[12 + i] * in[3];
    }
};

struct Light {
    float ambient[4] = {0, 0, 0, 1}, diffuse[4] = {0, 0, 0, 1}, specular[4] = {0, 0, 0, 1};
    float position[4] = {0, 0, 1, 0}, direction[4] = {0, 0, -1, 0};
    float exponent = 0, cutoff = 180, att[3] = {1, 0, 0};
};

struct Array {
    bool on = false;
    uint32_t size = 4, type = kFixed, stride = 0, pointer = 0;
};

struct TexObject {
    uint32_t key = 0;
    uint32_t minFilter = kNearestMipmapLinear, magFilter = kLinearFilter, wrapS = kRepeat, wrapT = kRepeat;
    uint32_t width[12] = {}, height[12] = {};
    uint16_t levels = 0;
    uint32_t base = kRgba;
    bool paramsDirty = true;
    // Texels uploaded with glTexImage2D or glTexSubImage2D since it was last drawn with: the guest driver converts
    // them at that draw (charged there).
    uint64_t freshTexels = 0;
    bool Mipmapped() const { return minFilter != kNearest && minFilter != kLinearFilter; }
    // Complete as GL ES 1.0 has it: level 0, and every level down to 1x1 when the filter mipmaps.
    int MaxLevel() const {
        if (!(levels & 1) || !width[0] || !height[0]) return -1;
        if (!Mipmapped()) return 0;
        uint32_t w = width[0], h = height[0];
        for (int l = 1; l < 12; l++) {
            if (w == 1 && h == 1) return l - 1;
            w = w > 1 ? w / 2 : 1;
            h = h > 1 ? h / 2 : 1;
            if (!(levels & (1u << l)) || width[l] != w || height[l] != h) return -1;
        }
        return -1;
    }
};

struct Ctx {
    std::vector<Matrix> stacks[4];  // modelview, projection, texture unit 0, unit 1
    unsigned matrixMode = 0;
    unsigned activeTexture = 0, clientTexture = 0;
    float color[4] = {1, 1, 1, 1}, normal[3] = {0, 0, 1}, texcoord[2][4] = {{0, 0, 0, 1}, {0, 0, 0, 1}};
    Array vertex, colors, normals, tex[2];
    std::unordered_map<uint32_t, TexObject> textures;
    uint32_t bound[2] = {};
    bool texEnabled[2] = {};
    uint32_t envMode[2] = {kModulate, kModulate};
    float envColor[2][4] = {};
    bool lighting = false, colorMaterial = false, normalize = false, fog = false, alphaTest = false;
    bool lightOn[8] = {};
    Light lights[8];
    float matAmbient[4] = {0.2f, 0.2f, 0.2f, 1}, matDiffuse[4] = {0.8f, 0.8f, 0.8f, 1};
    float matSpecular[4] = {0, 0, 0, 1}, matEmission[4] = {0, 0, 0, 1}, shininess = 0;
    float modelAmbient[4] = {0.2f, 0.2f, 0.2f, 1};
    uint32_t fogMode = kExp;
    float fogDensity = 1, fogStart = 0, fogEnd = 1, fogColor[4] = {};
    uint32_t alphaFunc = kAlways;
    float alphaRef = 0, pointSize = 1;
    Raster raster{};
    float clearColor[4] = {}, clearDepth = 1;
    uint32_t clearStencil = 0;
    uint32_t unpackAlignment = 4, packAlignment = 4;
    bool viewportSet = false;
    uint32_t error = 0;  // the first GL error since the last glGetError (not saved)
    // The frame and index of the last state block made for this context, while nothing has changed since.
    uint64_t snapFrame = ~0ull;
    uint32_t snap = 0;

    Ctx() {
        for (auto &s : stacks) s.assign(1, Matrix::Identity());
        lights[0].diffuse[0] = lights[0].diffuse[1] = lights[0].diffuse[2] = 1;
        lights[0].specular[0] = lights[0].specular[1] = lights[0].specular[2] = 1;
        Raster &r = raster;
        r.depthRange[1] = 1;
        r.lineWidth = 1;
        r.blendSrc = kOne;
        r.blendDst = kZero;
        r.depthFunc = kLess;
        r.depthMask = 1;
        r.cullFace = kBack;
        r.frontFace = kCcw;
        r.stencilFunc = kAlways;
        r.stencilMask = ~0u;
        r.stencilFail = r.stencilZfail = r.stencilZpass = kKeep;
        r.stencilWriteMask = ~0u;
        for (auto &m : r.colorMask) m = 1;
    }
    Matrix &Top() { return stacks[matrixMode].back(); }
    std::vector<Matrix> &Stack() { return stacks[matrixMode]; }
    void Dirty() { snapFrame = ~0ull; }
};

struct Thread {
    uint32_t context = 0, draw = 0;
};

struct Hle {
    std::unique_ptr<Renderer> renderer;
    bool tried = false;
    std::unordered_map<uint32_t, std::unique_ptr<Ctx>> contexts;  // guest EGLContext to state, null if guest's
    std::unordered_map<uint32_t, Thread> threads;                 // by the guest thread's TLS block
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> surfaces;  // guest surface to width, height
    std::unordered_map<uint32_t, uint32_t> owners;  // guest EGLContext to the process that made it (not saved)
    unsigned creates = 0;  // eglCreateContext calls not yet matched with a context made current
    Frame frame;
    uint64_t frameSerial = 0;
    uint32_t frameSurface = 0;
    uint32_t nextTexture = 1;
    std::vector<uint8_t> scratch;
    // Frames queued for local memory: written by ResolveLocalSlow, oldest first.
    struct Pending {
        uint64_t ticket;
        uint32_t pa, end, stride;
        std::shared_ptr<Readback> out;
    };
    std::vector<Pending> pending;
    uint64_t resolves = 0, superseded = 0, readPixels = 0;
    // Writes by cause: a range (the screen or the CPU), everything (the 2D, 3D and video engines, save, reset);
    // and how long the emulation thread waited for the host GPU in them.
    uint64_t rangeWrites = 0, allWrites = 0, rangeWaitNs = 0, allWaitNs = 0;
    void *localOwner = nullptr;
    LocalWrite localWrite = nullptr;
    LocalDirty localDirty = nullptr;
    uint64_t handled = 0, passed = 0, charged = 0, unknown[kExports] = {};
    ~Hle() {
        if (!handled && (mode != Mode::on || !EnvSet())) return;
        fprintf(stderr, "gles hle: on, %llu calls on the host charged %llu clocks, %llu passed on, renderer %s\n",
                (unsigned long long)handled, (unsigned long long)charged, (unsigned long long)passed,
                renderer ? renderer->Name().c_str() : "none");
        if (renderer) {
            const Renderer::Times t = renderer->Spent();
            const double runs = t.runs ? double(t.runs) : 1.0, reads = t.reads ? double(t.reads) : 1.0;
            fprintf(stderr,
                    "gles hle: host %llu frames, emulation thread %.3f ms a frame queueing and %.3f ms waiting "
                    "(%llu waits), renderer thread %.3f ms drawing and %.3f ms reading back a frame (%llu reads), "
                    "%llu frames written, %llu overdrawn before written\n",
                    (unsigned long long)t.runs, t.runNs / 1e6 / runs, t.waitNs / 1e6 / runs,
                    (unsigned long long)t.waits, t.drawNs / 1e6 / runs, t.readNs / 1e6 / reads,
                    (unsigned long long)t.reads, (unsigned long long)resolves, (unsigned long long)superseded);
            fprintf(stderr,
                    "gles hle: written for the screen or the CPU %llu (%.3f ms waiting), for the engines, save or "
                    "reset %llu (%.3f ms waiting)\n",
                    (unsigned long long)rangeWrites, rangeWaitNs / 1e6, (unsigned long long)allWrites,
                    allWaitNs / 1e6);
            if (readPixels) fprintf(stderr, "gles hle: %llu glReadPixels\n", (unsigned long long)readPixels);
        }
        for (unsigned i = 0; i < kExports; i++)
            if (unknown[i]) fprintf(stderr, "gles hle:   not done %-24s %llu\n", kExportTable[i].name,
                                    (unsigned long long)unknown[i]);
        // Left to process exit: this runs in static destruction, where the vendor EGL may already be gone (Mali
        // crashes in the worker's teardown), and the worker thread stays blocked on its condition until then.
        (void)renderer.release();
    }
} hle;

unsigned hostContexts = 0;  // contexts on the host

}  // namespace

void UpdateArmed() {
    hostContexts = 0;
    for (auto &c : hle.contexts) hostContexts += c.second != nullptr;
    armed = mode != Mode::off || hostContexts;
    interpreterArmed = hostContexts != 0;
}

namespace {

uint32_t Read32(ArmCpu *cpu, uint32_t va) {
    uint32_t v = 0;
    cpuInspectRead(cpu, va, &v, 4);
    return v;
}
bool ReadBytes(ArmCpu *cpu, uint32_t va, void *to, uint32_t bytes) {
    if (!bytes) return true;
    if (cpuInspectRead(cpu, va, to, bytes)) return true;
    // Spans the read helper won't take in one go: a word or a byte at a time.
    uint8_t *out = static_cast<uint8_t *>(to);
    for (uint32_t i = 0; i < bytes; i++)
        if (!cpuInspectRead(cpu, va + i, out + i, 1)) return false;
    return true;
}
uint32_t Arg(ArmCpu *cpu, const uint32_t *r, unsigned n) { return n < 4 ? r[n] : Read32(cpu, r[13] + 4 * (n - 4)); }
void ReadFixed(ArmCpu *cpu, uint32_t va, float *to, unsigned n) {
    uint32_t v[4] = {};
    ReadBytes(cpu, va, v, 4 * n);
    for (unsigned i = 0; i < n; i++) to[i] = X(v[i]);
}

bool EnsureRenderer() {
    if (hle.tried) return bool(hle.renderer);
    hle.tried = true;
    std::string error;
    hle.renderer = Renderer::Create(error);
    if (!hle.renderer) fprintf(stderr, "gles hle: no host renderer (%s), the guest driver runs\n", error.c_str());
    return bool(hle.renderer);
}

// The current guest thread's TLS block, which tells threads apart (WinCE KData lpvTls).
uint32_t ThreadKey(ArmCpu *cpu) { return Read32(cpu, 0xffffc800u); }

Ctx *Current(ArmCpu *cpu, Thread **thread = nullptr) {
    auto t = hle.threads.find(ThreadKey(cpu));
    if (t == hle.threads.end()) return nullptr;
    auto c = hle.contexts.find(t->second.context);
    if (c == hle.contexts.end() || !c->second) return nullptr;
    if (thread) *thread = &t->second;
    return c->second.get();
}

// Puts the thread's draw surface on the frame when it isn't already.
void UseSurface(uint32_t surface) {
    if (hle.frameSurface == surface) return;
    auto s = hle.surfaces.find(surface);
    if (s == hle.surfaces.end()) return;
    Command c{};
    c.type = Command::surface;
    c.a = surface;
    c.b = s->second.first;
    c.c = s->second.second;
    hle.frame.commands.push_back(std::move(c));
    hle.frameSurface = surface;
}

void Put(Block &b, unsigned row, const float *v, unsigned n = 4) {
    for (unsigned i = 0; i < n; i++) b.row[row][i] = v[i];
}
void PutMatrix(Block &b, unsigned row, const Matrix &m) {
    for (unsigned c = 0; c < 4; c++) Put(b, row + c, m.m + 4 * c);
}

uint32_t EnvCode(uint32_t mode) {
    switch (mode) {
        case kReplace: return 0;
        case kDecal: return 2;
        case kBlend: return 3;
        case kAdd: return 4;
        default: return 1;
    }
}

// The texture a unit samples, its key, or 0 when the unit is off or the texture isn't complete.
uint32_t UnitTexture(Ctx &c, unsigned unit) {
    if (!c.texEnabled[unit]) return 0;
    auto at = c.textures.find(c.bound[unit]);
    if (at == c.textures.end()) return 0;
    TexObject &t = at->second;
    const int maxLevel = t.MaxLevel();
    if (maxLevel < 0) return 0;
    if (t.paramsDirty) {
        Command cmd{};
        cmd.type = Command::texParams;
        cmd.a = t.key;
        cmd.b = t.minFilter;
        cmd.c = t.magFilter;
        cmd.d = t.wrapS;
        cmd.e[0] = int32_t(t.wrapT);
        cmd.e[1] = maxLevel;
        hle.frame.commands.push_back(std::move(cmd));
        t.paramsDirty = false;
    }
    return t.key;
}

// The state block for a draw or clear: the context's last one if nothing changed since.
uint32_t Snapshot(Ctx &c) {
    if (c.snapFrame == hle.frameSerial) return c.snap;
    Block b{};
    const Matrix &mv = c.stacks[0].back();
    PutMatrix(b, kRowModelview, mv);
    PutMatrix(b, kRowProjection, c.stacks[1].back());
    PutMatrix(b, kRowTexMatrix, c.stacks[2].back());
    PutMatrix(b, kRowTexMatrix + 4, c.stacks[3].back());
    // The normal matrix: the inverse transpose of the modelview's upper 3x3, as rows of a column-major mat3.
    const float *m = mv.m;
    const float a00 = m[0], a01 = m[4], a02 = m[8], a10 = m[1], a11 = m[5], a12 = m[9], a20 = m[2], a21 = m[6],
                a22 = m[10];
    const float c00 = a11 * a22 - a12 * a21, c01 = a12 * a20 - a10 * a22, c02 = a10 * a21 - a11 * a20;
    const float c10 = a02 * a21 - a01 * a22, c11 = a00 * a22 - a02 * a20, c12 = a01 * a20 - a00 * a21;
    const float c20 = a01 * a12 - a02 * a11, c21 = a02 * a10 - a00 * a12, c22 = a00 * a11 - a01 * a10;
    float det = a00 * c00 + a01 * c01 + a02 * c02;
    det = det != 0 ? 1 / det : 0;
    // inverse = adjugate / det, adj(i,j) = cofactor(j,i); inverse transpose (i,j) = cofactor(i,j) / det.
    // A column-major mat3 built from rows 16-18 as columns: column k holds (it(0,k), it(1,k), it(2,k)).
    const float it[3][3] = {{c00 * det, c01 * det, c02 * det},
                            {c10 * det, c11 * det, c12 * det},
                            {c20 * det, c21 * det, c22 * det}};
    for (unsigned k = 0; k < 3; k++) {
        const float col[4] = {it[0][k], it[1][k], it[2][k], 0};
        Put(b, kRowNormalMatrix + k, col);
    }
    Put(b, kRowMatAmbient, c.matAmbient);
    Put(b, kRowMatDiffuse, c.matDiffuse);
    Put(b, kRowMatSpecular, c.matSpecular);
    Put(b, kRowMatEmission, c.matEmission);
    const float misc[4] = {c.shininess, c.alphaRef, c.pointSize, c.fogDensity};
    Put(b, kRowMisc, misc);
    Put(b, kRowModelAmbient, c.modelAmbient);
    Put(b, kRowFogColor, c.fogColor);
    const float fog[4] = {c.fogStart, c.fogEnd, float(c.fogMode == kLinear ? 0 : c.fogMode == kExp ? 1 : 2),
                          float((c.alphaFunc - 0x200) & 7)};
    Put(b, kRowFog, fog);
    Put(b, kRowEnvColor, c.envColor[0]);
    Put(b, kRowEnvColor + 1, c.envColor[1]);
    Raster r = c.raster;
    uint32_t flags = 0;
    if (c.lighting) flags |= kFlagLighting;
    if (c.colorMaterial) flags |= kFlagColorMaterial;
    if (c.normalize) flags |= kFlagNormalize;
    if (c.fog) flags |= kFlagFog;
    if (c.alphaTest) flags |= kFlagAlphaTest;
    float formats[4] = {};
    for (unsigned unit = 0; unit < 2; unit++) {
        r.texture[unit] = UnitTexture(c, unit);
        if (!r.texture[unit]) continue;
        flags |= unit ? kFlagTex1 : kFlagTex0;
        const uint32_t base = c.textures[c.bound[unit]].base;
        formats[2 * unit] = base != kAlpha;
        formats[2 * unit + 1] = base == kAlpha || base == kRgba || base == kLuminanceAlpha;
    }
    for (unsigned i = 0; i < 8; i++) {
        if (!c.lightOn[i]) continue;
        flags |= kFlagLight0 << i;
        const Light &l = c.lights[i];
        const unsigned row = kRowLights + 7 * i;
        Put(b, row, l.ambient);
        Put(b, row + 1, l.diffuse);
        Put(b, row + 2, l.specular);
        Put(b, row + 3, l.position);
        Put(b, row + 4, l.direction);
        const float spot[4] = {l.exponent, l.cutoff >= 180 ? -2.0f : std::cos(l.cutoff * 3.14159265f / 180),
                               l.att[0], l.att[1]};
        Put(b, row + 5, spot);
        const float quad[4] = {l.att[2], 0, 0, 0};
        Put(b, row + 6, quad);
    }
    const float flagRow[4] = {float(flags), float(EnvCode(c.envMode[0])), float(EnvCode(c.envMode[1])), 0};
    Put(b, kRowFlags, flagRow);
    Put(b, kRowTexFormat, formats);
    hle.frame.blocks.push_back(b);
    hle.frame.rasters.push_back(r);
    c.snapFrame = hle.frameSerial;
    c.snap = uint32_t(hle.frame.blocks.size() - 1);
    return c.snap;
}

unsigned TypeBytes(uint32_t type) {
    switch (type) {
        case kByte: case kUnsignedByte: return 1;
        case kShort: case kUnsignedShort: return 2;
        default: return 4;
    }
}

// Reads array elements [first, first + count) as floats, 4 a vertex (missing ones left as they are).
// normalized: signed types map to [-1, 1] (normals), unsigned byte to [0, 1] (colours).
// size is 1-4 and stride under 2^31 (SetPointer, ArrayState); a span past the guest's RAM drops the draw.
bool Fetch(ArmCpu *cpu, const Array &a, uint32_t first, uint32_t count, float *out, bool normalized) {
    if (a.size < 1 || a.size > 4 || int32_t(a.stride) < 0) return false;
    const unsigned bytes = TypeBytes(a.type);
    const uint32_t stride = a.stride ? a.stride : a.size * bytes;
    const uint64_t span = uint64_t(count - 1) * stride + a.size * bytes;
    if (span > (64u << 20)) return false;
    hle.scratch.resize(span);
    if (!ReadBytes(cpu, a.pointer + first * stride, hle.scratch.data(), uint32_t(span))) return false;
    const uint8_t *p = hle.scratch.data();
    for (uint32_t v = 0; v < count; v++, p += stride, out += 4) {
        for (unsigned k = 0; k < a.size; k++) {
            float f;
            switch (a.type) {
                case kByte: {
                    const int8_t x = int8_t(p[k]);
                    f = normalized ? (2.0f * x + 1) / 255 : x;
                    break;
                }
                case kUnsignedByte: f = normalized ? p[k] / 255.0f : p[k]; break;
                case kShort: {
                    int16_t x;
                    memcpy(&x, p + 2 * k, 2);
                    f = normalized ? (2.0f * x + 1) / 65535 : x;
                    break;
                }
                case kFloat: memcpy(&f, p + 4 * k, 4); break;
                default: {
                    uint32_t x;
                    memcpy(&x, p + 4 * k, 4);
                    f = X(x);
                }
            }
            out[k] = f;
        }
    }
    return true;
}

// Vertices [first, first + count) of the enabled arrays (or the current values) onto the frame.
bool AddVertices(ArmCpu *cpu, Ctx &c, uint32_t first, uint32_t count) {
    std::vector<Vertex> &vs = hle.frame.vertices;
    const size_t base = vs.size();
    Vertex fill{};
    fill.pos[3] = 1;
    memcpy(fill.color, c.color, sizeof fill.color);
    memcpy(fill.tex, c.texcoord, sizeof fill.tex);
    memcpy(fill.normal, c.normal, 3 * sizeof(float));
    vs.resize(base + count, fill);
    std::vector<float> tmp(size_t(count) * 4);
    auto run = [&](const Array &a, size_t offset, bool normalized, const float *defaults) {
        for (uint32_t i = 0; i < count; i++) memcpy(&tmp[4 * i], defaults, 16);
        if (!Fetch(cpu, a, first, count, tmp.data(), normalized)) return false;
        for (uint32_t i = 0; i < count; i++)
            memcpy(reinterpret_cast<uint8_t *>(&vs[base + i]) + offset, &tmp[4 * i], 16);
        return true;
    };
    static const float pos[4] = {0, 0, 0, 1};
    if (!run(c.vertex, offsetof(Vertex, pos), false, pos)) return false;
    if (c.colors.on && !run(c.colors, offsetof(Vertex, color), true, c.color)) return false;
    for (unsigned u = 0; u < 2; u++) {
        static const float tex[4] = {0, 0, 0, 1};
        if (c.tex[u].on && !run(c.tex[u], offsetof(Vertex, tex) + 16 * u, false, tex)) return false;
    }
    const float normal[4] = {c.normal[0], c.normal[1], c.normal[2], 0};
    if (c.normals.on && !run(c.normals, offsetof(Vertex, normal), true, normal)) return false;
    return true;
}

void AddDraw(Ctx &c, uint32_t mode, uint32_t first, uint32_t count) {
    Command cmd{};
    cmd.type = Command::draw;
    cmd.a = mode;
    cmd.b = first;
    cmd.c = count;
    cmd.state = Snapshot(c);
    hle.frame.commands.push_back(std::move(cmd));
}

void DrawArrays(ArmCpu *cpu, Ctx &c, Thread &t, uint32_t mode, uint32_t first, uint32_t count) {
    if (!c.vertex.on || !count || mode > kTriangleFan || count > (1u << 20)) return;
    UseSurface(t.draw);
    const uint32_t at = uint32_t(hle.frame.vertices.size());
    if (!AddVertices(cpu, c, first, count)) {
        hle.frame.vertices.resize(at);
        return;
    }
    AddDraw(c, mode, at, count);
}

void DrawElements(ArmCpu *cpu, Ctx &c, Thread &t, uint32_t mode, uint32_t count, uint32_t type, uint32_t indices) {
    if (!c.vertex.on || !count || mode > kTriangleFan || count > (1u << 20)) return;
    if (type != kUnsignedByte && type != kUnsignedShort) return;
    const unsigned size = type == kUnsignedByte ? 1 : 2;
    std::vector<uint8_t> raw(size_t(count) * size);
    if (!ReadBytes(cpu, indices, raw.data(), uint32_t(raw.size()))) return;
    std::vector<uint32_t> index(count);
    uint32_t lo = ~0u, hi = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint16_t v = raw[i];
        if (size == 2) memcpy(&v, &raw[2 * i], 2);
        index[i] = v;
        lo = std::min<uint32_t>(lo, v);
        hi = std::max<uint32_t>(hi, v);
    }
    UseSurface(t.draw);
    std::vector<Vertex> &vs = hle.frame.vertices;
    const uint32_t at = uint32_t(vs.size());
    if (!AddVertices(cpu, c, lo, hi - lo + 1)) {
        vs.resize(at);
        return;
    }
    // Unindexed in the frame: the used range, then the indexed copies after it.
    const uint32_t out = uint32_t(vs.size());
    vs.resize(out + count);
    for (uint32_t i = 0; i < count; i++) vs[out + i] = vs[at + index[i] - lo];
    std::copy(vs.begin() + out, vs.end(), vs.begin() + at);
    vs.resize(at + count);
    AddDraw(c, mode, at, count);
}

void Clear(Ctx &c, Thread &t, uint32_t mask) {
    UseSurface(t.draw);
    Command cmd{};
    cmd.type = Command::clear;
    cmd.a = mask;
    cmd.b = c.clearStencil;
    memcpy(cmd.f, c.clearColor, sizeof c.clearColor);
    cmd.f[4] = c.clearDepth;
    cmd.state = Snapshot(c);
    hle.frame.commands.push_back(std::move(cmd));
}

// A GL error, kept until glGetError when none is pending.
void SetError(Ctx &c, uint32_t error) {
    if (!c.error) c.error = error;
}
constexpr uint32_t kInvalidValue = 0x0501;

bool ValidAlignment(uint32_t a) { return a == 1 || a == 2 || a == 4 || a == 8; }
uint32_t Alignment(uint32_t a) { return ValidAlignment(a) ? a : 4; }

uint32_t Expand(uint32_t v, unsigned bits) { return bits == 8 ? v : (v * 255 + ((1u << bits) - 1) / 2) / ((1u << bits) - 1); }

// Guest pixels in format and type to RGBA8; base is the GL base format the texture environment sees.
bool Unpack(ArmCpu *cpu, Ctx &c, uint32_t pointer, uint32_t width, uint32_t height, uint32_t format, uint32_t type,
            std::vector<uint8_t> &rgba) {
    unsigned bytes;
    switch (format) {
        case kRgba: bytes = type == kUnsignedByte ? 4 : 2; break;
        case kRgb: bytes = type == kUnsignedByte ? 3 : 2; break;
        case kLuminanceAlpha: bytes = 2; break;
        case kAlpha: case kLuminance: bytes = 1; break;
        default: return false;
    }
    rgba.assign(size_t(width) * height * 4, 0);
    if (!pointer) return true;
    const uint64_t align = Alignment(c.unpackAlignment);
    const uint64_t row = (uint64_t(width) * bytes + align - 1) / align * align;
    if (row * height > (64u << 20)) return false;
    std::vector<uint8_t> raw(row * height);
    if (!ReadBytes(cpu, pointer, raw.data(), uint32_t(raw.size()))) return false;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t *p = raw.data() + y * row;
        uint8_t *o = rgba.data() + size_t(y) * width * 4;
        for (uint32_t x = 0; x < width; x++, o += 4) {
            uint32_t r = 0, g = 0, b = 0, a = 255;
            if (bytes == 2 && type != kUnsignedByte) {
                const uint32_t v = p[2 * x] | (p[2 * x + 1] << 8);
                if (type == k565) r = Expand(v >> 11, 5), g = Expand((v >> 5) & 63, 6), b = Expand(v & 31, 5);
                else if (type == k4444)
                    r = Expand(v >> 12, 4), g = Expand((v >> 8) & 15, 4), b = Expand((v >> 4) & 15, 4),
                    a = Expand(v & 15, 4);
                else if (type == k5551)
                    r = Expand(v >> 11, 5), g = Expand((v >> 6) & 31, 5), b = Expand((v >> 1) & 31, 5),
                    a = (v & 1) ? 255 : 0;
            } else {
                const uint8_t *q = p + x * bytes;
                switch (format) {
                    case kRgba: r = q[0], g = q[1], b = q[2], a = q[3]; break;
                    case kRgb: r = q[0], g = q[1], b = q[2]; break;
                    case kLuminance: r = g = b = q[0]; break;
                    case kLuminanceAlpha: r = g = b = q[0], a = q[1]; break;
                    case kAlpha: a = q[0]; break;
                }
            }
            o[0] = uint8_t(r), o[1] = uint8_t(g), o[2] = uint8_t(b), o[3] = uint8_t(a);
        }
    }
    return true;
}

TexObject &Bound(Ctx &c) {
    TexObject &t = c.textures[c.bound[c.activeTexture]];
    if (!t.key) t.key = hle.nextTexture++;
    return t;
}

void TexLevel(Ctx &c, TexObject &t, uint32_t level, uint32_t width, uint32_t height, uint32_t base,
              std::vector<uint8_t> &&rgba) {
    if (level >= 12) return;
    t.width[level] = width;
    t.height[level] = height;
    t.levels |= 1u << level;
    if (level == 0) t.base = base;
    t.paramsDirty = true;
    Command cmd{};
    cmd.type = Command::texImage;
    cmd.a = t.key;
    cmd.b = level;
    cmd.c = width;
    cmd.d = height;
    cmd.data = std::move(rgba);
    hle.frame.commands.push_back(std::move(cmd));
    c.Dirty();
}

// Paletted (OES_compressed_paletted_texture) and PVRTC (IMG_texture_compression_pvrtc) images.
void CompressedImage(ArmCpu *cpu, Ctx &c, int32_t level, uint32_t format, uint32_t width, uint32_t height,
                     uint32_t size, uint32_t pointer) {
    std::vector<uint8_t> raw(size);
    if (!size || size > (8u << 20) || !ReadBytes(cpu, pointer, raw.data(), size)) return;
    TexObject &t = Bound(c);
    if (format >= 0x8C00 && format <= 0x8C03) {
        // The guest driver takes only power-of-two sizes; the decoder's twiddling relies on it.
        if (level < 0 || (width & (width - 1)) || (height & (height - 1))) return SetError(c, kInvalidValue);
        const bool twoBit = format & 1;
        const uint32_t need = std::max(width, twoBit ? 16u : 8u) * std::max(height, 8u) * (twoBit ? 2 : 4) / 8;
        if (size < need) return;
        std::vector<uint8_t> rgba(size_t(width) * height * 4);
        pvr::PVRTDecompressPVRTC(raw.data(), twoBit, width, height, rgba.data());
        if (format < 0x8C02)
            for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
        TexLevel(c, t, uint32_t(level), width, height, format < 0x8C02 ? kRgb : kRgba, std::move(rgba));
        return;
    }
    if (format < 0x8B90 || format > 0x8B99) return;
    const bool four = format < 0x8B95;
    const unsigned entry[] = {3, 4, 2, 2, 2};
    const unsigned kind = (format - 0x8B90) % 5;
    const unsigned entries = four ? 16 : 256;
    const uint32_t paletteBytes = entries * entry[kind];
    if (size < paletteBytes) return;
    uint32_t palette[256];
    for (unsigned i = 0; i < entries; i++) {
        const uint8_t *q = raw.data() + i * entry[kind];
        uint32_t r, g, b, a = 255;
        const uint32_t v = q[0] | (q[1] << 8);
        switch (kind) {
            case 0: r = q[0], g = q[1], b = q[2]; break;
            case 1: r = q[0], g = q[1], b = q[2], a = q[3]; break;
            case 2: r = Expand(v >> 11, 5), g = Expand((v >> 5) & 63, 6), b = Expand(v & 31, 5); break;
            case 3:
                r = Expand(v >> 12, 4), g = Expand((v >> 8) & 15, 4), b = Expand((v >> 4) & 15, 4), a = Expand(v & 15, 4);
                break;
            default:
                r = Expand(v >> 11, 5), g = Expand((v >> 6) & 31, 5), b = Expand((v >> 1) & 31, 5), a = (v & 1) ? 255 : 0;
        }
        palette[i] = r | (g << 8) | (b << 16) | (a << 24);
    }
    const uint32_t base = kind == 0 || kind == 2 ? kRgb : kRgba;
    const int levels = level <= 0 ? 1 - level : 1;
    uint32_t at = paletteBytes, w = width, h = height;
    for (int l = 0; l < levels; l++) {
        const uint32_t texels = w * h;
        const uint32_t bytes = four ? (texels + 1) / 2 : texels;
        if (at + bytes > size) return;
        std::vector<uint8_t> rgba(size_t(texels) * 4);
        for (uint32_t i = 0; i < texels; i++) {
            const uint8_t byte = raw[at + (four ? i / 2 : i)];
            const uint32_t index = four ? ((i & 1) ? byte & 15 : byte >> 4) : byte;
            memcpy(&rgba[4 * i], &palette[index], 4);
        }
        TexLevel(c, t, level <= 0 ? uint32_t(l) : uint32_t(level), w, h, base, std::move(rgba));
        at += bytes;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
}

void SetCap(Ctx &c, uint32_t cap, bool on) {
    Raster &r = c.raster;
    switch (cap) {
        case kTexture2d: c.texEnabled[c.activeTexture] = on; break;
        case kCullFace: r.cull = on; break;
        case kLighting: c.lighting = on; break;
        case kColorMaterial: c.colorMaterial = on; break;
        case kFog: c.fog = on; break;
        case kDepthTest: r.depthTest = on; break;
        case kStencilTest: r.stencilTest = on; break;
        case kNormalize: case kRescaleNormal: c.normalize = on; break;
        case kAlphaTest: c.alphaTest = on; break;
        case kBlend: r.blend = on; break;
        case kScissorTest: r.scissorTest = on; break;
        case kPolygonOffsetFill: r.polygonOffsetFill = on; break;
        default:
            if (cap >= kLight0 && cap < kLight0 + 8) c.lightOn[cap - kLight0] = on;
            return;  // dither, multisample, smoothing, logic op: nothing to do on the host
    }
    c.Dirty();
}

Array *ClientArray(Ctx &c, uint32_t array) {
    switch (array) {
        case kVertexArray: return &c.vertex;
        case kNormalArray: return &c.normals;
        case kColorArray: return &c.colors;
        case kTexCoordArray: return &c.tex[c.clientTexture];
        default: return nullptr;
    }
}

// size from lo to hi components (GL ES 1.0: vertex and texture 2-4, colour 4, normal 3) and stride >= 0, else
// GL_INVALID_VALUE and the array stays as it was.
void SetPointer(Ctx &c, Array &a, uint32_t lo, uint32_t hi, uint32_t size, uint32_t type, uint32_t stride,
                uint32_t pointer) {
    if (size < lo || size > hi || int32_t(stride) < 0) return SetError(c, kInvalidValue);
    a.size = size;
    a.type = type;
    a.stride = stride;
    a.pointer = pointer;
}

void LightParam(Ctx &c, uint32_t light, uint32_t pname, const float *v) {
    if (light < kLight0 || light >= kLight0 + 8) return;
    Light &l = c.lights[light - kLight0];
    const Matrix &mv = c.stacks[0].back();
    switch (pname) {
        case kAmbient: memcpy(l.ambient, v, 16); break;
        case kDiffuse: memcpy(l.diffuse, v, 16); break;
        case kSpecular: memcpy(l.specular, v, 16); break;
        case kPosition: mv.Apply(v, l.position); break;
        case kSpotDirection: {
            const float d[4] = {v[0], v[1], v[2], 0};
            mv.Apply(d, l.direction);
            break;
        }
        case kSpotExponent: l.exponent = v[0]; break;
        case kSpotCutoff: l.cutoff = v[0]; break;
        case kConstantAtt: l.att[0] = v[0]; break;
        case kLinearAtt: l.att[1] = v[0]; break;
        case kQuadraticAtt: l.att[2] = v[0]; break;
        default: return;
    }
    c.Dirty();
}

void MaterialParam(Ctx &c, uint32_t pname, const float *v) {
    switch (pname) {
        case kAmbient: memcpy(c.matAmbient, v, 16); break;
        case kDiffuse: memcpy(c.matDiffuse, v, 16); break;
        case kAmbientAndDiffuse: memcpy(c.matAmbient, v, 16), memcpy(c.matDiffuse, v, 16); break;
        case kSpecular: memcpy(c.matSpecular, v, 16); break;
        case kEmission: memcpy(c.matEmission, v, 16); break;
        case kShininess: c.shininess = v[0]; break;
        default: return;
    }
    c.Dirty();
}

// pname's value count for the vector forms of light, material, fog and the light model.
unsigned Count(uint32_t pname) {
    switch (pname) {
        case kAmbient: case kDiffuse: case kSpecular: case kPosition: case kEmission: case kAmbientAndDiffuse:
        case kLightModelAmbient: case kFogColor: case kTexEnvColor:
            return 4;
        case kSpotDirection: return 3;
        default: return 1;
    }
}

void FogParam(Ctx &c, uint32_t pname, const float *v, uint32_t raw) {
    switch (pname) {
        case kFogMode: c.fogMode = raw; break;
        case kFogDensity: c.fogDensity = v[0]; break;
        case kFogStart: c.fogStart = v[0]; break;
        case kFogEnd: c.fogEnd = v[0]; break;
        case kFogColor: memcpy(c.fogColor, v, 16); break;
        default: return;
    }
    c.Dirty();
}

void TexParam(Ctx &c, uint32_t pname, uint32_t value) {
    TexObject &t = Bound(c);
    switch (pname) {
        case kMinFilter: t.minFilter = value; break;
        case kMagFilter: t.magFilter = value; break;
        case kWrapS: t.wrapS = value; break;
        case kWrapT: t.wrapT = value; break;
        default: return;
    }
    t.paramsDirty = true;
    c.Dirty();
}

void MultMatrix(Ctx &c, const Matrix &m) {
    c.Top() = c.Top() * m;
    c.Dirty();
}

// Texels first used by a draw now: uploads since each enabled unit's texture was last drawn with.
uint64_t TakeFreshTexels(Ctx &c) {
    uint64_t texels = 0;
    for (unsigned unit = 0; unit < 2; unit++) {
        if (!c.texEnabled[unit]) continue;
        auto at = c.textures.find(c.bound[unit]);
        if (at == c.textures.end()) continue;
        texels += at->second.freshTexels;
        at->second.freshTexels = 0;
    }
    return texels;
}

// The guest time the guest driver takes for the call (gles_hle_charges.h, fitted on Exact traces), as core
// clocks. r as the call had it (before the result goes into r0).
uint64_t Charge(ArmCpu *cpu, int index, const uint32_t *r, uint64_t freshTexels) {
    static_assert(sizeof(kExportCharges) / sizeof(kExportCharges[0]) == kExports, "one charge an export");
    const uint32_t va = kExportTable[index].va;
    if (va == 0x162c9a4 || va == 0x162ca48) {  // glDrawArrays(mode, first, count), glDrawElements(mode, count, ...)
        const uint64_t vertices = va == 0x162c9a4 ? r[2] : r[1];
        return kDrawFixed[r[0] < 7 ? r[0] : 4] + ((vertices * kDrawPerVertex256 + freshTexels * kDrawPerTexel256) >> 8);
    }
    const ExportCharge &e = kExportCharges[index];
    if (!e.perUnit256) return e.fixed;
    uint64_t units = 0;
    if (va == 0x1628028) units = uint64_t(r[3]) * Arg(cpu, r, 4);  // glTexImage2D: texels
    else if (va == 0x1628334) units = uint64_t(Arg(cpu, r, 4)) * Arg(cpu, r, 5);  // glTexSubImage2D: texels
    else if (va == 0x162866c) units = Arg(cpu, r, 6);  // glCompressedTexImage2D: bytes
    else if (va == 0x1633270) units = uint64_t(r[2]) * r[3];  // glReadPixels: pixels
    return e.fixed + ((units * e.perUnit256) >> 8);
}

// glReadPixels(x, y, w, h, format, type, pixels) from the current draw surface: RGBA/UNSIGNED_BYTE or the
// 2700G's own RGB/UNSIGNED_SHORT_5_6_5 (OES_read_format), each pixel cut to the 565 the chip keeps, rows bottom
// first at the pack alignment. Waits for the renderer. False when the guest's buffer isn't all mapped RAM, for the
// guest's driver to take it with its page faults.
bool ReadPixels(ArmCpu *cpu, Ctx &c, const Thread &t, const uint32_t *r) {
    const int32_t x = int32_t(r[0]), y = int32_t(r[1]);
    const uint32_t width = r[2], height = r[3], format = Arg(cpu, r, 4), type = Arg(cpu, r, 5), to = Arg(cpu, r, 6);
    const bool rgba = format == kRgba && type == kUnsignedByte, rgb565 = format == kRgb && type == k565;
    if (!width || !height || width > 2048 || height > 2048 || !(rgba || rgb565) || !t.draw) return true;
    const uint32_t bytes = rgba ? 4 : 2;
    const uint64_t align = Alignment(c.packAlignment);
    const uint64_t row64 = (uint64_t(width) * bytes + align - 1) / align * align;
    // Under 17 MB with width and height at most 2048 and the alignment at most 8.
    const uint32_t row = uint32_t(row64), total = uint32_t(row64 * (height - 1) + width * bytes);
    if (!cpuInspectWritableRamRange(cpu, to, total, false)) return false;
    UseSurface(t.draw);
    Command cmd{};
    cmd.type = Command::readPixels;
    cmd.e[0] = x, cmd.e[1] = y, cmd.e[2] = int32_t(width), cmd.e[3] = int32_t(height);
    cmd.out = std::make_shared<std::vector<uint8_t>>();
    auto pixels = cmd.out;
    hle.frame.commands.push_back(std::move(cmd));
    hle.renderer->Wait(hle.renderer->Run(hle.frame, 0, nullptr));
    hle.frameSerial++;
    hle.frameSurface = 0;
    hle.readPixels++;
    if (pixels->size() < size_t(width) * height * 4) return true;
    std::vector<uint8_t> out(total);
    for (uint32_t line = 0; line < height; line++) {
        const uint8_t *p = pixels->data() + size_t(line) * width * 4;
        uint8_t *q = out.data() + size_t(line) * row;
        for (uint32_t i = 0; i < width; i++, p += 4) {
            const uint32_t r5 = p[0] >> 3, g6 = p[1] >> 2, b5 = p[2] >> 3;
            if (rgba) {
                q[4 * i] = uint8_t(Expand(r5, 5)), q[4 * i + 1] = uint8_t(Expand(g6, 6));
                q[4 * i + 2] = uint8_t(Expand(b5, 5)), q[4 * i + 3] = 255;
            } else {
                const uint16_t v = uint16_t(r5 << 11 | g6 << 5 | b5);
                q[2 * i] = uint8_t(v), q[2 * i + 1] = uint8_t(v >> 8);
            }
        }
    }
    // Row padding is left as it was, as the guest driver does.
    const uint32_t used = width * bytes;
    for (uint32_t line = 0; line < height; line++) {
        const uint32_t start = line * row;
        for (uint32_t i = start; i < start + used;) {
            const uint32_t n = std::min(4u, start + used - i);
            if (n == 4 && !((to + i) & 3)) {
                uint32_t word;
                memcpy(&word, out.data() + i, 4);
                cpuMemOpExternal(cpu, &word, to + i, 4, true);
                i += 4;
            } else {
                cpuMemOpExternal(cpu, out.data() + i, to + i, 1, true);
                i++;
            }
        }
    }
    return true;
}

// Queues the frame and, for a surface, its write into the guest's current back buffer as RGB565 (ResolveLocal
// writes it). The guest surface keeps the GL size at +0x60 and +0x64 and the turn into the buffer at +0x70 (0, 90,
// 180 or 270); the buffer's own size is at +0x24 and +0x28, its stride at +0x90 and the buffer being drawn at +0x8c
// (its physical address at +0x18).
void Present(ArmCpu *cpu, uint32_t surface) {
    std::shared_ptr<Readback> out;
    uint32_t pa = 0, stride = 0;
    auto s = hle.surfaces.find(surface);
    if (s != hle.surfaces.end() && hle.localWrite) {
        Readback b;
        b.width = s->second.first;
        b.height = s->second.second;
        b.rotation = Read32(cpu, surface + 0x70);
        b.bufferWidth = Read32(cpu, surface + 0x24);
        b.bufferHeight = Read32(cpu, surface + 0x28);
        const bool turned = b.rotation == 90 || b.rotation == 270;
        const uint32_t buffer = Read32(cpu, surface + 0x8c);
        pa = buffer ? Read32(cpu, buffer + 0x18) : 0;
        stride = Read32(cpu, surface + 0x90);
        b.pitch = stride / 2;
        if ((turned ? b.height : b.width) == b.bufferWidth && (turned ? b.width : b.height) == b.bufferHeight &&
            b.bufferHeight && pa && stride >= b.bufferWidth * 2 && stride <= 8192 && !(stride & 1))
            out = std::make_shared<Readback>(std::move(b));
    }
    const uint64_t ticket = hle.renderer->Run(hle.frame, surface, out);
    hle.frameSerial++;
    hle.frameSurface = 0;
    if (!out) return;
    Hle::Pending p{ticket, pa, pa + stride * (out->bufferHeight - 1) + out->bufferWidth * 2, stride, out};
    // A queued frame for the same buffer is overdrawn whole; one partly over it is written first.
    for (size_t i = 0; i < hle.pending.size();) {
        Hle::Pending &q = hle.pending[i];
        if (q.pa == p.pa && q.end == p.end && q.stride == p.stride) {
            hle.pending.erase(hle.pending.begin() + i);
            hle.superseded++;
        } else if (q.pa < p.end && p.pa < q.end) {
            ResolveLocalSlow(q.pa, q.end);
        } else {
            i++;
        }
    }
    hle.pending.push_back(std::move(p));
    localPending = true;
    if (hle.localDirty) hle.localDirty(hle.localOwner);
}

// Starts the frame over at the next draw (a context or surface going away).
void Flush() {
    if (!hle.renderer || hle.frame.commands.empty()) return;
    hle.renderer->Run(hle.frame, 0, nullptr);
    hle.frameSerial++;
    hle.frameSurface = 0;
}

// The current guest process (WinCE KData ahSys[SH_CURPROC], what GetCurrentProcessId reads).
uint32_t ProcessKey(ArmCpu *cpu) { return Read32(cpu, 0xffffc80cu); }

// Forgets a context: its host textures go on the renderer thread, threads it was current on lose it.
void DropContext(std::unordered_map<uint32_t, std::unique_ptr<Ctx>>::iterator at) {
    if (at->second && hle.renderer) {
        for (auto &t : at->second->textures) {
            if (!t.second.key) continue;
            Command cmd{};
            cmd.type = Command::texDelete;
            cmd.a = t.second.key;
            hle.frame.commands.push_back(std::move(cmd));
        }
        Flush();
    }
    for (auto t = hle.threads.begin(); t != hle.threads.end();)
        t = t->second.context == at->first ? hle.threads.erase(t) : std::next(t);
    hle.owners.erase(at->first);
    hle.contexts.erase(at);
}

void DropSurface(uint32_t surface) {
    if (hle.surfaces.erase(surface) && hle.renderer) {
        Flush();
        hle.renderer->DropSurface(surface);
    }
}

// eglTerminate: the process's contexts and the surfaces its threads drew to go, as in the guest's driver.
// Contexts from a loaded session whose process isn't known yet stay.
void Terminate(uint32_t process) {
    std::vector<uint32_t> surfaces;
    for (auto at = hle.contexts.begin(); at != hle.contexts.end();) {
        auto owner = hle.owners.find(at->first);
        if (owner == hle.owners.end() || owner->second != process) {
            ++at;
            continue;
        }
        for (auto &t : hle.threads)
            if (t.second.context == at->first && t.second.draw) surfaces.push_back(t.second.draw);
        DropContext(at++);
    }
    for (uint32_t s : surfaces) DropSurface(s);
    UpdateArmed();
}

// EGL calls the HLE watches before the guest's code runs them.
void Egl(ArmCpu *cpu, uint32_t va, const uint32_t *r) {
    switch (va) {
        case 0x162e0a0:  // eglCreateContext(dpy, config, share, attribs)
            if (mode == Mode::on && EnsureRenderer()) hle.creates++;
            break;
        case 0x162e328: {  // eglMakeCurrent(dpy, draw, read, ctx)
            const uint32_t key = ThreadKey(cpu);
            if (!r[3]) {
                hle.threads.erase(key);
                break;
            }
            auto at = hle.contexts.find(r[3]);
            // A handle another process made: that one has gone (or reuses the number), so it's a new context.
            const uint32_t process = ProcessKey(cpu);
            auto owner = hle.owners.find(r[3]);
            if (at != hle.contexts.end() && owner != hle.owners.end() && owner->second != process) {
                DropContext(at);
                UpdateArmed();
                at = hle.contexts.end();
            }
            hle.owners[r[3]] = process;
            if (at == hle.contexts.end()) {
                std::unique_ptr<Ctx> c;
                if (hle.creates && hle.renderer) {
                    hle.creates--;
                    c = std::make_unique<Ctx>();
                }
                const bool host = bool(c);
                at = hle.contexts.emplace(r[3], std::move(c)).first;
                if (host) UpdateArmed();
            }
            hle.threads[key] = Thread{r[3], r[1]};
            if (!at->second || !r[1]) break;
            const uint32_t width = Read32(cpu, r[1] + 0x60), height = Read32(cpu, r[1] + 0x64);
            if (width && height && width <= 2048 && height <= 2048) hle.surfaces[r[1]] = {width, height};
            Ctx &c = *at->second;
            if (!c.viewportSet) {
                c.viewportSet = true;
                c.raster.viewport[2] = c.raster.scissor[2] = int32_t(width);
                c.raster.viewport[3] = c.raster.scissor[3] = int32_t(height);
                c.Dirty();
            }
            break;
        }
        case kSwapBuffers: {  // eglSwapBuffers(dpy, surface)
            Thread *t = nullptr;
            if (Current(cpu, &t) && t->draw == r[1]) Present(cpu, r[1]);
            break;
        }
        case 0x162e248: {  // eglDestroyContext(dpy, ctx)
            auto at = hle.contexts.find(r[1]);
            if (at == hle.contexts.end()) break;
            DropContext(at);
            UpdateArmed();
            break;
        }
        case 0x162ddf8: DropSurface(r[1]); break;  // eglDestroySurface(dpy, surface)
        case 0x162d148: Terminate(ProcessKey(cpu)); break;  // eglTerminate(dpy)
    }
}

}  // namespace

void SetLocalMemory(void *owner, LocalWrite write, LocalDirty dirty) {
    if (!owner) {
        hle.pending.clear();
        localPending = false;
    }
    hle.localOwner = owner;
    hle.localWrite = write;
    hle.localDirty = dirty;
}

bool localPending = false;

void ResetContexts() {
    while (!hle.contexts.empty()) DropContext(hle.contexts.begin());
    while (!hle.surfaces.empty()) DropSurface(hle.surfaces.begin()->first);
    hle.threads.clear();
    hle.owners.clear();
    hle.creates = 0;
    UpdateArmed();
}

void ResolveLocalSlow(uint32_t first, uint32_t end) {
    for (size_t i = 0; i < hle.pending.size();) {
        if (!(hle.pending[i].pa < end && first < hle.pending[i].end)) {
            i++;
            continue;
        }
        Hle::Pending p = std::move(hle.pending[i]);
        hle.pending.erase(hle.pending.begin() + i);
        const auto start = std::chrono::steady_clock::now();
        hle.renderer->Wait(p.ticket);
        const uint64_t ns = uint64_t(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
        const bool all = first == 0 && end == ~0u;
        (all ? hle.allWrites : hle.rangeWrites)++;
        (all ? hle.allWaitNs : hle.rangeWaitNs) += ns;
        hle.resolves++;
        const Readback &b = *p.out;
        if (b.packed.empty() || !hle.localWrite) continue;
        for (uint32_t y = 0; y < b.bufferHeight; y++)
            hle.localWrite(hle.localOwner, p.pa + y * p.stride, b.packed.data() + size_t(y) * b.pitch,
                           b.bufferWidth * 2);
    }
    localPending = !hle.pending.empty();
}

bool Call(ArmCpu *cpu, int index, uint32_t *r, uint32_t, uint64_t *clocks) {
    CountCall(index, r);
    static const bool debug = getenv("FROND_GLES_HLE_DEBUG");
    if (debug)
        fprintf(stderr, "gles hle: %s %08x %08x %08x %08x | %08x %08x %08x %08x %08x\n", kExportTable[index].name, r[0],
                r[1], r[2], r[3], Read32(cpu, r[13]), Read32(cpu, r[13] + 4), Read32(cpu, r[13] + 8),
                Read32(cpu, r[13] + 12), Read32(cpu, r[13] + 16));
    if (mode == Mode::trace || !(mode == Mode::on || hostContexts)) return false;
    const uint32_t va = kExportTable[index].va;
    if (va >= 0x162cf80 && va <= 0x162e914) {
        Egl(cpu, va, r);
        hle.passed++;
        return false;
    }
    Thread *t = nullptr;
    Ctx *cp = Current(cpu, &t);
    if (!cp) {
        hle.passed++;
        return false;
    }
    Ctx &c = *cp;
    uint32_t result = 0;
    uint64_t freshTexels = 0;
    float v[4];
    switch (va) {
        case 0x16222c8: c.raster.depthMask = r[0] != 0; c.Dirty(); break;  // glDepthMask
        case 0x162231c:  // glColorMask
            for (unsigned i = 0; i < 4; i++) c.raster.colorMask[i] = r[i] != 0;
            c.Dirty();
            break;
        case 0x1622360: c.raster.stencilWriteMask = r[0]; c.Dirty(); break;  // glStencilMask
        case 0x1622380:  // glClearColorx
            for (unsigned i = 0; i < 4; i++) c.clearColor[i] = std::fmin(std::fmax(X(r[i]), 0.0f), 1.0f);
            break;
        case 0x1622450: c.clearDepth = std::fmin(std::fmax(X(r[0]), 0.0f), 1.0f); break;  // glClearDepthx
        case 0x1622490: c.clearStencil = r[0]; break;  // glClearStencil
        case 0x16224b0: break;  // glSampleCoveragex
        case 0x16224f8:  // glPixelStorei
            if ((r[0] == kUnpackAlignment || r[0] == kPackAlignment) && !ValidAlignment(r[1]))
                SetError(c, kInvalidValue);
            else if (r[0] == kUnpackAlignment) c.unpackAlignment = r[1];
            else if (r[0] == kPackAlignment) c.packAlignment = r[1];
            break;
        case 0x1622e0c:  // glScissor
            for (unsigned i = 0; i < 4; i++) c.raster.scissor[i] = int32_t(r[i]);
            c.Dirty();
            break;
        case 0x1623064: Clear(c, *t, r[0]); break;  // glClear
        case 0x1623128:  // glViewport
            for (unsigned i = 0; i < 4; i++) c.raster.viewport[i] = int32_t(r[i]);
            c.Dirty();
            break;
        case 0x1623260:  // glDepthRangex
            c.raster.depthRange[0] = std::fmin(std::fmax(X(r[0]), 0.0f), 1.0f);
            c.raster.depthRange[1] = std::fmin(std::fmax(X(r[1]), 0.0f), 1.0f);
            c.Dirty();
            break;
        case 0x16232a8:    // glFrustumx(l, r, b, t, n, f)
        case 0x1623540: {  // glOrthox
            const float l = X(r[0]), rr = X(r[1]), b = X(r[2]), tp = X(r[3]), n = X(Arg(cpu, r, 4)),
                        f = X(Arg(cpu, r, 5));
            if (l == rr || b == tp || n == f) break;
            Matrix m{};
            if (va == 0x16232a8) {
                m.m[0] = 2 * n / (rr - l);
                m.m[5] = 2 * n / (tp - b);
                m.m[8] = (rr + l) / (rr - l);
                m.m[9] = (tp + b) / (tp - b);
                m.m[10] = -(f + n) / (f - n);
                m.m[11] = -1;
                m.m[14] = -2 * f * n / (f - n);
            } else {
                m.m[0] = 2 / (rr - l);
                m.m[5] = 2 / (tp - b);
                m.m[10] = -2 / (f - n);
                m.m[12] = -(rr + l) / (rr - l);
                m.m[13] = -(tp + b) / (tp - b);
                m.m[14] = -(f + n) / (f - n);
                m.m[15] = 1;
            }
            MultMatrix(c, m);
            break;
        }
        case 0x162369c:    // glLoadMatrixx
        case 0x16236f4: {  // glMultMatrixx
            uint32_t raw[16];
            if (!ReadBytes(cpu, r[0], raw, sizeof raw)) break;
            Matrix m;
            for (unsigned i = 0; i < 16; i++) m.m[i] = X(raw[i]);
            if (va == 0x162369c) {
                c.Top() = m;
                c.Dirty();
            } else {
                MultMatrix(c, m);
            }
            break;
        }
        case 0x162374c: {  // glRotatex(angle, x, y, z)
            float x = X(r[1]), y = X(r[2]), z = X(r[3]);
            const float len = std::sqrt(x * x + y * y + z * z);
            if (len == 0) break;
            x /= len, y /= len, z /= len;
            const float a = X(r[0]) * 3.14159265358979f / 180, s = std::sin(a), co = std::cos(a), k = 1 - co;
            Matrix m = Matrix::Identity();
            m.m[0] = x * x * k + co, m.m[4] = x * y * k - z * s, m.m[8] = x * z * k + y * s;
            m.m[1] = y * x * k + z * s, m.m[5] = y * y * k + co, m.m[9] = y * z * k - x * s;
            m.m[2] = x * z * k - y * s, m.m[6] = y * z * k + x * s, m.m[10] = z * z * k + co;
            MultMatrix(c, m);
            break;
        }
        case 0x1623a4c: {  // glScalex
            Matrix m = Matrix::Identity();
            m.m[0] = X(r[0]), m.m[5] = X(r[1]), m.m[10] = X(r[2]);
            MultMatrix(c, m);
            break;
        }
        case 0x1623ab4: {  // glTranslatex
            Matrix m = Matrix::Identity();
            m.m[12] = X(r[0]), m.m[13] = X(r[1]), m.m[14] = X(r[2]);
            MultMatrix(c, m);
            break;
        }
        case 0x1623b1c:  // glPopMatrix
            if (c.Stack().size() > 1) c.Stack().pop_back();
            c.Dirty();
            break;
        case 0x1623b40:  // glPushMatrix
            if (c.Stack().size() < 32) c.Stack().push_back(c.Top());
            break;
        case 0x1623b64: c.Top() = Matrix::Identity(); c.Dirty(); break;  // glLoadIdentity
        case 0x1623e5c:  // glMatrixMode
            if (r[0] == kModelview) c.matrixMode = 0;
            else if (r[0] == kProjection) c.matrixMode = 1;
            else if (r[0] == kTexture) c.matrixMode = 2 + c.activeTexture;
            break;
        case 0x1624154: case 0x1624180: break;  // glFinish, glFlush
        case 0x1624194: result = c.error, c.error = 0; break;  // glGetError
        case 0x1624450: case 0x16247b0:  // glGetIntegerv, glGetString: the guest's answers for now
            hle.passed++;
            return false;
        case 0x1624864: break;  // glHint
        case 0x16248c8: c.raster.lineWidth = X(r[0]); c.Dirty(); break;  // glLineWidthx
        case 0x16249f8: c.pointSize = X(r[0]); c.Dirty(); break;  // glPointSizex
        case 0x1625a40: SetCap(c, r[0], true); break;  // glEnable
        case 0x1625d50: SetCap(c, r[0], false); break;  // glDisable
        case 0x1626060: c.alphaFunc = r[0]; c.alphaRef = std::fmin(std::fmax(X(r[1]), 0.0f), 1.0f); c.Dirty(); break;
        case 0x16260fc: c.raster.blendSrc = r[0]; c.raster.blendDst = r[1]; c.Dirty(); break;  // glBlendFunc
        case 0x1626284: c.raster.cullFace = r[0]; c.Dirty(); break;  // glCullFace
        case 0x1626300: c.raster.depthFunc = r[0]; c.Dirty(); break;  // glDepthFunc
        case 0x1626364: c.raster.frontFace = r[0]; c.Dirty(); break;  // glFrontFace
        case 0x16263c8: break;  // glLogicOp
        case 0x1626430:  // glPolygonOffsetx
            c.raster.polygonOffset[0] = X(r[0]), c.raster.polygonOffset[1] = X(r[1]);
            c.Dirty();
            break;
        case 0x1626494: c.raster.flat = r[0] == kFlat; c.Dirty(); break;  // glShadeModel
        case 0x1626504:  // glStencilFunc
            c.raster.stencilFunc = r[0], c.raster.stencilRef = r[1], c.raster.stencilMask = r[2];
            c.Dirty();
            break;
        case 0x1626550:  // glStencilOp
            c.raster.stencilFail = r[0], c.raster.stencilZfail = r[1], c.raster.stencilZpass = r[2];
            c.Dirty();
            break;
        case 0x16266c4:  // glActiveTexture
            if (r[0] - kTexture0 < 2) c.activeTexture = r[0] - kTexture0;
            if (c.matrixMode >= 2) c.matrixMode = 2 + c.activeTexture;
            break;
        case 0x1627114:  // glGenTextures: the guest hands out the names
            hle.passed++;
            return false;
        case 0x1627168:  // glTexEnvxv(target, pname, params)
            if (r[1] == kTexEnvColor) {
                ReadFixed(cpu, r[2], c.envColor[c.activeTexture], 4);
                c.Dirty();
            } else if (r[1] == kTexEnvMode) {
                c.envMode[c.activeTexture] = Read32(cpu, r[2]);
                c.Dirty();
            }
            break;
        case 0x1627364:  // glTexEnvx
            if (r[1] == kTexEnvMode) {
                c.envMode[c.activeTexture] = r[2];
                c.Dirty();
            }
            break;
        case 0x1627580: TexParam(c, r[1], r[2]); break;  // glTexParameterx
        case 0x1627fd8:  // glBindTexture
            c.bound[c.activeTexture] = r[1];
            c.Dirty();
            break;
        case 0x1628028: {  // glTexImage2D(target, level, internal, w, h, border, format, type, pixels)
            const uint32_t width = r[3], height = Arg(cpu, r, 4), format = Arg(cpu, r, 6), type = Arg(cpu, r, 7);
            Bound(c).freshTexels += uint64_t(width) * height;
            if (!width || !height || width > 2048 || height > 2048) break;
            std::vector<uint8_t> rgba;
            if (!Unpack(cpu, c, Arg(cpu, r, 8), width, height, format, type, rgba)) break;
            TexLevel(c, Bound(c), r[1], width, height, format, std::move(rgba));
            break;
        }
        case 0x1628334: {  // glTexSubImage2D(target, level, x, y, w, h, format, type, pixels)
            const uint32_t width = Arg(cpu, r, 4), height = Arg(cpu, r, 5);
            Bound(c).freshTexels += uint64_t(width) * height;
            if (!width || !height || width > 2048 || height > 2048) break;
            std::vector<uint8_t> rgba;
            if (!Unpack(cpu, c, Arg(cpu, r, 8), width, height, Arg(cpu, r, 6), Arg(cpu, r, 7), rgba)) break;
            Command cmd{};
            cmd.type = Command::texSubImage;
            cmd.a = Bound(c).key;
            cmd.b = r[1];
            cmd.c = width;
            cmd.d = height;
            cmd.e[0] = int32_t(r[2]);
            cmd.e[1] = int32_t(r[3]);
            cmd.data = std::move(rgba);
            hle.frame.commands.push_back(std::move(cmd));
            break;
        }
        case 0x162866c:  // glCompressedTexImage2D(target, level, internal, w, h, border, size, data)
            // PVRTC goes to the chip as it is: no conversion at the first draw.
            if (r[3] && r[3] <= 2048 && Arg(cpu, r, 4) && Arg(cpu, r, 4) <= 2048)
                CompressedImage(cpu, c, int32_t(r[1]), r[2], r[3], Arg(cpu, r, 4), Arg(cpu, r, 6), Arg(cpu, r, 7));
            break;
        case 0x1628ce0: {  // glCopyTexImage2D(target, level, internal, x, y, w, h, border)
            const uint32_t width = Arg(cpu, r, 5), height = Arg(cpu, r, 6);
            if (!width || !height || width > 2048 || height > 2048 || r[1] >= 12) break;
            UseSurface(t->draw);
            TexObject &tex = Bound(c);
            tex.width[r[1]] = width, tex.height[r[1]] = height, tex.levels |= 1u << r[1];
            if (r[1] == 0) tex.base = r[2];
            tex.paramsDirty = true;
            Command cmd{};
            cmd.type = Command::copyTexImage;
            cmd.a = tex.key;
            cmd.b = r[1];
            cmd.e[0] = int32_t(r[3]), cmd.e[1] = int32_t(Arg(cpu, r, 4)), cmd.e[2] = int32_t(width),
            cmd.e[3] = int32_t(height);
            hle.frame.commands.push_back(std::move(cmd));
            c.Dirty();
            break;
        }
        case 0x1628ff8: {  // glCopyTexSubImage2D(target, level, xoffset, yoffset, x, y, w, h)
            const uint32_t width = Arg(cpu, r, 6), height = Arg(cpu, r, 7);
            TexObject &tex = Bound(c);
            if (!width || !height || r[1] >= 12 || !(tex.levels & (1u << r[1])) ||
                uint64_t(r[2]) + width > tex.width[r[1]] || uint64_t(r[3]) + height > tex.height[r[1]])
                break;
            UseSurface(t->draw);
            Command cmd{};
            cmd.type = Command::copyTexSubImage;
            cmd.a = tex.key;
            cmd.b = r[1];
            cmd.c = r[2];
            cmd.d = r[3];
            cmd.e[0] = int32_t(Arg(cpu, r, 4)), cmd.e[1] = int32_t(Arg(cpu, r, 5)), cmd.e[2] = int32_t(width),
            cmd.e[3] = int32_t(height);
            hle.frame.commands.push_back(std::move(cmd));
            c.Dirty();
            break;
        }
        case 0x1628b50: {  // glCompressedTexSubImage2D(target, level, x, y, w, h, format, size, data)
            // PVRTC takes only a whole level (IMG_texture_compression_pvrtc), paletted textures none.
            const uint32_t width = Arg(cpu, r, 4), height = Arg(cpu, r, 5), format = Arg(cpu, r, 6);
            const TexObject &tex = Bound(c);
            if (format >= 0x8C00 && format <= 0x8C03 && r[1] < 12 && !r[2] && !r[3] && (tex.levels & (1u << r[1])) &&
                width == tex.width[r[1]] && height == tex.height[r[1]])
                CompressedImage(cpu, c, int32_t(r[1]), format, width, height, Arg(cpu, r, 7), Arg(cpu, r, 8));
            break;
        }
        case 0x1633270:  // glReadPixels(x, y, w, h, format, type, pixels)
            if (!ReadPixels(cpu, c, *t, r)) {
                hle.passed++;
                return false;
            }
            break;
        case 0x1629350: {  // glDeleteTextures(n, names): the host's go, then the guest frees the names
            if (r[0] > 4096) break;
            std::vector<uint32_t> names(r[0]);
            if (!names.empty() && !ReadBytes(cpu, r[1], names.data(), 4 * r[0])) break;
            for (uint32_t name : names) {
                if (!name) continue;
                auto at = c.textures.find(name);
                if (at == c.textures.end()) continue;
                if (at->second.key) {
                    Command cmd{};
                    cmd.type = Command::texDelete;
                    cmd.a = at->second.key;
                    hle.frame.commands.push_back(std::move(cmd));
                }
                c.textures.erase(at);
                for (auto &b : c.bound)
                    if (b == name) b = 0;
            }
            c.Dirty();
            hle.passed++;
            return false;
        }
        case 0x162ac84:  // glLightModelxv
            if (r[0] == kLightModelAmbient) {
                ReadFixed(cpu, r[1], c.modelAmbient, 4);
                c.Dirty();
            }
            break;
        case 0x162ad20: break;  // glLightModelx: two-sided lighting isn't drawn
        case 0x162af2c:  // glLightxv
            ReadFixed(cpu, r[2], v, Count(r[1]));
            if (Count(r[1]) == 3) v[3] = 0;
            LightParam(c, r[0], r[1], v);
            break;
        case 0x162af60: v[0] = X(r[2]); LightParam(c, r[0], r[1], v); break;  // glLightx
        case 0x162b12c: ReadFixed(cpu, r[2], v, Count(r[1])); MaterialParam(c, r[1], v); break;  // glMaterialxv
        case 0x162b160: v[0] = X(r[2]); MaterialParam(c, r[1], v); break;  // glMaterialx
        case 0x162c098:  // glClientActiveTexture
            if (r[0] - kTexture0 < 2) c.clientTexture = r[0] - kTexture0;
            break;
        case 0x162c0dc: case 0x162c190:  // glEnableClientState, glDisableClientState
            if (Array *a = ClientArray(c, r[0])) a->on = va == 0x162c0dc;
            break;
        case 0x162c244:  // glColor4x
            for (unsigned i = 0; i < 4; i++) c.color[i] = X(r[i]);
            break;
        case 0x162c284: {  // glMultiTexCoord4x(target, s, t, r, q)
            const uint32_t unit = r[0] - kTexture0;
            if (unit < 2) {
                c.texcoord[unit][0] = X(r[1]), c.texcoord[unit][1] = X(r[2]), c.texcoord[unit][2] = X(r[3]);
                c.texcoord[unit][3] = X(Arg(cpu, r, 4));
            }
            break;
        }
        case 0x162c2e8: for (unsigned i = 0; i < 3; i++) c.normal[i] = X(r[i]); break;  // glNormal3x
        case 0x162c320: SetPointer(c, c.colors, 4, 4, r[0], r[1], r[2], r[3]); break;  // glColorPointer
        case 0x162c3c4: SetPointer(c, c.normals, 3, 3, 3, r[0], r[1], r[2]); break;  // glNormalPointer
        case 0x162c47c:  // glTexCoordPointer
            SetPointer(c, c.tex[c.clientTexture], 2, 4, r[0], r[1], r[2], r[3]);
            break;
        case 0x162c53c: SetPointer(c, c.vertex, 2, 4, r[0], r[1], r[2], r[3]); break;  // glVertexPointer
        case 0x162c9a4:  // glDrawArrays
            freshTexels = TakeFreshTexels(c);
            DrawArrays(cpu, c, *t, r[0], r[1], r[2]);
            break;
        case 0x162ca48:  // glDrawElements
            freshTexels = TakeFreshTexels(c);
            DrawElements(cpu, c, *t, r[0], r[1], r[2], r[3]);
            break;
        case 0x1631dc8:  // glFogxv
            ReadFixed(cpu, r[1], v, Count(r[0]));
            FogParam(c, r[0], v, Read32(cpu, r[1]));
            break;
        case 0x1631e28: v[0] = X(r[1]); FogParam(c, r[0], v, r[1]); break;  // glFogx
        default:
            // Not done (none left in GL ES 1.0 CL): nothing happens, so the guest's own context never gets half the
            // state.
            hle.unknown[index]++;
            break;
    }
    hle.handled++;
    if (clocks) *clocks = Charge(cpu, index, r, freshTexels);
    hle.charged += clocks ? *clocks : 0;
    r[0] = result;
    r[15] = r[14];
    return true;
}

// Sessions (gles_hle_state.h).
namespace {

constexpr uint32_t kStateVersion = 1;
static_assert(sizeof(Matrix) == 64 && sizeof(Light) == 100 && sizeof(Raster) % 4 == 0, "state layout");

template <typename H> constexpr bool kLoading = std::is_same_v<H, LoadChunkHelper<Chunk>>;

template <typename H> void Floats(H &h, float *p, size_t n) { h.DoBuffer32(reinterpret_cast<uint32_t *>(p), n); }
template <typename H> void Bools(H &h, bool *p, size_t n) {
    for (size_t i = 0; i < n; i++) h.DoBool(p[i]);
}
template <typename H> void Words(H &h, uint32_t *p, size_t n) { h.DoBuffer32(p, n); }
template <typename H> bool ArrayState(H &h, Array &a) {
    h.DoBool(a.on).Do32(a.size).Do32(a.type).Do32(a.stride).Do32(a.pointer);
    return a.size >= 1 && a.size <= 4 && int32_t(a.stride) >= 0;
}

// Every Ctx field but the textures.
template <typename H> bool CtxState(H &h, Ctx &c) {
    for (auto &stack : c.stacks) {
        uint32_t depth = uint32_t(stack.size());
        h.Do32(depth);
        if (!depth || depth > 64) return false;
        if constexpr (kLoading<H>) stack.resize(depth);
        for (Matrix &m : stack) Floats(h, m.m, 16);
    }
    h.Do32(c.matrixMode).Do32(c.activeTexture).Do32(c.clientTexture);
    if (c.matrixMode > 3 || c.activeTexture > 1 || c.clientTexture > 1) return false;
    Floats(h, c.color, 4);
    Floats(h, c.normal, 3);
    Floats(h, &c.texcoord[0][0], 8);
    if (!ArrayState(h, c.vertex) || !ArrayState(h, c.colors) || !ArrayState(h, c.normals) ||
        !ArrayState(h, c.tex[0]) || !ArrayState(h, c.tex[1]))
        return false;
    Words(h, c.bound, 2);
    Bools(h, c.texEnabled, 2);
    Words(h, c.envMode, 2);
    Floats(h, &c.envColor[0][0], 8);
    h.DoBool(c.lighting).DoBool(c.colorMaterial).DoBool(c.normalize).DoBool(c.fog).DoBool(c.alphaTest);
    Bools(h, c.lightOn, 8);
    for (Light &l : c.lights) Floats(h, reinterpret_cast<float *>(&l), sizeof(Light) / 4);
    Floats(h, c.matAmbient, 4);
    Floats(h, c.matDiffuse, 4);
    Floats(h, c.matSpecular, 4);
    Floats(h, c.matEmission, 4);
    Floats(h, &c.shininess, 1);
    Floats(h, c.modelAmbient, 4);
    h.Do32(c.fogMode);
    Floats(h, &c.fogDensity, 1);
    Floats(h, &c.fogStart, 1);
    Floats(h, &c.fogEnd, 1);
    Floats(h, c.fogColor, 4);
    h.Do32(c.alphaFunc);
    Floats(h, &c.alphaRef, 1);
    Floats(h, &c.pointSize, 1);
    h.DoBuffer32(reinterpret_cast<uint32_t *>(&c.raster), sizeof(Raster) / 4);
    Floats(h, c.clearColor, 4);
    Floats(h, &c.clearDepth, 1);
    h.Do32(c.clearStencil).Do32(c.unpackAlignment).Do32(c.packAlignment).DoBool(c.viewportSet);
    return ValidAlignment(c.unpackAlignment) && ValidAlignment(c.packAlignment);
}

template <typename H> void TexState(H &h, TexObject &t) {
    h.Do32(t.key).Do32(t.minFilter).Do32(t.magFilter).Do32(t.wrapS).Do32(t.wrapT);
    Words(h, t.width, 12);
    Words(h, t.height, 12);
    h.Do16(t.levels).Do32(t.base).Do64(t.freshTexels);
}

bool LevelSized(const TexObject &t, unsigned level) {
    return t.key && (t.levels & (1u << level)) && t.width[level] && t.height[level] && t.width[level] <= 2048 &&
           t.height[level] <= 2048;
}

using Pixels = std::shared_ptr<std::vector<uint8_t>>;

}  // namespace

template <typename T> void Save(T &savestate) {
    constexpr bool probe = !std::is_same_v<T, Savestate<ChunkType>>;
    auto *chunk = savestate.GetChunk(ChunkType::x51vGlesHle, kStateVersion);
    if (!chunk) {
        savestate.NotifyError();
        return;
    }
    SaveChunkHelper helper(*chunk);
    // The texture levels and surface colours, read back from the host in the order they're written below.
    std::vector<Pixels> pixels;
    if (!probe && hle.renderer) {
        Flush();
        for (auto &c : hle.contexts) {
            if (!c.second) continue;
            for (auto &t : c.second->textures)
                for (unsigned l = 0; l < 12; l++) {
                    if (!LevelSized(t.second, l)) continue;
                    Command cmd{};
                    cmd.type = Command::readTexture;
                    cmd.a = t.second.key;
                    cmd.b = l;
                    cmd.c = t.second.width[l];
                    cmd.d = t.second.height[l];
                    cmd.out = std::make_shared<std::vector<uint8_t>>();
                    pixels.push_back(cmd.out);
                    hle.frame.commands.push_back(std::move(cmd));
                }
        }
        for (auto &s : hle.surfaces) {
            Command cmd{};
            cmd.type = Command::surface;
            cmd.a = s.first;
            cmd.b = s.second.first;
            cmd.c = s.second.second;
            hle.frame.commands.push_back(std::move(cmd));
            Command read{};
            read.type = Command::readPixels;
            read.e[2] = int32_t(s.second.first);
            read.e[3] = int32_t(s.second.second);
            read.out = std::make_shared<std::vector<uint8_t>>();
            pixels.push_back(read.out);
            hle.frame.commands.push_back(std::move(read));
        }
        hle.renderer->Wait(hle.renderer->Run(hle.frame, 0, nullptr));
        hle.frameSerial++;
        hle.frameSurface = 0;
    }
    size_t next = 0;
    // In the probe pass only the sizes count.
    const auto put = [&](size_t bytes) {
        if (!probe && next < pixels.size() && pixels[next]->size() == bytes) {
            helper.DoBuffer(pixels[next]->data(), bytes);
        } else {
            hle.scratch.assign(bytes, 0);
            helper.DoBuffer(hle.scratch.data(), bytes);
        }
        next++;
    };
    const bool host = bool(hle.renderer);
    uint32_t count = uint32_t(hle.contexts.size());
    helper.DoBool(host).Do32(count);
    for (auto &c : hle.contexts) {
        uint32_t key = c.first;
        const bool owned = host && c.second;
        helper.Do32(key).DoBool(owned);
        if (!owned) continue;
        CtxState(helper, *c.second);
        uint32_t textures = uint32_t(c.second->textures.size());
        helper.Do32(textures);
        for (auto &t : c.second->textures) {
            uint32_t name = t.first;
            helper.Do32(name);
            TexState(helper, t.second);
            for (unsigned l = 0; l < 12; l++)
                if (LevelSized(t.second, l)) put(size_t(t.second.width[l]) * t.second.height[l] * 4);
        }
    }
    count = uint32_t(hle.threads.size());
    helper.Do32(count);
    for (auto &t : hle.threads) {
        uint32_t key = t.first;
        helper.Do32(key).Do32(t.second.context).Do32(t.second.draw);
    }
    count = uint32_t(hle.surfaces.size());
    helper.Do32(count);
    for (auto &s : hle.surfaces) {
        uint32_t key = s.first;
        helper.Do32(key).Do32(s.second.first).Do32(s.second.second);
        if (host) put(size_t(s.second.first) * s.second.second * 4);
    }
    helper.Do32(hle.creates).Do32(hle.nextTexture);
}

template void Save(Savestate<ChunkType> &);
template void Save(SavestateProbe<ChunkType> &);

void Load(SavestateLoader<ChunkType> &loader) {
    // What the host had: its textures and surfaces go, queued frames were written by the 2700G's load.
    if (hle.renderer) {
        for (auto &c : hle.contexts) {
            if (!c.second) continue;
            for (auto &t : c.second->textures) {
                if (!t.second.key) continue;
                Command cmd{};
                cmd.type = Command::texDelete;
                cmd.a = t.second.key;
                hle.frame.commands.push_back(std::move(cmd));
            }
        }
        Flush();
        hle.frame.clear();
        for (auto &s : hle.surfaces) hle.renderer->DropSurface(s.first);
    }
    hle.frame.clear();
    hle.frameSerial++;
    hle.frameSurface = 0;
    hle.pending.clear();
    localPending = false;
    hle.contexts.clear();
    hle.owners.clear();
    hle.threads.clear();
    hle.surfaces.clear();
    hle.creates = 0;
    const auto done = [] { UpdateArmed(); };
    if (!loader.HasChunk(ChunkType::x51vGlesHle)) return done();
    uint32_t version = 0;
    auto *chunk = loader.GetChunk(ChunkType::x51vGlesHle, kStateVersion, "GLES HLE", version);
    if (!chunk) return done();
    LoadChunkHelper helper(*chunk);
    bool host = false;
    uint32_t count = 0;
    helper.DoBool(host).Do32(count);
    if (count > 4096) return loader.NotifyError();
    // Contexts on the host need the renderer; without one they go to the guest's driver, which never saw them.
    const bool restore = host && EnsureRenderer();
    if (host && !restore) fprintf(stderr, "gles hle: no host renderer for the session's contexts\n");
    std::vector<uint8_t> data;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t key = 0;
        bool owned = false;
        helper.Do32(key).DoBool(owned);
        std::unique_ptr<Ctx> c;
        if (owned) {
            c = std::make_unique<Ctx>();
            if (!CtxState(helper, *c)) return loader.NotifyError();
            uint32_t textures = 0;
            helper.Do32(textures);
            if (textures > 65536) return loader.NotifyError();
            for (uint32_t k = 0; k < textures; k++) {
                uint32_t name = 0;
                helper.Do32(name);
                TexObject &t = c->textures[name];
                TexState(helper, t);
                t.paramsDirty = true;
                for (unsigned l = 0; l < 12; l++) {
                    if (!LevelSized(t, l)) continue;
                    data.resize(size_t(t.width[l]) * t.height[l] * 4);
                    helper.DoBuffer(data.data(), data.size());
                    if (!restore) continue;
                    Command cmd{};
                    cmd.type = Command::texImage;
                    cmd.a = t.key;
                    cmd.b = l;
                    cmd.c = t.width[l];
                    cmd.d = t.height[l];
                    cmd.data = data;
                    hle.frame.commands.push_back(std::move(cmd));
                }
            }
        }
        hle.contexts.emplace(key, restore ? std::move(c) : nullptr);
    }
    helper.Do32(count);
    if (count > 4096) return loader.NotifyError();
    for (uint32_t i = 0; i < count; i++) {
        uint32_t key = 0;
        Thread t;
        helper.Do32(key).Do32(t.context).Do32(t.draw);
        hle.threads[key] = t;
    }
    helper.Do32(count);
    if (count > 4096) return loader.NotifyError();
    for (uint32_t i = 0; i < count; i++) {
        uint32_t key = 0, width = 0, height = 0;
        helper.Do32(key).Do32(width).Do32(height);
        if (!width || !height || width > 2048 || height > 2048) return loader.NotifyError();
        hle.surfaces[key] = {width, height};
        if (!host) continue;
        Command cmd{};
        cmd.type = Command::surfaceImage;
        cmd.a = key;
        cmd.b = width;
        cmd.c = height;
        cmd.data.resize(size_t(width) * height * 4);
        helper.DoBuffer(cmd.data.data(), cmd.data.size());
        if (restore) hle.frame.commands.push_back(std::move(cmd));
    }
    helper.Do32(hle.creates).Do32(hle.nextTexture);
    if (!restore) hle.creates = 0;
    if (restore) Flush();
    hle.frame.clear();
    done();
}

}  // namespace gleshle
