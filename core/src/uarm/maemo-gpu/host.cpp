#include "host.h"
#include "values.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

#include <algorithm>
#include <array>
#include <climits>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "../uarm/maemo_gpu_mailbox.h"

namespace maemo_gpu {
namespace {
constexpr unsigned maxClients = 8;
constexpr unsigned maxObjects = 32;
constexpr unsigned maxDimension = 1024;

template <class Handle>
struct Object {
    uint32_t id = 0;
    Handle handle = nullptr;
    bool destroyed = false;
};

struct Surface : Object<EGLSurface> {
    unsigned width = 0, height = 0;
};

struct GlNames {
    GLuint add(GLuint host) {
        if (!host) return 0;
        while (next != UINT32_MAX && handles.count(next)) ++next;
        if (next == UINT32_MAX) return 0;
        for (auto it = handles.begin(); it != handles.end(); ++it)
            if (it->second == host) { handles.erase(it); break; }
        const GLuint guest = next++;
        handles.emplace(guest, host);
        return guest;
    }

    GLuint host(GLuint guest) const {
        if (!guest) return 0;
        auto it = handles.find(guest);
        return it == handles.end() ? UINT32_MAX : it->second;
    }

    GLuint reserve(GLuint guest, void (*generate)(GLsizei, GLuint*)) {
        if (!guest) return 0;
        const auto previous = handles.find(guest);
        if (previous != handles.end()) return previous->second;
        GLuint name = 0;
        generate(1, &name);
        if (name) handles.emplace(guest, name);
        return name;
    }

    GLuint guest(GLuint host) const {
        for (const auto& [id, value] : handles)
            if (value == host) return id;
        return 0;
    }

    void remove(GLuint guest) { handles.erase(guest); }
    void replace(GLuint guest, GLuint host) { handles[guest] = host; }

    GLuint next = 1;
    std::map<GLuint, GLuint> handles;
};

struct GlShareGroup {
    GlNames textures, renderbuffers, programs, shaders;
    std::map<GLuint, std::vector<GLint>> locations;
    // Attribute bindings per host program, replayed when a program in use links into a fresh one.
    std::map<GLuint, std::map<std::string, GLuint>> attributes;
    // Host programs kept in use after a failed relink, with the guest program they still run.
    // They are already deleted on the host, so GL frees them once nothing uses them.
    std::map<GLuint, GLuint> retired;

    // A new host program can reuse a freed name.
    void forget(GLuint host) {
        locations.erase(host);
        attributes.erase(host);
        retired.erase(host);
    }
};

struct Context : Object<EGLContext> {
    std::shared_ptr<GlShareGroup> shared;
    GlNames framebuffers;
    GLuint currentProgram = 0;

    GLint guestLocation(GLuint program, GLint host) {
        if (host < 0) return -1;
        auto& locations = shared->locations[program];
        const auto existing = std::find(locations.begin(), locations.end(), host);
        if (existing != locations.end()) return GLint(existing - locations.begin());
        locations.push_back(host);
        return GLint(locations.size() - 1);
    }

    bool restoreLocation(GLuint program, GLint guest, GLint host) {
        if (guest < 0) return guest == -1;
        auto& locations = shared->locations[program];
        const auto index = size_t(guest);
        if (index > locations.size()) return false;
        // Hosts can optimise different uniforms away. Keep the token already in guest RAM.
        if (index == locations.size()) locations.push_back(host);
        else if (locations[index] < 0) locations[index] = host;
        else if (host >= 0 && locations[index] != host) return false;
        return true;
    }

    GLint hostLocation(GLint guest) const {
        if (guest < 0) return guest;
        const auto program = shared->locations.find(currentProgram);
        return program != shared->locations.end() && size_t(guest) < program->second.size() ?
            program->second[guest] : std::numeric_limits<GLint>::max();
    }

    const GlNames* binding(GLenum pname) const {
        switch (pname) {
            case GL_TEXTURE_BINDING_2D: case GL_TEXTURE_BINDING_CUBE_MAP: return &shared->textures;
            case GL_FRAMEBUFFER_BINDING: return &framebuffers;
            case GL_RENDERBUFFER_BINDING: return &shared->renderbuffers;
            case GL_CURRENT_PROGRAM: return &shared->programs;
            default: return nullptr;
        }
    }
};

struct Client {
    uint32_t id = 0;
    std::array<Context, maxObjects> contexts;
    std::array<Surface, maxObjects> surfaces;
    uint32_t context = 0, draw = 0, read = 0;
};

template <class T>
T scalar(uint32_t bits) {
    if constexpr (std::is_same_v<T, GLfloat>) {
        GLfloat value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    return static_cast<T>(bits);
}

template <class Ret, class... Args, std::size_t... indices>
FrondGpuStatus callGl(Ret (*function)(Args...), const FrondGpuCommand& header, const uint8_t* input,
                     uint8_t* output, std::index_sequence<indices...>) {
    if (header.inputBytes != sizeof...(Args) * sizeof(uint32_t) ||
        header.outputBytes != (std::is_void_v<Ret> ? 0 : sizeof(uint32_t))) return FROND_GPU_BAD_SIZE;
    std::array<uint32_t, sizeof...(Args)> words{};
    if constexpr (sizeof...(Args)) std::memcpy(words.data(), input, header.inputBytes);
    if constexpr (std::is_void_v<Ret>) function(scalar<Args>(words[indices])...);
    else {
        const uint32_t result = function(scalar<Args>(words[indices])...);
        std::memcpy(output, &result, sizeof(result));
    }
    return FROND_GPU_OK;
}

struct SharedDisplay {
    std::mutex lock;
    EGLDisplay display = EGL_NO_DISPLAY;
    unsigned users = 0;

    EGLDisplay acquire() {
        std::lock_guard<std::mutex> guard(lock);
        if (!users) {
            display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr))
                return EGL_NO_DISPLAY;
        }
        ++users;
        return display;
    }

