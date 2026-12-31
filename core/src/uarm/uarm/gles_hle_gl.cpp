#include "gles_hle_gl.h"

#if __has_include(<EGL/egl.h>) && __has_include(<GLES3/gl3.h>)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <dlfcn.h>
#if defined(__linux__) && defined(__aarch64__)
#include <sched.h>
#include <unistd.h>
#endif

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>

#ifndef EGL_PLATFORM_DEVICE_EXT
#define EGL_PLATFORM_DEVICE_EXT 0x313F
#endif
#ifndef EGL_DRM_DEVICE_FILE_EXT
#define EGL_DRM_DEVICE_FILE_EXT 0x3233
#endif
#ifndef EGL_DRM_RENDER_NODE_FILE_EXT
#define EGL_DRM_RENDER_NODE_FILE_EXT 0x3377
#endif
#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif

namespace gleshle {
namespace {

#define FROND_HLE_GL_FUNCTIONS(X)                                                                                  \
    X(GetString, PFNGLGETSTRINGPROC)                                                                               \
    X(GetError, PFNGLGETERRORPROC)                                                                                 \
    X(GetIntegerv, PFNGLGETINTEGERVPROC)                                                                           \
    X(GenTextures, PFNGLGENTEXTURESPROC)                                                                           \
    X(DeleteTextures, PFNGLDELETETEXTURESPROC)                                                                     \
    X(BindTexture, PFNGLBINDTEXTUREPROC)                                                                           \
    X(TexParameteri, PFNGLTEXPARAMETERIPROC)                                                                       \
    X(TexImage2D, PFNGLTEXIMAGE2DPROC)                                                                             \
    X(TexSubImage2D, PFNGLTEXSUBIMAGE2DPROC)                                                                       \
    X(CopyTexImage2D, PFNGLCOPYTEXIMAGE2DPROC)                                                                     \
    X(CopyTexSubImage2D, PFNGLCOPYTEXSUBIMAGE2DPROC)                                                               \
    X(PixelStorei, PFNGLPIXELSTOREIPROC)                                                                           \
    X(ActiveTexture, PFNGLACTIVETEXTUREPROC)                                                                       \
    X(GenFramebuffers, PFNGLGENFRAMEBUFFERSPROC)                                                                   \
    X(DeleteFramebuffers, PFNGLDELETEFRAMEBUFFERSPROC)                                                             \
    X(BindFramebuffer, PFNGLBINDFRAMEBUFFERPROC)                                                                   \
    X(FramebufferRenderbuffer, PFNGLFRAMEBUFFERRENDERBUFFERPROC)                                                   \
    X(FramebufferTexture2D, PFNGLFRAMEBUFFERTEXTURE2DPROC)                                                         \
    X(Uniform4i, PFNGLUNIFORM4IPROC)                                                                               \
    X(GenRenderbuffers, PFNGLGENRENDERBUFFERSPROC)                                                                 \
    X(DeleteRenderbuffers, PFNGLDELETERENDERBUFFERSPROC)                                                           \
    X(BindRenderbuffer, PFNGLBINDRENDERBUFFERPROC)                                                                 \
    X(RenderbufferStorage, PFNGLRENDERBUFFERSTORAGEPROC)                                                           \
    X(CheckFramebufferStatus, PFNGLCHECKFRAMEBUFFERSTATUSPROC)                                                     \
    X(ReadPixels, PFNGLREADPIXELSPROC)                                                                             \
    X(Viewport, PFNGLVIEWPORTPROC)                                                                                 \
    X(Scissor, PFNGLSCISSORPROC)                                                                                   \
    X(Enable, PFNGLENABLEPROC)                                                                                     \
    X(Disable, PFNGLDISABLEPROC)                                                                                   \
    X(BlendFunc, PFNGLBLENDFUNCPROC)                                                                               \
    X(DepthFunc, PFNGLDEPTHFUNCPROC)                                                                               \
    X(DepthMask, PFNGLDEPTHMASKPROC)                                                                               \
    X(DepthRangef, PFNGLDEPTHRANGEFPROC)                                                                           \
    X(CullFace, PFNGLCULLFACEPROC)                                                                                 \
    X(FrontFace, PFNGLFRONTFACEPROC)                                                                               \
    X(ColorMask, PFNGLCOLORMASKPROC)                                                                               \
    X(StencilFunc, PFNGLSTENCILFUNCPROC)                                                                           \
    X(StencilOp, PFNGLSTENCILOPPROC)                                                                               \
    X(StencilMask, PFNGLSTENCILMASKPROC)                                                                           \
    X(PolygonOffset, PFNGLPOLYGONOFFSETPROC)                                                                       \
    X(LineWidth, PFNGLLINEWIDTHPROC)                                                                               \
    X(ClearColor, PFNGLCLEARCOLORPROC)                                                                             \
    X(ClearDepthf, PFNGLCLEARDEPTHFPROC)                                                                           \
    X(ClearStencil, PFNGLCLEARSTENCILPROC)                                                                         \
    X(Clear, PFNGLCLEARPROC)                                                                                       \
    X(CreateShader, PFNGLCREATESHADERPROC)                                                                         \
    X(ShaderSource, PFNGLSHADERSOURCEPROC)                                                                         \
    X(CompileShader, PFNGLCOMPILESHADERPROC)                                                                       \
    X(GetShaderiv, PFNGLGETSHADERIVPROC)                                                                           \
    X(GetShaderInfoLog, PFNGLGETSHADERINFOLOGPROC)                                                                 \
    X(CreateProgram, PFNGLCREATEPROGRAMPROC)                                                                       \
    X(AttachShader, PFNGLATTACHSHADERPROC)                                                                         \
    X(BindAttribLocation, PFNGLBINDATTRIBLOCATIONPROC)                                                             \
    X(LinkProgram, PFNGLLINKPROGRAMPROC)                                                                           \
    X(GetProgramiv, PFNGLGETPROGRAMIVPROC)                                                                         \
    X(GetProgramInfoLog, PFNGLGETPROGRAMINFOLOGPROC)                                                               \
    X(UseProgram, PFNGLUSEPROGRAMPROC)                                                                             \
    X(GetUniformLocation, PFNGLGETUNIFORMLOCATIONPROC)                                                             \
    X(Uniform1i, PFNGLUNIFORM1IPROC)                                                                               \
    X(GetUniformBlockIndex, PFNGLGETUNIFORMBLOCKINDEXPROC)                                                         \
    X(UniformBlockBinding, PFNGLUNIFORMBLOCKBINDINGPROC)                                                           \
    X(GenVertexArrays, PFNGLGENVERTEXARRAYSPROC)                                                                   \
    X(BindVertexArray, PFNGLBINDVERTEXARRAYPROC)                                                                   \
    X(GenBuffers, PFNGLGENBUFFERSPROC)                                                                             \
    X(BindBuffer, PFNGLBINDBUFFERPROC)                                                                             \
    X(BufferData, PFNGLBUFFERDATAPROC)                                                                             \
    X(BufferSubData, PFNGLBUFFERSUBDATAPROC)                                                                       \
    X(BindBufferRange, PFNGLBINDBUFFERRANGEPROC)                                                                   \
    X(VertexAttribPointer, PFNGLVERTEXATTRIBPOINTERPROC)                                                           \
    X(EnableVertexAttribArray, PFNGLENABLEVERTEXATTRIBARRAYPROC)                                                   \
    X(DrawArrays, PFNGLDRAWARRAYSPROC)

// The fixed-function pipeline of GL ES 1.0 over one uniform block (gles_hle_gl.h, Block).
const char *const kVertexShader = R"(
layout(std140) uniform State { vec4 u[88]; };
in vec4 aPos;
in vec4 aColor;
in vec4 aTex0;
in vec4 aTex1;
in vec3 aNormal;
COLOR_QUALIFIER out vec4 vColor;
out vec4 vTex0;
out vec4 vTex1;
out float vFog;
bool flag(int bit) { return (int(u[29].x) & bit) != 0; }
void main() {
    mat4 mv = mat4(u[0], u[1], u[2], u[3]);
    vec4 eye = mv * aPos;
    gl_Position = mat4(u[4], u[5], u[6], u[7]) * eye;
    gl_PointSize = max(u[23].z, 1.0);
    vec4 color = aColor;
    if (flag(1)) {
        vec4 ambient = flag(2) ? aColor : u[19];
        vec4 diffuse = flag(2) ? aColor : u[20];
        vec3 n = mat3(u[16].xyz, u[17].xyz, u[18].xyz) * aNormal;
        if (flag(4)) n = normalize(n);
        vec3 v = eye.xyz / (eye.w == 0.0 ? 1.0 : eye.w);
        vec3 c = u[22].rgb + ambient.rgb * u[24].rgb;
        for (int i = 0; i < 8; i++) {
            if (!flag(256 << i)) continue;
            int b = 31 + 7 * i;
            vec4 p = u[b + 3];
            vec3 l;
            float att = 1.0;
            if (p.w != 0.0) {
                vec3 d = p.xyz / p.w - v;
                float dist = length(d);
                l = d / max(dist, 1e-6);
                att = 1.0 / max(u[b + 5].z + u[b + 5].w * dist + u[b + 6].x * dist * dist, 1e-6);
            } else {
                l = normalize(p.xyz);
            }
            if (u[b + 5].y > -1.0) {
                float s = dot(-l, normalize(u[b + 4].xyz));
                att *= s < u[b + 5].y ? 0.0 : pow(max(s, 0.0), u[b + 5].x);
            }
            float nl = max(dot(n, l), 0.0);
            vec3 t = ambient.rgb * u[b].rgb + nl * diffuse.rgb * u[b + 1].rgb;
            if (nl > 0.0) {
                float nh = max(dot(n, normalize(l + vec3(0.0, 0.0, 1.0))), 0.0);
                t += (u[23].x > 0.0 ? pow(nh, u[23].x) : 1.0) * u[21].rgb * u[b + 2].rgb;
            }
            c += att * t;
        }
        color = vec4(clamp(c, 0.0, 1.0), diffuse.a);
    }
    vColor = clamp(color, 0.0, 1.0);
    vTex0 = mat4(u[8], u[9], u[10], u[11]) * aTex0;
    vTex1 = mat4(u[12], u[13], u[14], u[15]) * aTex1;
    vFog = abs(eye.z / (eye.w == 0.0 ? 1.0 : eye.w));
}
)";

const char *const kFragmentShader = R"(
precision highp float;
layout(std140) uniform State { vec4 u[88]; };
uniform sampler2D uTex0;
uniform sampler2D uTex1;
COLOR_QUALIFIER in vec4 vColor;
in vec4 vTex0;
in vec4 vTex1;
in float vFog;
out vec4 fragColor;
bool flag(int bit) { return (int(u[29].x) & bit) != 0; }
// Texture environment: 0 replace, 1 modulate, 2 decal, 3 blend, 4 add. has: the texture's rgb, alpha.
vec4 env(vec4 p, vec4 s, float mode, vec2 has, vec4 c) {
    vec3 rgb = p.rgb;
    float a = p.a;
    int m = int(mode);
    if (m == 0) {
        if (has.x > 0.0) rgb = s.rgb;
        if (has.y > 0.0) a = s.a;
    } else if (m == 1) {
        if (has.x > 0.0) rgb = p.rgb * s.rgb;
        if (has.y > 0.0) a = p.a * s.a;
    } else if (m == 2) {
        if (has.x > 0.0) rgb = has.y > 0.0 ? mix(p.rgb, s.rgb, s.a) : s.rgb;
    } else if (m == 3) {
        if (has.x > 0.0) rgb = mix(p.rgb, c.rgb, s.rgb);
        if (has.y > 0.0) a = p.a * s.a;
    } else {
        if (has.x > 0.0) rgb = p.rgb + s.rgb;
        if (has.y > 0.0) a = p.a * s.a;
    }
    return clamp(vec4(rgb, a), 0.0, 1.0);
}
void main() {
    vec4 c = vColor;
    if (flag(32)) c = env(c, textureProj(uTex0, vTex0.xyw), u[29].y, u[30].xy, u[27]);
    if (flag(64)) c = env(c, textureProj(uTex1, vTex1.xyw), u[29].z, u[30].zw, u[28]);
    if (flag(16)) {
        int f = int(u[26].w);
        float r = u[23].y;
        bool pass = f == 7 || (f == 1 && c.a < r) || (f == 2 && c.a == r) || (f == 3 && c.a <= r) ||
                    (f == 4 && c.a > r) || (f == 5 && c.a != r) || (f == 6 && c.a >= r);
        if (!pass) discard;
    }
    if (flag(8)) {
        int m = int(u[26].z);
        float f;
        if (m == 0) f = (u[26].y - vFog) / max(u[26].y - u[26].x, 1e-6);
        else if (m == 1) f = exp(-u[23].w * vFog);
        else f = exp(-(u[23].w * vFog) * (u[23].w * vFog));
        c.rgb = mix(u[25].rgb, c.rgb, clamp(f, 0.0, 1.0));
    }
    fragColor = c;
}
)";