    void release() {
        std::lock_guard<std::mutex> guard(lock);
        if (!--users) {
            eglTerminate(display);
            display = EGL_NO_DISPLAY;
        }
    }
} sharedDisplay;

class Egl {
public:
    Egl(PresentFrame present, void* context) : onPresent(present), presentContext(context) {}

    ~Egl() {
        if (display == EGL_NO_DISPLAY) return;
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        for (auto& client : clients) destroy(client);
        sharedDisplay.release();
        eglReleaseThread();
    }

    bool restoreNextId(uint32_t id) {
        if (!id || nextId != 1) return false;
        nextId = id;
        return true;
    }

    FrondGpuStatus dispatch(const FrondGpuCommand& header, const uint8_t* input,
                            uint8_t* output, const uint8_t* expected) {
        if (header.opcode == FROND_GPU_RESET) {
            if (header.client || header.inputBytes || header.outputBytes) return FROND_GPU_BAD_SIZE;
            for (auto& client : clients)
                if (client.id && !destroy(client)) return FROND_GPU_DRIVER_ERROR;
            return FROND_GPU_OK;
        }
        if (header.opcode == FROND_GPU_OPEN) {
            if (header.client || header.inputBytes || header.outputBytes != sizeof(uint32_t))
                return FROND_GPU_BAD_SIZE;
            if (!initialise()) return FROND_GPU_UNAVAILABLE;
            auto* client = find(clients, 0);
            if (!client || !allocateId(client->id)) return FROND_GPU_LIMIT;
            std::memcpy(output, &client->id, sizeof(client->id));
            return FROND_GPU_OK;
        }
        auto* client = header.client ? find(clients, header.client) : nullptr;
        if (!client) return FROND_GPU_BAD_HANDLE;

        // This part of the ABI carries at most three scalar parameters.
        uint32_t args[3]{};
        if (header.inputBytes <= sizeof(args))
            std::memcpy(args, input, header.inputBytes);
        const auto size = [&](unsigned words, unsigned reply = 0) {
            return header.inputBytes == words * sizeof(uint32_t) && header.outputBytes == reply;
        };
        switch (header.opcode) {
            case FROND_GPU_CLOSE:
                if (!size(0)) return FROND_GPU_BAD_SIZE;
                return destroy(*client) ? FROND_GPU_OK : FROND_GPU_DRIVER_ERROR;
            case FROND_GPU_CREATE_CONTEXT:
                if (!size(1, sizeof(uint32_t))) return FROND_GPU_BAD_SIZE;
                return createContext(*client, args[0], output);
            case FROND_GPU_DESTROY_CONTEXT:
                if (!size(1)) return FROND_GPU_BAD_SIZE;
                return destroyContext(*client, args[0]);
            case FROND_GPU_CREATE_SURFACE:
                if (!size(2, sizeof(uint32_t))) return FROND_GPU_BAD_SIZE;
                return createSurface(*client, args[0], args[1], output);
            case FROND_GPU_DESTROY_SURFACE:
                if (!size(1)) return FROND_GPU_BAD_SIZE;
                return destroySurface(*client, args[0]);
            case FROND_GPU_MAKE_CURRENT:
                if (!size(3)) return FROND_GPU_BAD_SIZE;
                return makeCurrent(*client, args[0], args[1], args[2]);
            case FROND_GPU_PRESENT:
                if (header.inputBytes != sizeof(uint32_t)) return FROND_GPU_BAD_SIZE;
                return present(*client, args[0], output, header.outputBytes);
            default: return dispatchGl(*client, header, input, output, expected);
        }
    }

private:
    FrondGpuStatus dispatchGl(Client& client, const FrondGpuCommand& header,
                              const uint8_t* input, uint8_t* output, const uint8_t* expected) {
        if (!client.context) return FROND_GPU_BAD_HANDLE;
        if (!bind(client)) return FROND_GPU_DRIVER_ERROR;
        auto& context = *find(client.contexts, client.context);
        auto& group = *context.shared;
        std::array<uint32_t, 5> args{};
        if (header.inputBytes <= sizeof(args)) std::memcpy(args.data(), input, header.inputBytes);
        auto rewrite = [&](unsigned index, const GlNames& names) { args[index] = names.host(args[index]); };
        auto bindObject = [&](auto bind, auto generate, GlNames& names, bool validTarget) {
            if (header.inputBytes != 8 || header.outputBytes) return FROND_GPU_BAD_SIZE;
            if (!validTarget) bind(args[0], 0);
            else {
                const auto name = names.reserve(args[1], generate);
                if (name || !args[1]) bind(args[0], name);
            }
            return FROND_GPU_OK;
        };
        switch (header.opcode) {
            case FROND_GPU_glAttachShader:
                rewrite(0, group.programs); rewrite(1, group.shaders); break;
            case FROND_GPU_glBindFramebuffer:
                return bindObject(glBindFramebuffer, glGenFramebuffers, context.framebuffers, args[0] == GL_FRAMEBUFFER);
            case FROND_GPU_glBindRenderbuffer:
                return bindObject(glBindRenderbuffer, glGenRenderbuffers, group.renderbuffers, args[0] == GL_RENDERBUFFER);
            case FROND_GPU_glBindTexture:
                return bindObject(glBindTexture, glGenTextures, group.textures,
                                  args[0] == GL_TEXTURE_2D || args[0] == GL_TEXTURE_CUBE_MAP);
            case FROND_GPU_glIsTexture:
                rewrite(0, group.textures);
                if (args[0] == UINT32_MAX) args[0] = 0;
                break;
            case FROND_GPU_glCompileShader: case FROND_GPU_glDeleteShader: rewrite(0, group.shaders); break;
            case FROND_GPU_glDeleteProgram: {
                if (header.inputBytes != 4 || header.outputBytes) return FROND_GPU_BAD_SIZE;
                const auto program = group.programs.host(args[0]);
                glDeleteProgram(program);
                // Drop what is kept for host programs that are really gone; one still in use lives on.
                if (!glIsProgram(program)) group.forget(program);
                for (auto it = group.retired.begin(); it != group.retired.end();) {
                    if (glIsProgram(it->first)) ++it;
                    else {
                        const auto gone = it->first;
                        ++it;
                        group.forget(gone);
                    }
                }
                return FROND_GPU_OK;
            }
            case FROND_GPU_glFramebufferRenderbuffer: rewrite(3, group.renderbuffers); break;
            case FROND_GPU_glFramebufferTexture2D: rewrite(3, group.textures); break;
            case FROND_GPU_glUniform1f: args[0] = uint32_t(context.hostLocation(GLint(args[0]))); break;
            case FROND_GPU_glPixelStorei:
                // ES 2 takes only the two alignments. Other names would let host reads and uploads
                // run past the mailbox buffers, so they become a name or value the host GL refuses
                // with the same GL_INVALID_ENUM or GL_INVALID_VALUE the SGX driver gives.
                if (args[0] != GL_PACK_ALIGNMENT && args[0] != GL_UNPACK_ALIGNMENT) args[0] = 0;
                else if (args[1] != 1 && args[1] != 2 && args[1] != 4 && args[1] != 8) args[1] = 0;
                break;
            case FROND_GPU_glCreateProgram: {
                if (header.inputBytes || header.outputBytes != 4) return FROND_GPU_BAD_SIZE;
                const auto program = glCreateProgram();
                group.forget(program);
                const auto id = group.programs.add(program);
                std::memcpy(output, &id, sizeof(id));
                return FROND_GPU_OK;
            }
            case FROND_GPU_glCreateShader: {
                if (header.inputBytes != 4 || header.outputBytes != 4) return FROND_GPU_BAD_SIZE;
                const auto id = group.shaders.add(glCreateShader(args[0]));
                std::memcpy(output, &id, sizeof(id));
                return FROND_GPU_OK;
            }
            case FROND_GPU_glLinkProgram: {
                if (header.inputBytes != 4 || header.outputBytes) return FROND_GPU_BAD_SIZE;
                const auto program = group.programs.host(args[0]);
                if (!program || program == UINT32_MAX) {
                    glLinkProgram(program);
                    return FROND_GPU_OK;
                }
                const auto linked = [](GLuint name) {
                    GLint status = GL_FALSE;
                    glGetProgramiv(name, GL_LINK_STATUS, &status);
                    return status == GL_TRUE;
                };
                // As in the ES 2 spec and the SGX driver, a failed relink of the program in use leaves its
                // last executable running and taking uniforms; some host drivers (Mesa) refuse the uniforms.
                // So a program this context uses links into a fresh host program, which replaces it only
                // on success. If another context of the share group also has it current, it keeps linking
                // in place so that context picks up the new executable too.
                const auto usedBy = [&](GLuint name, bool others) {
                    for (const auto& other : client.contexts)
                        if (other.id && other.shared == context.shared && (!others || &other != &context) &&
                            other.currentProgram == name) return true;
                    return false;
                };
                if (context.currentProgram != program || usedBy(program, true)) {
                    glLinkProgram(program);
                    if (linked(program)) {
                        group.locations.erase(program);
                        // This guest program still runs the executable kept from a failed relink.
                        const auto old = group.retired.find(context.currentProgram);
                        if (old != group.retired.end() && old->second == args[0]) {
                            glUseProgram(program);
                            const auto kept = context.currentProgram;
                            context.currentProgram = program;
                            if (!usedBy(kept, false)) group.forget(kept);
                        }
                    }
                    return FROND_GPU_OK;
                }
                const auto fresh = glCreateProgram();
                if (!fresh) return FROND_GPU_DRIVER_ERROR;
                group.forget(fresh);
                GLint count = 0;
                glGetProgramiv(program, GL_ATTACHED_SHADERS, &count);
                std::vector<GLuint> shaders(size_t(std::max(count, 0)));
                if (count > 0) glGetAttachedShaders(program, count, nullptr, shaders.data());
                for (const auto shader : shaders) glAttachShader(fresh, shader);
                const auto attributes = group.attributes[program];
                for (const auto& [name, index] : attributes) glBindAttribLocation(fresh, index, name.c_str());
                glLinkProgram(fresh);
                group.attributes[fresh] = attributes;
                group.programs.replace(args[0], fresh);
                // GL frees the old program once no context uses it.
                glDeleteProgram(program);
                if (linked(fresh)) {
                    glUseProgram(fresh);
                    context.currentProgram = fresh;
                } else group.retired[program] = args[0];
                return FROND_GPU_OK;
            }
            case FROND_GPU_glUseProgram: {
                if (header.inputBytes != 4 || header.outputBytes) return FROND_GPU_BAD_SIZE;
                glUseProgram(group.programs.host(args[0]));
                GLint program = 0;
                glGetIntegerv(GL_CURRENT_PROGRAM, &program);
                context.currentProgram = GLuint(program);
                return FROND_GPU_OK;
            }
        }
        const auto* scalarInput = reinterpret_cast<const uint8_t*>(args.data());
        switch (header.opcode) {
            case FROND_GPU_GL_RENDERBUFFER_STORAGE: {
                uint32_t words[4];
                if (header.inputBytes != sizeof(words)) return FROND_GPU_BAD_SIZE;
                std::memcpy(words, input, sizeof(words));
                if (words[2] > FROND_GPU_MAX_DIMENSION || words[3] > FROND_GPU_MAX_DIMENSION)
                    return FROND_GPU_LIMIT;
                return callGl(glRenderbufferStorage, header, input, output, std::make_index_sequence<4>{});
            }
#define GPU_VOID(name, prototype, arguments, ...)                                                \
            case FROND_GPU_##name:                                                                \
                return callGl(name, header, scalarInput, output,                                       \
                              std::make_index_sequence<std::tuple_size_v<std::tuple<__VA_ARGS__>>>{});
#define GPU_VALUE(type, fallback, name, ...) GPU_VOID(name, __VA_ARGS__)
#include "scalar.inc"
#undef GPU_VOID
#undef GPU_VALUE
            default: return dispatchGlData(context, header, input, output, expected);
        }
    }

    FrondGpuStatus dispatchGlData(Context& context, const FrondGpuCommand& cmd,
                                  const uint8_t* input, uint8_t* output, const uint8_t* expected) {
        auto& group = *context.shared;
        const auto size = [&](unsigned words, unsigned reply) {
            return cmd.inputBytes == words * sizeof(uint32_t) && cmd.outputBytes == reply;
        };
        std::array<uint32_t, 8> args{};
        std::memcpy(args.data(), input, std::min<std::size_t>(cmd.inputBytes, sizeof(args)));
        switch (cmd.opcode) {
            case FROND_GPU_GL_SHADER_SOURCE:
            case FROND_GPU_GL_BIND_ATTRIB_LOCATION:
            case FROND_GPU_GL_GET_UNIFORM_LOCATION: {
                const bool attrib = cmd.opcode == FROND_GPU_GL_BIND_ATTRIB_LOCATION;
                const bool uniform = cmd.opcode == FROND_GPU_GL_GET_UNIFORM_LOCATION;
                const unsigned offset = attrib ? 8 : 4;
                if (cmd.inputBytes <= offset || cmd.inputBytes - offset > 65536 ||
                    cmd.outputBytes != (uniform ? 4 : 0) || input[cmd.inputBytes - 1])
                    return FROND_GPU_BAD_SIZE;
                const char* text = reinterpret_cast<const char*>(input + offset);
                if (attrib) {
                    const auto program = group.programs.host(args[0]);
                    glBindAttribLocation(program, args[1], text);
                    // Only bindings the host took; checked by hand so the guest's GL error stays pending.
                    GLint limit = 0;
                    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &limit);
                    if (program && program != UINT32_MAX && args[1] < GLuint(std::max(limit, 0)) &&
                        std::strncmp(text, "gl_", 3))
                        group.attributes[program][text] = args[1];
                }
                else if (uniform) {
                    const auto program = group.programs.host(args[0]);
                    const GLint host = glGetUniformLocation(program, text);
                    GLint location;
                    if (expected) {
                        std::memcpy(&location, expected, sizeof(location));
                        if (location >= 0 && host < 0) {
                            GLint linked = GL_FALSE;
                            glGetProgramiv(program, GL_LINK_STATUS, &linked);
                            if (linked != GL_TRUE) return FROND_GPU_DRIVER_ERROR;
                        }
                        if (!context.restoreLocation(program, location, host)) return FROND_GPU_BAD_HANDLE;
                    } else location = context.guestLocation(program, host);
                    std::memcpy(output, &location, sizeof(location));
                } else {
                    const GLint length = cmd.inputBytes - offset - 1;
                    glShaderSource(group.shaders.host(args[0]), 1, &text, &length);
                }
                return FROND_GPU_OK;
            }
            case FROND_GPU_GL_GET_STRING: {
                if (!size(1, 512)) return FROND_GPU_BAD_SIZE;
                const auto name = args[0];
                if (name == GL_EXTENSIONS) return FROND_GPU_OK;
                const char* string = nullptr;
                if (name == GL_VERSION) string = "OpenGL ES 2.0 Frond";
                else if (name == GL_SHADING_LANGUAGE_VERSION) string = "OpenGL ES GLSL ES 1.00";
                else string = reinterpret_cast<const char*>(glGetString(name));
                if (!string) return FROND_GPU_BAD_COMMAND;
                std::memcpy(output, string, std::min(std::strlen(string), size_t{511}));
                return FROND_GPU_OK;
            }
            case FROND_GPU_GL_GET_INT:
            case FROND_GPU_GL_GET_FLOAT: {
                if (!size(1, 16)) return FROND_GPU_BAD_SIZE;
                if (!frond_gpu_gl_values(args[0])) return FROND_GPU_UNSUPPORTED;
                switch (args[0]) {
                    case GL_NUM_COMPRESSED_TEXTURE_FORMATS: case GL_NUM_SHADER_BINARY_FORMATS:
                        return FROND_GPU_OK;
                    case GL_MAX_TEXTURE_SIZE: case GL_MAX_RENDERBUFFER_SIZE: case GL_MAX_CUBE_MAP_TEXTURE_SIZE:
                    case GL_MAX_VERTEX_ATTRIBS:
                        if (cmd.opcode == FROND_GPU_GL_GET_INT) {
                            const GLint limit = args[0] == GL_MAX_VERTEX_ATTRIBS ?
                                FROND_GPU_MAX_ATTRIBUTES : FROND_GPU_MAX_DIMENSION;
                            std::memcpy(output, &limit, sizeof(limit));
                            return FROND_GPU_OK;
                        }
                        break;
                }
                if (const auto* names = context.binding(args[0])) {
                    GLint value = 0;
                    glGetIntegerv(args[0], &value);
                    GLuint guest = names->guest(GLuint(value));
                    const auto old = args[0] == GL_CURRENT_PROGRAM ? group.retired.find(GLuint(value)) : group.retired.end();
                    if (!guest && old != group.retired.end()) guest = old->second;
                    if (cmd.opcode == FROND_GPU_GL_GET_INT) std::memcpy(output, &guest, sizeof(guest));
                    else {
                        const GLfloat number = guest;
                        std::memcpy(output, &number, sizeof(number));
                    }
                    return FROND_GPU_OK;
                }
                if (cmd.opcode == FROND_GPU_GL_GET_INT) {
                    GLint values[4]{};
                    glGetIntegerv(args[0], values);
                    std::memcpy(output, values, sizeof(values));
                } else {
                    GLfloat values[4]{};
                    glGetFloatv(args[0], values);
                    std::memcpy(output, values, sizeof(values));
                }
                return FROND_GPU_OK;
            }
            case FROND_GPU_GL_GET_PROGRAM:
            case FROND_GPU_GL_GET_SHADER:
            case FROND_GPU_GL_GET_TEX_PARAM: {
                const bool texture = cmd.opcode == FROND_GPU_GL_GET_TEX_PARAM;
                if (!size(2, 4)) return FROND_GPU_BAD_SIZE;
                GLint value = 0;
                if (texture) {
                    switch (args[1]) {
                        case GL_TEXTURE_MAG_FILTER: case GL_TEXTURE_MIN_FILTER:
                        case GL_TEXTURE_WRAP_S: case GL_TEXTURE_WRAP_T:
                            glGetTexParameteriv(args[0], args[1], &value);
                            break;
                        default: return FROND_GPU_UNSUPPORTED;
                    }
                } else if (cmd.opcode == FROND_GPU_GL_GET_PROGRAM) glGetProgramiv(group.programs.host(args[0]), args[1], &value);
                else glGetShaderiv(group.shaders.host(args[0]), args[1], &value);
                std::memcpy(output, &value, sizeof(value));
                return FROND_GPU_OK;
            }
            case FROND_GPU_GL_LOG_PROGRAM:
            case FROND_GPU_GL_LOG_SHADER: {
                if (cmd.inputBytes != 4 || cmd.outputBytes < 4 || cmd.outputBytes > 65540)
                    return FROND_GPU_BAD_SIZE;
                GLsizei written = 0;
                auto* text = reinterpret_cast<char*>(output + 4);
                const auto length = GLsizei(cmd.outputBytes - 4);
                if (cmd.opcode == FROND_GPU_GL_LOG_PROGRAM)
                    glGetProgramInfoLog(group.programs.host(args[0]), length, &written, text);
                else glGetShaderInfoLog(group.shaders.host(args[0]), length, &written, text);
                std::memcpy(output, &written, sizeof(written));
                return FROND_GPU_OK;
            }
            case FROND_GPU_GL_GEN_OBJECTS:
            case FROND_GPU_GL_DELETE_OBJECTS: {
                const uint32_t kind = args[0], count = args[1];
                if (count > 64) return FROND_GPU_LIMIT;
                GLuint objects[64]{};
                GlNames* names = nullptr;
                switch (kind) {
                    case FROND_GPU_TEXTURE: names = &group.textures; break;
                    case FROND_GPU_FRAMEBUFFER: names = &context.framebuffers; break;
                    case FROND_GPU_RENDERBUFFER: names = &group.renderbuffers; break;
                    default: return FROND_GPU_BAD_COMMAND;
                }
                if (cmd.opcode == FROND_GPU_GL_GEN_OBJECTS) {
                    if (!size(2, count * 4)) return FROND_GPU_BAD_SIZE;
                    switch (kind) {
                        case FROND_GPU_TEXTURE: glGenTextures(count, objects); break;
                        case FROND_GPU_FRAMEBUFFER: glGenFramebuffers(count, objects); break;
                        case FROND_GPU_RENDERBUFFER: glGenRenderbuffers(count, objects); break;
                        default: return FROND_GPU_BAD_COMMAND;
                    }
                    for (unsigned i = 0; i < count; ++i) objects[i] = names->add(objects[i]);
                    std::memcpy(output, objects, cmd.outputBytes);
                } else {
                    if (!size(2 + count, 0)) return FROND_GPU_BAD_SIZE;
                    for (unsigned i = 0; i < count; ++i) {
                        GLuint guest;
                        std::memcpy(&guest, input + 8 + i * 4, sizeof(guest));
                        const auto host = names->host(guest);
                        objects[i] = host == UINT32_MAX ? 0 : host;
                        names->remove(guest);
                    }
                    switch (kind) {
                        case FROND_GPU_TEXTURE: glDeleteTextures(count, objects); break;
                        case FROND_GPU_FRAMEBUFFER: glDeleteFramebuffers(count, objects); break;
                        case FROND_GPU_RENDERBUFFER: glDeleteRenderbuffers(count, objects); break;
                        default: return FROND_GPU_BAD_COMMAND;
                    }
                }
                return FROND_GPU_OK;
            }
            case FROND_GPU_GL_TEX_IMAGE:
            case FROND_GPU_GL_TEX_SUBIMAGE: {
                if (cmd.inputBytes < sizeof(args) || cmd.outputBytes) return FROND_GPU_BAD_SIZE;
                const bool sub = cmd.opcode == FROND_GPU_GL_TEX_SUBIMAGE;
                const unsigned width = args[sub ? 4 : 3], height = args[sub ? 5 : 4];
                GLint alignment = 4;
                glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
                const unsigned length = frond_gpu_image_bytes(width, height, args[6], args[7], alignment);
                if (length == UINT_MAX) return FROND_GPU_BAD_SIZE;
                const unsigned have = cmd.inputBytes - sizeof(args);
                if ((have || sub) && length != have) return FROND_GPU_BAD_SIZE;
                const auto* pixels = have ? input + sizeof(args) : nullptr;
                if (sub) glTexSubImage2D(args[0], args[1], args[2], args[3], width, height, args[6], args[7], pixels);
                else glTexImage2D(args[0], args[1], args[2], width, height, args[5], args[6], args[7], pixels);
                return FROND_GPU_OK;
            }
            case FROND_GPU_GL_UNIFORM_MATRIX4: {
                if (args[1] > 256 || !size(3 + 16 * args[1], 0)) return FROND_GPU_BAD_SIZE;
                std::array<GLfloat, 16 * 256> values{};
                std::memcpy(values.data(), input + 12, args[1] * 16 * sizeof(GLfloat));
                glUniformMatrix4fv(context.hostLocation(GLint(args[0])), args[1], args[2], values.data());
                return FROND_GPU_OK;
            }
            case FROND_GPU_GL_DRAW_ARRAYS:
                if (cmd.outputBytes) return FROND_GPU_BAD_SIZE;
                return drawArrays(input, cmd.inputBytes);
            case FROND_GPU_GL_READ_PIXELS: {
                if (cmd.inputBytes != 24) return FROND_GPU_BAD_SIZE;
                GLint alignment = 4;
                glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
                if (cmd.outputBytes != frond_gpu_image_bytes(args[2], args[3], args[4], args[5], alignment))
                    return FROND_GPU_BAD_SIZE;
                glReadPixels(args[0], args[1], args[2], args[3], args[4], args[5], output);
                return FROND_GPU_OK;
            }
            default: return FROND_GPU_UNSUPPORTED;
        }
    }