// The guest buffer from a surface's colour texture: RGB565 turned by uTurn.x degrees, two pixels to an RGBA8
// texel (low byte first) so a ReadPixels gives the guest's bytes. uTurn.yz is the GL image's width and height;
// target row r is buffer row r. Bits are cut as the CPU packing does (5, 6, 5 high bits).
const char *const kPackVertexShader = R"(
void main() {
    vec2 p = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1));
    gl_Position = vec4(p, 0.0, 1.0);
}
)";
const char *const kPackFragmentShader = R"(
precision highp float;
precision highp int;
uniform highp sampler2D uImage;
uniform ivec4 uTurn;
out vec4 fragColor;
uint Pixel(int bx, int by) {
    int w = uTurn.y, h = uTurn.z, x = bx, y = by;
    if (uTurn.x == 90) { x = w - 1 - by; y = bx; }
    else if (uTurn.x == 270) { x = by; y = h - 1 - bx; }
    else if (uTurn.x == 180) { x = w - 1 - bx; y = h - 1 - by; }
    if (x < 0 || y < 0 || x >= w || y >= h) return 0u;
    uvec3 v = uvec3(round(texelFetch(uImage, ivec2(x, h - 1 - y), 0).rgb * 255.0));
    return ((v.r & 0xf8u) << 8) | ((v.g & 0xfcu) << 3) | (v.b >> 3);
}
void main() {
    int bx = int(gl_FragCoord.x) * 2, by = int(gl_FragCoord.y);
    uint a = Pixel(bx, by), b = Pixel(bx + 1, by);
    fragColor = vec4(float(a & 255u), float(a >> 8), float(b & 255u), float(b >> 8)) / 255.0;
}
)";