    static FrondGpuStatus drawArrays(const uint8_t* input, size_t bytes) {
        uint32_t header[3];
        if (bytes < sizeof(header)) return FROND_GPU_BAD_SIZE;
        std::memcpy(header, input, sizeof(header));
        const uint32_t mode = header[0], count = header[1], arrays = header[2];
        if (count > 65536 || arrays > FROND_GPU_MAX_ATTRIBUTES) return FROND_GPU_LIMIT;
        const size_t prefix = sizeof(header) + arrays * sizeof(FrondGpuVertexArray);
        if (bytes < prefix) return FROND_GPU_BAD_SIZE;
        std::array<FrondGpuVertexArray, FROND_GPU_MAX_ATTRIBUTES> attribs{};
        std::memcpy(attribs.data(), input + sizeof(header), prefix - sizeof(header));
        unsigned enabled = 0;
        for (unsigned i = 0; i < arrays; ++i) {
            const auto& array = attribs[i];
            const unsigned scalarBytes = frond_gpu_attrib_type_bytes(array.type);
            if (array.index >= FROND_GPU_MAX_ATTRIBUTES || (enabled & (1u << array.index)) ||
                !scalarBytes || !array.components || array.components > 4 || array.normalized > 1 ||
                array.offset < prefix || array.offset > bytes ||
                count * array.components * scalarBytes > bytes - array.offset)
                return FROND_GPU_BAD_SIZE;
            enabled |= 1u << array.index;
        }
        GLuint buffer = 0;
        GLint previous = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous);
        glGenBuffers(1, &buffer);
        if (!buffer) return FROND_GPU_DRIVER_ERROR;
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, bytes - prefix, input + prefix, GL_STREAM_DRAW);
        for (unsigned i = 0; i < FROND_GPU_MAX_ATTRIBUTES; ++i) {
            if (enabled & (1u << i)) glEnableVertexAttribArray(i);
            else glDisableVertexAttribArray(i);
        }
        for (unsigned i = 0; i < arrays; ++i) {
            const auto& array = attribs[i];
            const auto* offset = reinterpret_cast<const void*>(uintptr_t(array.offset - prefix));
            glVertexAttribPointer(array.index, array.components, array.type, array.normalized, 0, offset);
        }
        glDrawArrays(mode, 0, count);
        for (unsigned i = 0; i < arrays; ++i) glDisableVertexAttribArray(attribs[i].index);
        glBindBuffer(GL_ARRAY_BUFFER, previous);
        glDeleteBuffers(1, &buffer);
        return FROND_GPU_OK;
    }

    template <class Objects>
    static auto find(Objects& objects, uint32_t id) -> typename Objects::value_type* {
        auto it = std::find_if(objects.begin(), objects.end(), [id](const auto& obj) { return obj.id == id; });
        return it != objects.end() ? &*it : nullptr;
    }

    bool allocateId(uint32_t& id) {
        if (nextId == std::numeric_limits<uint32_t>::max()) return false;
        id = nextId++;
        return true;
    }

    bool initialise() {
        if (display != EGL_NO_DISPLAY) return true;
        EGLDisplay candidate = sharedDisplay.acquire();
        if (candidate == EGL_NO_DISPLAY) return false;
        constexpr EGLint attributes[] = {
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, 16, EGL_STENCIL_SIZE, 8, EGL_NONE,
        };
        EGLint count = 0;
        if (!eglBindAPI(EGL_OPENGL_ES_API) ||
            !eglChooseConfig(candidate, attributes, &config, 1, &count) || count != 1) {
            sharedDisplay.release();
            return false;
        }
        display = candidate;
        return true;
    }

    FrondGpuStatus createContext(Client& client, uint32_t shareId, uint8_t* output) {
        EGLContext share = EGL_NO_CONTEXT;
        std::shared_ptr<GlShareGroup> group;
        if (shareId) {
            auto* object = find(client.contexts, shareId);
            if (!object || object->destroyed) return FROND_GPU_BAD_HANDLE;
            share = object->handle;
            group = object->shared;
        }
        auto* object = find(client.contexts, 0);
        if (!object || nextId == UINT32_MAX) return FROND_GPU_LIMIT;
        if (!group) group = std::make_shared<GlShareGroup>();
        constexpr EGLint attributes[]{EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        object->handle = eglCreateContext(display, config, share, attributes);
        if (object->handle == EGL_NO_CONTEXT) {
            *object = {};
            return FROND_GPU_DRIVER_ERROR;
        }
        allocateId(object->id);
        object->shared = std::move(group);
        std::memcpy(output, &object->id, sizeof(object->id));
        return FROND_GPU_OK;
    }

    FrondGpuStatus createSurface(Client& client, unsigned width, unsigned height, uint8_t* output) {
        if (!width || !height || width > maxDimension || height > maxDimension) return FROND_GPU_BAD_SIZE;
        constexpr unsigned maxPixels = 8 * 1024 * 1024;
        auto* object = find(client.surfaces, 0);
        if (!object || width * height > maxPixels - pbufferPixels || nextId == UINT32_MAX)
            return FROND_GPU_LIMIT;
        const EGLint attributes[]{EGL_WIDTH, EGLint(width), EGL_HEIGHT, EGLint(height), EGL_NONE};
        object->handle = eglCreatePbufferSurface(display, config, attributes);
        if (object->handle == EGL_NO_SURFACE) {
            *object = {};
            return FROND_GPU_DRIVER_ERROR;
        }
        allocateId(object->id);
        object->width = width;
        object->height = height;
        pbufferPixels += width * height;
        std::memcpy(output, &object->id, sizeof(object->id));
        return FROND_GPU_OK;
    }

    bool bind(Client& client) {
        if (!client.context) return false;
        if (current == client.id) return true;
        auto* context = find(client.contexts, client.context);
        auto* draw = find(client.surfaces, client.draw);
        auto* read = find(client.surfaces, client.read);
        if (!eglMakeCurrent(display, draw->handle, read->handle, context->handle)) return false;
        current = client.id;
        return true;
    }

    bool unbind(Client& client) {
        if (current != client.id) return true;
        if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT)) return false;
        current = 0;
        return true;
    }

    FrondGpuStatus makeCurrent(Client& client, uint32_t context, uint32_t draw, uint32_t read) {
        if (!context && !draw && !read) {
            if (!unbind(client)) return FROND_GPU_DRIVER_ERROR;
        } else {
            auto* ctx = context ? find(client.contexts, context) : nullptr;
            auto* dst = draw ? find(client.surfaces, draw) : nullptr;
            auto* src = read ? find(client.surfaces, read) : nullptr;
            if (!ctx || !dst || !src || ctx->destroyed || dst->destroyed || src->destroyed)
                return FROND_GPU_BAD_HANDLE;
            if (!eglMakeCurrent(display, dst->handle, src->handle, ctx->handle))
                return FROND_GPU_DRIVER_ERROR;
            current = client.id;
        }
        client.context = context;
        client.draw = draw;
        client.read = read;
        for (auto& old : client.contexts) {
            if (old.destroyed && old.id != context && eglDestroyContext(display, old.handle)) old = {};
        }
        for (auto& old : client.surfaces) {
            if (old.destroyed && old.id != draw && old.id != read && eglDestroySurface(display, old.handle)) {
                pbufferPixels -= old.width * old.height;
                old = {};
            }
        }
        return FROND_GPU_OK;
    }

    FrondGpuStatus destroyContext(Client& client, uint32_t id) {
        auto* object = id ? find(client.contexts, id) : nullptr;
        if (!object || object->destroyed) return FROND_GPU_BAD_HANDLE;
        if (id == client.context) {
            object->destroyed = true;
            return FROND_GPU_OK;
        }
        if (!eglDestroyContext(display, object->handle)) return FROND_GPU_DRIVER_ERROR;
        *object = {};
        return FROND_GPU_OK;
    }

    FrondGpuStatus destroySurface(Client& client, uint32_t id) {
        auto* object = id ? find(client.surfaces, id) : nullptr;
        if (!object || object->destroyed) return FROND_GPU_BAD_HANDLE;
        if (id == client.draw || id == client.read) {
            object->destroyed = true;
            return FROND_GPU_OK;
        }
        if (!eglDestroySurface(display, object->handle)) return FROND_GPU_DRIVER_ERROR;
        pbufferPixels -= object->width * object->height;
        *object = {};
        return FROND_GPU_OK;
    }

    bool destroy(Client& client) {
        if (!unbind(client)) return false;
        for (auto& context : client.contexts)
            if (context.id) eglDestroyContext(display, context.handle);
        for (auto& surface : client.surfaces) {
            if (!surface.id) continue;
            eglDestroySurface(display, surface.handle);
            pbufferPixels -= surface.width * surface.height;
        }
        client = {};
        return true;
    }

    FrondGpuStatus present(Client& client, uint32_t id, uint8_t* output, unsigned bytes) {
        auto* object = id ? find(client.surfaces, id) : nullptr;
        if (!object || object->destroyed || client.draw != id || client.read != id) return FROND_GPU_BAD_HANDLE;
        if (bytes != object->width * object->height * 4) return FROND_GPU_BAD_SIZE;
        if (!bind(client)) return FROND_GPU_DRIVER_ERROR;

        // Presentation reads the default framebuffer without changing guest GL state.
        GLint framebuffer = 0, pack = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
        glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, object->width, object->height, GL_RGBA, GL_UNSIGNED_BYTE, output);
        glPixelStorei(GL_PACK_ALIGNMENT, pack);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        if (onPresent) onPresent(presentContext, client.id, object->width, object->height, output);
        return FROND_GPU_OK;
    }

    PresentFrame onPresent;
    void* presentContext;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config{};
    std::array<Client, maxClients> clients{};
    uint32_t nextId = 1, current = 0;
    unsigned pbufferPixels = 0;
};

class HostRenderer final : public Renderer {
public:
    HostRenderer(PresentFrame present, void* context) : worker([this, present, context] { run(present, context); }) {}

    ~HostRenderer() override {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
        }
        changed.notify_all();
        worker.join();
    }

    FrondGpuStatus dispatch(const FrondGpuCommand& header, const uint8_t* input, uint8_t* output) override {
        return replay(header, input, output, nullptr);
    }

    FrondGpuStatus replay(const FrondGpuCommand& header, const uint8_t* input,
                         uint8_t* output, const uint8_t* expected) override {
        Request call{header, input, output, expected};
        return submit(call);
    }

    bool restoreNextId(uint32_t id) override {
        Request call{};
        call.nextId = id;
        return submit(call) == FROND_GPU_OK;
    }

private:
    struct Request {
        FrondGpuCommand header;
        const uint8_t* input;
        uint8_t* output;
        const uint8_t* expected;
        uint32_t nextId = 0;
        FrondGpuStatus result = FROND_GPU_UNAVAILABLE;
        bool done = false;
    };

    FrondGpuStatus submit(Request& call) {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [this] { return request == nullptr; });
        request = &call;
        changed.notify_all();
        changed.wait(lock, [&call] { return call.done; });
        return call.result;
    }

    void run(PresentFrame present, void* context) {
        Egl egl(present, context);
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait(lock, [this] { return stop || request != nullptr; });
            if (stop) return;
            Request& call = *request;
            lock.unlock();
            const auto result = call.nextId ? (egl.restoreNextId(call.nextId) ? FROND_GPU_OK : FROND_GPU_BAD_HANDLE)
                                            : egl.dispatch(call.header, call.input, call.output, call.expected);
            lock.lock();
            call.result = result;
            call.done = true;
            request = nullptr;
            changed.notify_all();
        }
    }

    std::mutex mutex;
    std::condition_variable changed;
    Request* request = nullptr;
    bool stop = false;
    std::thread worker;
};
}  // namespace

std::unique_ptr<Renderer> createHostRenderer(PresentFrame present, void* context) {
    return std::make_unique<HostRenderer>(present, context);
}

}  // namespace maemo_gpu