class GlesRenderer final : public Renderer {
   public:
    ~GlesRenderer() override {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        changed.notify_all();
        if (worker.joinable()) worker.join();
    }
    bool Start(std::string &error) {
        worker = std::thread([this] { Loop(); });
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return started; });
        if (!ready) error = failure;
        return ready;
    }
    uint64_t Run(Frame &frame, uint32_t readSurface, std::shared_ptr<Readback> out) override {
        const auto start = std::chrono::steady_clock::now();
        std::shared_ptr<Frame> job;
        {
            std::unique_lock<std::mutex> lock(mutex);
            // At most kQueued frames ahead of the GPU, so a slow host GPU holds the guest back.
            changed.wait(lock, [&] { return queued - finished < kQueued; });
            if (!spare.empty()) {
                job = std::move(spare.back());
                spare.pop_back();
            }
        }
        if (!job) job = std::make_shared<Frame>();
        std::swap(*job, frame);
        const uint64_t ticket = Push([this, job, readSurface, out] {
            Draw(*job, readSurface, out.get());
            job->clear();
            std::lock_guard<std::mutex> lock(mutex);
            spare.push_back(job);
        });
        times.runNs += Since(start);
        times.runs++;
        return ticket;
    }
    void Wait(uint64_t ticket) override {
        const auto start = std::chrono::steady_clock::now();
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return finished >= ticket; });
        times.waitNs += Since(start);
        times.waits++;
    }
    Times Spent() override {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return finished >= queued; });
        Times t = times;
        t.drawNs = worker_.drawNs;
        t.readNs = worker_.readNs;
        t.reads = worker_.reads;
        return t;
    }
    void DropSurface(uint32_t key) override {
        Push([this, key] {
            auto at = surfaces.find(key);
            if (at == surfaces.end()) return;
            gl.DeleteFramebuffers(1, &at->second.framebuffer);
            gl.DeleteRenderbuffers(1, &at->second.depth);
            gl.DeleteTextures(1, &at->second.color);
            surfaces.erase(at);
            if (current == key) current = 0;
        });
    }
    const std::string &Name() const override { return name; }

   private:
    struct Functions {
#define FROND_DECLARE(f, type) type f;
        FROND_HLE_GL_FUNCTIONS(FROND_DECLARE)
#undef FROND_DECLARE
    } gl{};
    struct Surface {
        GLuint framebuffer = 0, color = 0, depth = 0;  // colour is a texture for the pack pass
        uint32_t width = 0, height = 0;
    };

    uint64_t Push(std::function<void()> job) {
        std::lock_guard<std::mutex> lock(mutex);
        jobs.push_back(std::move(job));
        changed.notify_all();
        return ++queued;
    }
    // Keeps this thread, and the ones the driver starts from it, off the slowest cores. It sleeps between frames, so
    // the scheduler puts it on one of those at a low clock and the guest waits longer for each frame. Needs three
    // faster cores or more, as the emulation thread and the memory cost worker want one each.
    // FROND_GLES_HLE_ANY_CORE=1 leaves it to the scheduler.
    static void LeaveSlowCores() {
#if defined(__linux__) && defined(__aarch64__)
        const char *any = getenv("FROND_GLES_HLE_ANY_CORE");
        cpu_set_t allowed, fast;
        if ((any && !strcmp(any, "1")) || sched_getaffinity(0, sizeof allowed, &allowed)) return;
        const long cpus = std::min<long>(sysconf(_SC_NPROCESSORS_CONF), CPU_SETSIZE);
        std::vector<unsigned> capacity(cpus > 0 ? size_t(cpus) : 0);
        unsigned slowest = ~0u;
        for (size_t i = 0; i < capacity.size(); i++) {
            const std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(i) + "/cpu_capacity";
            if (FILE *f = fopen(path.c_str(), "re")) {
                if (fscanf(f, "%u", &capacity[i]) == 1) slowest = std::min(slowest, capacity[i]);
                fclose(f);
            }
        }
        CPU_ZERO(&fast);
        for (size_t i = 0; i < capacity.size(); i++)
            if (capacity[i] > slowest && CPU_ISSET(i, &allowed)) CPU_SET(i, &fast);
        if (CPU_COUNT(&fast) >= 3) sched_setaffinity(0, sizeof fast, &fast);
#endif
    }
    void Loop() {
        LeaveSlowCores();
        const bool ok = Init();
        {
            std::lock_guard<std::mutex> lock(mutex);
            started = true;
            ready = ok;
        }
        changed.notify_all();
        if (!ok) return;
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            changed.wait(lock, [&] { return stopping || !jobs.empty(); });
            if (!jobs.empty()) {
                std::function<void()> job = std::move(jobs.front());
                jobs.pop_front();
                lock.unlock();
                job();
                lock.lock();
                finished++;
                changed.notify_all();
                continue;
            }
            if (stopping) break;
        }
    }

    template <class F> bool Load(void *library, F &to, const char *symbol) {
        void *found = library ? dlsym(library, symbol) : nullptr;
        if (!found && eglGetProc) found = reinterpret_cast<void *>(eglGetProc(symbol));
        to = reinterpret_cast<F>(found);
        if (!found) failure = std::string("no ") + symbol;
        return found;
    }
    static bool HasWord(const char *list, const char *word) {
        if (!list) return false;
        const size_t length = strlen(word);
        for (const char *at = strstr(list, word); at; at = strstr(at + 1, word))
            if ((at == list || at[-1] == ' ') && (at[length] == ' ' || !at[length])) return true;
        return false;
    }
    // The first hardware EGL device with a DRM node (FROND_X51V_GPU_DEVICE names one, or surfaceless), then
    // Mesa's surfaceless platform, then the default display (Android's).
    EGLDisplay PickDisplay(PFNEGLQUERYSTRINGPROC queryString, PFNEGLGETDISPLAYPROC getDisplay,
                           PFNEGLINITIALIZEPROC initialize) {
        const char *client = queryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
        auto platformDisplay =
            reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProc("eglGetPlatformDisplayEXT"));
        auto queryDevices = reinterpret_cast<PFNEGLQUERYDEVICESEXTPROC>(eglGetProc("eglQueryDevicesEXT"));
        auto deviceString =
            reinterpret_cast<PFNEGLQUERYDEVICESTRINGEXTPROC>(eglGetProc("eglQueryDeviceStringEXT"));
        const char *wanted = getenv("FROND_X51V_GPU_DEVICE");
        const bool devices = !wanted || strcmp(wanted, "surfaceless");
        if (!devices) wanted = nullptr;
        if (devices && platformDisplay && queryDevices && deviceString &&
            HasWord(client, "EGL_EXT_platform_device")) {
            EGLDeviceEXT list[16];
            EGLint count = 0;
            if (queryDevices(16, list, &count)) {
                for (EGLint i = 0; i < count; ++i) {
                    const char *ext = deviceString(list[i], EGL_EXTENSIONS);
                    if (HasWord(ext, "EGL_MESA_device_software")) continue;
                    const char *node = HasWord(ext, "EGL_EXT_device_drm_render_node")
                                           ? deviceString(list[i], EGL_DRM_RENDER_NODE_FILE_EXT)
                                           : nullptr;
                    const char *card =
                        HasWord(ext, "EGL_EXT_device_drm") ? deviceString(list[i], EGL_DRM_DEVICE_FILE_EXT) : nullptr;
                    if (wanted && !((node && !strcmp(node, wanted)) || (card && !strcmp(card, wanted)))) continue;
                    if (!wanted && !node && !card) continue;
                    EGLDisplay d = platformDisplay(EGL_PLATFORM_DEVICE_EXT, list[i], nullptr);
                    if (d != EGL_NO_DISPLAY && initialize(d, nullptr, nullptr)) {
                        device = node ? node : card ? card : "";
                        return d;
                    }
                }
            }
        }
        if (wanted) return EGL_NO_DISPLAY;
        if (platformDisplay && HasWord(client, "EGL_MESA_platform_surfaceless")) {
            EGLDisplay d = platformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
            if (d != EGL_NO_DISPLAY && initialize(d, nullptr, nullptr)) {
                device = "surfaceless";
                return d;
            }
        }
        EGLDisplay d = getDisplay(EGL_DEFAULT_DISPLAY);
        if (d != EGL_NO_DISPLAY && initialize(d, nullptr, nullptr)) {
            device = "default";
            return d;
        }
        return EGL_NO_DISPLAY;
    }
    bool Init() {
        void *eglLibrary = nullptr, *glLibrary = nullptr;
        for (const char *n : {"libEGL.so.1", "libEGL.so"})
            if ((eglLibrary = dlopen(n, RTLD_NOW | RTLD_LOCAL))) break;
        for (const char *n : {"libGLESv2.so.2", "libGLESv3.so", "libGLESv2.so"})
            if ((glLibrary = dlopen(n, RTLD_NOW | RTLD_LOCAL))) break;
        if (!eglLibrary || !glLibrary) {
            failure = "no libEGL or libGLESv2";
            return false;
        }
        eglGetProc = reinterpret_cast<PFNEGLGETPROCADDRESSPROC>(dlsym(eglLibrary, "eglGetProcAddress"));
        if (!eglGetProc) {
            failure = "no eglGetProcAddress";
            return false;
        }
        PFNEGLQUERYSTRINGPROC queryString;
        PFNEGLGETDISPLAYPROC getDisplay;
        PFNEGLINITIALIZEPROC initialize;
        PFNEGLBINDAPIPROC bindApi;
        PFNEGLCHOOSECONFIGPROC chooseConfig;
        PFNEGLCREATECONTEXTPROC createContext;
        PFNEGLCREATEPBUFFERSURFACEPROC createPbuffer;
        PFNEGLMAKECURRENTPROC makeCurrent;
        if (!Load(eglLibrary, queryString, "eglQueryString") || !Load(eglLibrary, getDisplay, "eglGetDisplay") ||
            !Load(eglLibrary, initialize, "eglInitialize") || !Load(eglLibrary, bindApi, "eglBindAPI") ||
            !Load(eglLibrary, chooseConfig, "eglChooseConfig") ||
            !Load(eglLibrary, createContext, "eglCreateContext") ||
            !Load(eglLibrary, createPbuffer, "eglCreatePbufferSurface") ||
            !Load(eglLibrary, makeCurrent, "eglMakeCurrent"))
            return false;
        EGLDisplay display = PickDisplay(queryString, getDisplay, initialize);
        if (display == EGL_NO_DISPLAY) {
            failure = "no EGL display";
            return false;
        }
        if (!bindApi(EGL_OPENGL_ES_API)) {
            failure = "no GLES API";
            return false;
        }
        const bool surfaceless = HasWord(queryString(display, EGL_EXTENSIONS), "EGL_KHR_surfaceless_context");
        const EGLint pbufferConfig[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                        EGL_NONE};
        const EGLint anyConfig[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE};
        EGLConfig config = nullptr;
        EGLint configs = 0;
        const bool pbuffer = chooseConfig(display, pbufferConfig, &config, 1, &configs) && configs;
        if (!pbuffer && !(surfaceless && chooseConfig(display, anyConfig, &config, 1, &configs) && configs)) {
            failure = "no GLES 3 config";
            return false;
        }
        const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        EGLContext context = createContext(display, config, EGL_NO_CONTEXT, attributes);
        if (context == EGL_NO_CONTEXT) {
            failure = "no GLES 3 context";
            return false;
        }
        EGLSurface surface = EGL_NO_SURFACE;
        if (!surfaceless) {
            const EGLint size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            surface = createPbuffer(display, config, size);
            if (surface == EGL_NO_SURFACE) {
                failure = "no pbuffer";
                return false;
            }
        }
        if (!makeCurrent(display, surface, surface, context)) {
            failure = "eglMakeCurrent failed";
            return false;
        }
#define FROND_LOAD(f, type) &&Load(glLibrary, gl.f, "gl" #f)
        if (!(true FROND_HLE_GL_FUNCTIONS(FROND_LOAD))) return false;
#undef FROND_LOAD
        const char *renderer = reinterpret_cast<const char *>(gl.GetString(GL_RENDERER));
        name = std::string(renderer ? renderer : "?") + " (" + device + ")";
        if (!(programs[0] = Program(false)) || !(programs[1] = Program(true))) return false;
        if (!getenv("FROND_GLES_HLE_CPU_PACK")) PackProgram();
        GLint align = 256;
        gl.GetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
        blockStride = (sizeof(Block) + align - 1) / align * align;
        gl.GenVertexArrays(1, &vertexArray);
        gl.BindVertexArray(vertexArray);
        gl.GenBuffers(1, &vertexBuffer);
        gl.GenBuffers(1, &uniformBuffer);
        gl.BindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
        const GLsizei stride = sizeof(Vertex);
        gl.VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(offsetof(Vertex, pos)));
        gl.VertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(offsetof(Vertex, color)));
        gl.VertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(offsetof(Vertex, tex)));
        gl.VertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride,
                               reinterpret_cast<void *>(offsetof(Vertex, tex) + 4 * sizeof(float)));
        gl.VertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(offsetof(Vertex, normal)));
        for (GLuint i = 0; i < 5; i++) gl.EnableVertexAttribArray(i);
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gl.PixelStorei(GL_PACK_ALIGNMENT, 4);
        return true;
    }
    GLuint Shader(GLenum kind, const char *body, bool flat) {
        const char *parts[] = {"#version 300 es\n", flat ? "#define COLOR_QUALIFIER flat\n" : "#define COLOR_QUALIFIER\n",
                               body};
        GLuint s = gl.CreateShader(kind);
        gl.ShaderSource(s, 3, parts, nullptr);
        gl.CompileShader(s);
        GLint ok = 0;
        gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048] = {};
            gl.GetShaderInfoLog(s, sizeof log, nullptr, log);
            failure = std::string("shader: ") + log;
            return 0;
        }
        return s;
    }
    // The pack pass's program and empty vertex array; packing falls back to the CPU without them.
    void PackProgram() {
        GLuint vs = Shader(GL_VERTEX_SHADER, kPackVertexShader, false);
        GLuint fs = Shader(GL_FRAGMENT_SHADER, kPackFragmentShader, false);
        if (!vs || !fs) {
            fprintf(stderr, "gles hle: no pack pass, packing on the CPU (%s)\n", failure.c_str());
            failure.clear();
            return;
        }
        GLuint p = gl.CreateProgram();
        gl.AttachShader(p, vs);
        gl.AttachShader(p, fs);
        gl.LinkProgram(p);
        GLint ok = 0;
        gl.GetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            fprintf(stderr, "gles hle: no pack pass, packing on the CPU (link)\n");
            return;
        }
        gl.UseProgram(p);
        gl.Uniform1i(gl.GetUniformLocation(p, "uImage"), 0);
        packTurn = gl.GetUniformLocation(p, "uTurn");
        gl.GenVertexArrays(1, &packArray);
        packProgram = p;
    }
    GLuint Program(bool flat) {
        GLuint vs = Shader(GL_VERTEX_SHADER, kVertexShader, flat), fs = Shader(GL_FRAGMENT_SHADER, kFragmentShader, flat);
        if (!vs || !fs) return 0;
        GLuint p = gl.CreateProgram();
        gl.AttachShader(p, vs);
        gl.AttachShader(p, fs);
        const char *names[] = {"aPos", "aColor", "aTex0", "aTex1", "aNormal"};
        for (GLuint i = 0; i < 5; i++) gl.BindAttribLocation(p, i, names[i]);
        gl.LinkProgram(p);
        GLint ok = 0;
        gl.GetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[2048] = {};
            gl.GetProgramInfoLog(p, sizeof log, nullptr, log);
            failure = std::string("program: ") + log;
            return 0;
        }
        gl.UniformBlockBinding(p, gl.GetUniformBlockIndex(p, "State"), 0);
        gl.UseProgram(p);
        gl.Uniform1i(gl.GetUniformLocation(p, "uTex0"), 0);
        gl.Uniform1i(gl.GetUniformLocation(p, "uTex1"), 1);
        return p;
    }

    void BindSurface(uint32_t key, uint32_t width, uint32_t height) {
        Surface &s = surfaces[key];
        if (!s.framebuffer || s.width != width || s.height != height) {
            if (s.framebuffer) {
                gl.DeleteFramebuffers(1, &s.framebuffer);
                gl.DeleteRenderbuffers(1, &s.depth);
                gl.DeleteTextures(1, &s.color);
            }
            s.width = width;
            s.height = height;
            gl.GenFramebuffers(1, &s.framebuffer);
            gl.GenTextures(1, &s.color);
            gl.ActiveTexture(GL_TEXTURE0);
            gl.BindTexture(GL_TEXTURE_2D, s.color);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            gl.BindTexture(GL_TEXTURE_2D, 0);
            lastRaster = ~0u;
            gl.GenRenderbuffers(1, &s.depth);
            gl.BindRenderbuffer(GL_RENDERBUFFER, s.depth);
            gl.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
            gl.BindFramebuffer(GL_FRAMEBUFFER, s.framebuffer);
            gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s.color, 0);
            gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, s.depth);
            if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                fprintf(stderr, "gles hle: surface %ux%u incomplete\n", width, height);
            gl.ClearColor(0, 0, 0, 0);
            gl.ClearDepthf(1);
            gl.ClearStencil(0);
            gl.ColorMask(1, 1, 1, 1);
            gl.DepthMask(1);
            gl.StencilMask(~0u);
            gl.Disable(GL_SCISSOR_TEST);
            gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
            lastRaster = ~0u;
        }
        gl.BindFramebuffer(GL_FRAMEBUFFER, s.framebuffer);
        current = key;
    }
    GLuint Texture(uint32_t key) {
        GLuint &t = textures[key];
        if (!t) {
            gl.GenTextures(1, &t);
            gl.BindTexture(GL_TEXTURE_2D, t);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        }
        return t;
    }
    static void Toggle(const Functions &gl, GLenum cap, bool on) { on ? gl.Enable(cap) : gl.Disable(cap); }
    void ApplyRaster(const Raster &r) {
        gl.Viewport(r.viewport[0], r.viewport[1], r.viewport[2], r.viewport[3]);
        Toggle(gl, GL_SCISSOR_TEST, r.scissorTest);
        gl.Scissor(r.scissor[0], r.scissor[1], r.scissor[2], r.scissor[3]);
        gl.DepthRangef(r.depthRange[0], r.depthRange[1]);
        Toggle(gl, GL_POLYGON_OFFSET_FILL, r.polygonOffsetFill);
        gl.PolygonOffset(r.polygonOffset[0], r.polygonOffset[1]);
        gl.LineWidth(r.lineWidth > 0 ? r.lineWidth : 1);
        Toggle(gl, GL_BLEND, r.blend);
        gl.BlendFunc(r.blendSrc, r.blendDst);
        Toggle(gl, GL_DEPTH_TEST, r.depthTest);
        gl.DepthFunc(r.depthFunc);
        gl.DepthMask(r.depthMask);
        Toggle(gl, GL_CULL_FACE, r.cull);
        gl.CullFace(r.cullFace);
        gl.FrontFace(r.frontFace);
        Toggle(gl, GL_STENCIL_TEST, r.stencilTest);
        gl.StencilFunc(r.stencilFunc, r.stencilRef, r.stencilMask);
        gl.StencilOp(r.stencilFail, r.stencilZfail, r.stencilZpass);
        gl.StencilMask(r.stencilWriteMask);
        gl.ColorMask(r.colorMask[0], r.colorMask[1], r.colorMask[2], r.colorMask[3]);
        for (unsigned unit = 0; unit < 2; unit++) {
            gl.ActiveTexture(GL_TEXTURE0 + unit);
            gl.BindTexture(GL_TEXTURE_2D, r.texture[unit] ? Texture(r.texture[unit]) : 0);
        }
        gl.UseProgram(programs[r.flat ? 1 : 0]);
    }
    void Draw(Frame &frame, uint32_t readSurface, Readback *out) {
        const auto start = std::chrono::steady_clock::now();
        if (!frame.vertices.empty()) {
            gl.BindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
            gl.BufferData(GL_ARRAY_BUFFER, frame.vertices.size() * sizeof(Vertex), frame.vertices.data(),
                          GL_STREAM_DRAW);
        }
        if (!frame.blocks.empty()) {
            staging.assign(frame.blocks.size() * blockStride, 0);
            for (size_t i = 0; i < frame.blocks.size(); i++)
                memcpy(staging.data() + i * blockStride, &frame.blocks[i], sizeof(Block));
            gl.BindBuffer(GL_UNIFORM_BUFFER, uniformBuffer);
            // A size that only grows, orphaned each frame: after a BufferData that shrank the buffer, the NVIDIA
            // desktop driver drew with the old contents.
            if (staging.size() > uniformCapacity)
                uniformCapacity = std::max<size_t>(staging.size() * 2, 64 * blockStride);
            gl.BufferData(GL_UNIFORM_BUFFER, GLsizeiptr(uniformCapacity), nullptr, GL_STREAM_DRAW);
            gl.BufferSubData(GL_UNIFORM_BUFFER, 0, GLsizeiptr(staging.size()), staging.data());
        }
        if (current) BindSurface(current, surfaces[current].width, surfaces[current].height);
        lastRaster = ~0u;
        uint32_t lastBlock = ~0u;
        for (Command &c : frame.commands) {
            switch (c.type) {
                case Command::surface:
                    BindSurface(c.a, c.b, c.c);
                    break;
                case Command::clear: {
                    if (!current) break;
                    const Raster &r = frame.rasters[c.state];
                    ApplyRaster(r);
                    lastRaster = c.state;
                    gl.ClearColor(c.f[0], c.f[1], c.f[2], c.f[3]);
                    gl.ClearDepthf(c.f[4]);
                    gl.ClearStencil(c.b);
                    gl.Clear(c.a & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT));
                    break;
                }
                case Command::draw:
                    if (!current) break;
                    if (c.state != lastRaster) {
                        ApplyRaster(frame.rasters[c.state]);
                        lastRaster = c.state;
                    }
                    if (c.state != lastBlock) {
                        gl.BindBufferRange(GL_UNIFORM_BUFFER, 0, uniformBuffer, GLintptr(c.state) * blockStride,
                                           sizeof(Block));
                        lastBlock = c.state;
                    }
                    gl.DrawArrays(c.a, c.b, c.c);
                    break;
                case Command::texImage:
                    gl.ActiveTexture(GL_TEXTURE0);
                    gl.BindTexture(GL_TEXTURE_2D, Texture(c.a));
                    gl.TexImage2D(GL_TEXTURE_2D, c.b, GL_RGBA8, c.c, c.d, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                                  c.data.empty() ? nullptr : c.data.data());
                    lastRaster = ~0u;
                    break;
                case Command::texSubImage:
                    gl.ActiveTexture(GL_TEXTURE0);
                    gl.BindTexture(GL_TEXTURE_2D, Texture(c.a));
                    gl.TexSubImage2D(GL_TEXTURE_2D, c.b, c.e[0], c.e[1], c.c, c.d, GL_RGBA, GL_UNSIGNED_BYTE,
                                     c.data.data());
                    lastRaster = ~0u;
                    break;
                case Command::texParams:
                    gl.ActiveTexture(GL_TEXTURE0);
                    gl.BindTexture(GL_TEXTURE_2D, Texture(c.a));
                    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, c.b);
                    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, c.c);
                    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, c.d);
                    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, c.e[0]);
                    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, c.e[1]);
                    lastRaster = ~0u;
                    break;
                case Command::texDelete: {
                    auto at = textures.find(c.a);
                    if (at != textures.end()) {
                        gl.DeleteTextures(1, &at->second);
                        textures.erase(at);
                    }
                    lastRaster = ~0u;
                    break;
                }
                case Command::copyTexImage:
                    if (!current) break;
                    gl.ActiveTexture(GL_TEXTURE0);
                    gl.BindTexture(GL_TEXTURE_2D, Texture(c.a));
                    gl.CopyTexImage2D(GL_TEXTURE_2D, c.b, GL_RGBA8, c.e[0], c.e[1], c.e[2], c.e[3], 0);
                    lastRaster = ~0u;
                    break;
                case Command::copyTexSubImage:
                    if (!current) break;
                    gl.ActiveTexture(GL_TEXTURE0);
                    gl.BindTexture(GL_TEXTURE_2D, Texture(c.a));
                    gl.CopyTexSubImage2D(GL_TEXTURE_2D, c.b, c.c, c.d, c.e[0], c.e[1], c.e[2], c.e[3]);
                    lastRaster = ~0u;
                    break;
                case Command::readTexture: {
                    if (!c.out) break;
                    c.out->assign(size_t(c.c) * c.d * 4, 0);
                    auto at = textures.find(c.a);
                    if (at == textures.end()) break;
                    if (!readFramebuffer) gl.GenFramebuffers(1, &readFramebuffer);
                    gl.BindFramebuffer(GL_FRAMEBUFFER, readFramebuffer);
                    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, at->second, int(c.b));
                    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
                        gl.ReadPixels(0, 0, int(c.c), int(c.d), GL_RGBA, GL_UNSIGNED_BYTE, c.out->data());
                    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
                    gl.BindFramebuffer(GL_FRAMEBUFFER, current ? surfaces[current].framebuffer : 0);
                    break;
                }
                case Command::surfaceImage: {
                    BindSurface(c.a, c.b, c.c);
                    if (c.data.size() < size_t(c.b) * c.c * 4) break;
                    gl.ActiveTexture(GL_TEXTURE0);
                    gl.BindTexture(GL_TEXTURE_2D, surfaces[c.a].color);
                    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, int(c.b), int(c.c), GL_RGBA, GL_UNSIGNED_BYTE, c.data.data());
                    gl.BindTexture(GL_TEXTURE_2D, 0);
                    lastRaster = ~0u;
                    break;
                }
                case Command::readPixels:
                    if (!c.out) break;
                    c.out->assign(size_t(c.e[2]) * c.e[3] * 4, 0);
                    if (!current) break;
                    gl.ReadPixels(c.e[0], c.e[1], c.e[2], c.e[3], GL_RGBA, GL_UNSIGNED_BYTE, c.out->data());
                    break;
            }
        }
        worker_.drawNs += Since(start);
        if (!readSurface) return;
        auto at = surfaces.find(readSurface);
        if (at == surfaces.end()) {
            if (out) out->packed.clear();
            return;
        }
        const Surface &s = at->second;
        gl.BindFramebuffer(GL_FRAMEBUFFER, s.framebuffer);
        if (out) Read(s, *out);
        // The 2700G keeps depth and stencil on chip a tile at a time: each frame starts with them cleared.
        gl.DepthMask(1);
        gl.StencilMask(~0u);
        gl.Disable(GL_SCISSOR_TEST);
        gl.ClearDepthf(1);
        gl.ClearStencil(0);
        gl.Clear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        lastRaster = ~0u;
        if (current) gl.BindFramebuffer(GL_FRAMEBUFFER, surfaces[current].framebuffer);
    }

    static uint64_t Since(std::chrono::steady_clock::time_point start) {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
                            .count());
    }

    // Reads the surface and packs it as the guest's buffer wants it.
    void Read(const Surface &s, Readback &out) {
        const auto start = std::chrono::steady_clock::now();
        if (packProgram && s.width == out.width && s.height == out.height && !(out.bufferWidth & 1) &&
            !(out.pitch & 1)) {
            Pack(s, out);
            worker_.readNs += Since(start);
            worker_.reads++;
            return;
        }
        readback.resize(size_t(s.width) * s.height);
        gl.ReadPixels(0, 0, s.width, s.height, GL_RGBA, GL_UNSIGNED_BYTE, readback.data());
        const uint32_t width = out.width, height = out.height, rotation = out.rotation, pitch = out.pitch;
        if (s.width != width || s.height != height) {
            out.packed.clear();
        } else {
            out.packed.assign(size_t(pitch) * out.bufferHeight, 0);
            uint16_t *packed = out.packed.data();
            for (uint32_t y = 0; y < height; y++) {
                const uint32_t *p = readback.data() + size_t(height - 1 - y) * width;  // GL rows are bottom first
                for (uint32_t x = 0; x < width; x++) {
                    const uint32_t v = p[x];
                    const uint16_t c = uint16_t(((v & 0xf8) << 8) | ((v >> 5) & 0x7e0) | ((v >> 19) & 0x1f));
                    uint32_t bx = x, by = y;
                    if (rotation == 90) bx = y, by = width - 1 - x;
                    else if (rotation == 270) bx = height - 1 - y, by = x;
                    else if (rotation == 180) bx = width - 1 - x, by = height - 1 - y;
                    packed[size_t(by) * pitch + bx] = c;
                }
            }
        }
        worker_.readNs += Since(start);
        worker_.reads++;
    }

    // The pack pass: draws the guest's buffer bytes into packTarget and reads them straight into out.packed.
    void Pack(const Surface &s, Readback &out) {
        const uint32_t w = out.bufferWidth / 2, h = out.bufferHeight;
        if (!packFramebuffer || packWidth != w || packHeight != h) {
            if (!packFramebuffer) {
                gl.GenFramebuffers(1, &packFramebuffer);
                gl.GenRenderbuffers(1, &packTarget);
            }
            gl.BindRenderbuffer(GL_RENDERBUFFER, packTarget);
            gl.RenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h);
            gl.BindFramebuffer(GL_FRAMEBUFFER, packFramebuffer);
            gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, packTarget);
            packWidth = w;
            packHeight = h;
        }
        gl.BindFramebuffer(GL_FRAMEBUFFER, packFramebuffer);
        gl.Viewport(0, 0, w, h);
        gl.Disable(GL_SCISSOR_TEST);
        gl.Disable(GL_BLEND);
        gl.Disable(GL_DEPTH_TEST);
        gl.Disable(GL_STENCIL_TEST);
        gl.Disable(GL_CULL_FACE);
        gl.Disable(GL_POLYGON_OFFSET_FILL);
        gl.ColorMask(1, 1, 1, 1);
        gl.UseProgram(packProgram);
        gl.Uniform4i(packTurn, int(out.rotation), int(out.width), int(out.height), 0);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.BindTexture(GL_TEXTURE_2D, s.color);
        gl.BindVertexArray(packArray);
        gl.DrawArrays(GL_TRIANGLES, 0, 3);
        gl.BindVertexArray(vertexArray);
        out.packed.assign(size_t(out.pitch) * h, 0);
        gl.PixelStorei(GL_PACK_ROW_LENGTH, out.pitch / 2);
        gl.ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, out.packed.data());
        gl.PixelStorei(GL_PACK_ROW_LENGTH, 0);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, s.framebuffer);
        lastRaster = ~0u;
    }

    static constexpr uint64_t kQueued = 2;
    Times times;  // the emulation thread's
    struct {
        uint64_t drawNs = 0, readNs = 0, reads = 0;
    } worker_;  // the renderer thread's, read under the lock once the queue is empty
    std::thread worker;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::function<void()>> jobs;
    std::vector<std::shared_ptr<Frame>> spare;
    uint64_t queued = 0, finished = 0;
    bool started = false, ready = false, stopping = false;
    std::string failure, name, device;
    PFNEGLGETPROCADDRESSPROC eglGetProc = nullptr;
    GLuint programs[2] = {}, vertexArray = 0, vertexBuffer = 0, uniformBuffer = 0;
    GLuint packProgram = 0, packArray = 0, packFramebuffer = 0, packTarget = 0, readFramebuffer = 0;
    GLint packTurn = -1;
    uint32_t packWidth = 0, packHeight = 0;
    size_t blockStride = 0, uniformCapacity = 0;
    std::vector<uint8_t> staging;
    std::vector<uint32_t> readback;
    std::unordered_map<uint32_t, Surface> surfaces;
    std::unordered_map<uint32_t, GLuint> textures;
    uint32_t current = 0, lastRaster = ~0u;
};

}  // namespace

std::unique_ptr<Renderer> Renderer::Create(std::string &error) {
    std::unique_ptr<GlesRenderer> r(new GlesRenderer);
    if (!r->Start(error)) return nullptr;
    return r;
}

}  // namespace gleshle

#else

namespace gleshle {
std::unique_ptr<Renderer> Renderer::Create(std::string &error) {
    error = "no GLES 3 headers";
    return nullptr;
}
}  // namespace gleshle

#endif
