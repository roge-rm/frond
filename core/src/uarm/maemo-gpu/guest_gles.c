#include <GLES2/gl2.h>
#include <stdint.h>
#include <string.h>

#include "guest_client.h"

static __thread GLenum error;
static uint32_t gpu_word_float(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

#define GPU_WORD(value) _Generic((value), float: gpu_word_float, default: gpu_word_int)(value)
static uint32_t gpu_word_int(uint32_t value) { return value; }

#define GPU_WORDS_0()
#define GPU_WORDS_1(a) , GPU_WORD(a)
#define GPU_WORDS_2(a, b) , GPU_WORD(a), GPU_WORD(b)
#define GPU_WORDS_3(a, b, c) GPU_WORDS_2(a, b), GPU_WORD(c)
#define GPU_WORDS_4(a, b, c, d) GPU_WORDS_3(a, b, c), GPU_WORD(d)
#define GPU_WORDS_5(a, b, c, d, e) GPU_WORDS_4(a, b, c, d), GPU_WORD(e)
#define GPU_WORDS_PICK(_0, _1, _2, _3, _4, _5, name, ...) name
#define GPU_WORDS(...) GPU_WORDS_PICK(_, ##__VA_ARGS__, GPU_WORDS_5, GPU_WORDS_4, GPU_WORDS_3, GPU_WORDS_2, GPU_WORDS_1, GPU_WORDS_0)(__VA_ARGS__)
#define GPU_ARRAY(arguments) const uint32_t words[] = {0 GPU_WORDS arguments}

static uint32_t call(uint32_t opcode, const void* input, uint32_t input_bytes,
                     void* output, uint32_t output_bytes) {
    const uint32_t status = frond_gpu_call(opcode, input, input_bytes, output, output_bytes);
    if (status != FROND_GPU_OK && !error)
        error = status == FROND_GPU_BAD_SIZE ? GL_INVALID_VALUE : GL_INVALID_OPERATION;
    return status;
}

#define GPU_VOID(name, prototype, arguments, ...)                                      \
    GL_APICALL void GL_APIENTRY name prototype {                                         \
        GPU_ARRAY(arguments);                                                            \
        call(FROND_GPU_##name, words + 1, sizeof(words) - 4, NULL, 0);                     \
    }
#define GPU_VALUE(type, fallback, name, prototype, arguments, ...)                       \
    GL_APICALL type GL_APIENTRY name prototype {                                          \
        if (FROND_GPU_##name == FROND_GPU_glGetError && error) {                           \
            const GLenum saved = error;                                                  \
            error = GL_NO_ERROR;                                                         \
            return (type)saved;                                                          \
        }                                                                                \
        GPU_ARRAY(arguments);                                                            \
        uint32_t result;                                                                 \
        if (call(FROND_GPU_##name, words + 1, sizeof(words) - 4, &result, 4) != FROND_GPU_OK) \
            return fallback;                                                             \
        return (type)result;                                                             \
    }
#include "scalar.inc"
#undef GPU_VALUE
#undef GPU_VOID

#include <stdlib.h>

#include "values.h"

static void fail(GLenum value) { if (!error) error = value; }

static void send_text(unsigned op, const uint32_t* args, unsigned words, const char* text, size_t length,
                      void* output, unsigned output_bytes) {
    if (!text || length > 65535) { fail(GL_INVALID_VALUE); return; }
    const unsigned offset = words * sizeof(uint32_t);
    uint8_t* payload = malloc(offset + length + 1);
    if (!payload) { fail(GL_OUT_OF_MEMORY); return; }
    memcpy(payload, args, offset);
    memcpy(payload + offset, text, length);
    payload[offset + length] = 0;
    call(op, payload, offset + length + 1, output, output_bytes);
    free(payload);
}

void glBindAttribLocation(GLuint program, GLuint index, const GLchar* name) {
    const uint32_t args[] = {program, index};
    send_text(FROND_GPU_GL_BIND_ATTRIB_LOCATION, args, 2, name, name ? strnlen(name, 65536) : 0, NULL, 0);
}

GLint glGetUniformLocation(GLuint program, const GLchar* name) {
    const uint32_t args[] = {program};
    GLint location = -1;
    send_text(FROND_GPU_GL_GET_UNIFORM_LOCATION, args, 1, name, name ? strnlen(name, 65536) : 0, &location, 4);
    return location;
}

void glShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    size_t total = 0;
    if (count < 0 || count > 256 || (count && !strings)) { fail(GL_INVALID_VALUE); return; }
    char* joined = malloc(65536);
    if (!joined) { fail(GL_OUT_OF_MEMORY); return; }
    for (GLsizei i = 0; i < count; ++i) {
        if (!strings[i]) { free(joined); fail(GL_INVALID_VALUE); return; }
        const size_t length = lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strnlen(strings[i], 65536);
        if (length > 65535 - total) { free(joined); fail(GL_INVALID_VALUE); return; }
        memcpy(joined + total, strings[i], length);
        total += length;
    }
    const uint32_t args[] = {shader};
    send_text(FROND_GPU_GL_SHADER_SOURCE, args, 1, joined, total, NULL, 0);
    free(joined);
}

const GLubyte* glGetString(GLenum name) {
    static __thread GLubyte values[5][512];
    unsigned index;
    switch (name) {
        case GL_VENDOR: index = 0; break;
        case GL_RENDERER: index = 1; break;
        case GL_VERSION: index = 2; break;
        case GL_SHADING_LANGUAGE_VERSION: index = 3; break;
        case GL_EXTENSIONS: index = 4; break;
        default: fail(GL_INVALID_ENUM); return NULL;
    }
    return call(FROND_GPU_GL_GET_STRING, &name, 4, values[index], sizeof(values[index])) == FROND_GPU_OK ?
        values[index] : NULL;
}

static void get_values(unsigned op, GLenum key, void* value) {
    const unsigned count = frond_gpu_gl_values(key);
    if (!count) { fail(GL_INVALID_ENUM); return; }
    uint32_t words[4];
    if (call(op, &key, 4, words, sizeof(words)) == FROND_GPU_OK) memcpy(value, words, count * 4);
}

void glGetIntegerv(GLenum key, GLint* value) { get_values(FROND_GPU_GL_GET_INT, key, value); }
void glGetFloatv(GLenum key, GLfloat* value) { get_values(FROND_GPU_GL_GET_FLOAT, key, value); }

void glGetProgramiv(GLuint program, GLenum key, GLint* value) {
    const uint32_t args[] = {program, key};
    call(FROND_GPU_GL_GET_PROGRAM, args, sizeof(args), value, 4);
}

void glGetShaderiv(GLuint shader, GLenum key, GLint* value) {
    const uint32_t args[] = {shader, key};
    call(FROND_GPU_GL_GET_SHADER, args, sizeof(args), value, 4);
}

void glGetTexParameteriv(GLenum target, GLenum key, GLint* value) {
    const uint32_t args[] = {target, key};
    call(FROND_GPU_GL_GET_TEX_PARAM, args, sizeof(args), value, 4);
}

static void get_log(unsigned op, GLuint object, GLsizei size, GLsizei* length, GLchar* text) {
    if (size < 0 || size > 65536 || (size && !text)) { fail(GL_INVALID_VALUE); return; }
    uint8_t* reply = malloc((size_t)size + 4);
    if (!reply) { fail(GL_OUT_OF_MEMORY); return; }
    if (call(op, &object, 4, reply, size + 4) == FROND_GPU_OK) {
        if (length) memcpy(length, reply, 4);
        if (size) memcpy(text, reply + 4, size);
    }
    free(reply);
}

void glGetShaderInfoLog(GLuint object, GLsizei size, GLsizei* length, GLchar* text) {
    get_log(FROND_GPU_GL_LOG_SHADER, object, size, length, text);
}
void glGetProgramInfoLog(GLuint object, GLsizei size, GLsizei* length, GLchar* text) {
    get_log(FROND_GPU_GL_LOG_PROGRAM, object, size, length, text);
}

static void gen_objects(uint32_t kind, GLsizei count, GLuint* objects) {
    if (count < 0 || count > 64 || (count && !objects)) { fail(GL_INVALID_VALUE); return; }
    const uint32_t args[] = {kind, count};
    call(FROND_GPU_GL_GEN_OBJECTS, args, sizeof(args), objects, count * sizeof(*objects));
}

static void delete_objects(uint32_t kind, GLsizei count, const GLuint* objects) {
    if (count < 0 || count > 64 || (count && !objects)) { fail(GL_INVALID_VALUE); return; }
    uint32_t args[66] = {kind, count};
    if (count) memcpy(args + 2, objects, count * sizeof(*objects));
    call(FROND_GPU_GL_DELETE_OBJECTS, args, (count + 2) * sizeof(uint32_t), NULL, 0);
}

void glGenTextures(GLsizei n, GLuint* objects) { gen_objects(FROND_GPU_TEXTURE, n, objects); }
void glGenFramebuffers(GLsizei n, GLuint* objects) { gen_objects(FROND_GPU_FRAMEBUFFER, n, objects); }
void glGenRenderbuffers(GLsizei n, GLuint* objects) { gen_objects(FROND_GPU_RENDERBUFFER, n, objects); }
void glDeleteTextures(GLsizei n, const GLuint* objects) { delete_objects(FROND_GPU_TEXTURE, n, objects); }
void glDeleteFramebuffers(GLsizei n, const GLuint* objects) { delete_objects(FROND_GPU_FRAMEBUFFER, n, objects); }
void glDeleteRenderbuffers(GLsizei n, const GLuint* objects) { delete_objects(FROND_GPU_RENDERBUFFER, n, objects); }

void glRenderbufferStorage(GLenum target, GLenum format, GLsizei width, GLsizei height) {
    const uint32_t args[] = {target, format, width, height};
    call(FROND_GPU_GL_RENDERBUFFER_STORAGE, args, sizeof(args), NULL, 0);
}

static void upload(uint32_t op, const uint32_t* args, unsigned width, unsigned height, const void* pixels) {
    GLint alignment[4];
    const uint32_t key = GL_UNPACK_ALIGNMENT;
    if (call(FROND_GPU_GL_GET_INT, &key, 4, alignment, sizeof(alignment)) != FROND_GPU_OK) return;
    const unsigned bytes = frond_gpu_image_bytes(width, height, args[6], args[7], alignment[0]);
    if (bytes == UINT_MAX) { fail(GL_INVALID_VALUE); return; }
    const unsigned length = pixels ? bytes : 0, prefix = 8 * sizeof(uint32_t);
    uint8_t* data = malloc(prefix + length);
    if (!data) { fail(GL_OUT_OF_MEMORY); return; }
    memcpy(data, args, prefix);
    if (length) memcpy(data + prefix, pixels, length);
    call(op, data, prefix + length, NULL, 0);
    free(data);
}

void glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height,
                  GLint border, GLenum format, GLenum type, const void* pixels) {
    const uint32_t args[] = {target, level, internal, width, height, border, format, type};
    upload(FROND_GPU_GL_TEX_IMAGE, args, width, height, pixels);
}
void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height,
                     GLenum format, GLenum type, const void* pixels) {
    const uint32_t args[] = {target, level, x, y, width, height, format, type};
    upload(FROND_GPU_GL_TEX_SUBIMAGE, args, width, height, pixels);
}

void glCompressedTexImage2D(GLenum target, GLint level, GLenum format, GLsizei width, GLsizei height,
                            GLint border, GLsizei bytes, const void* data) {
    (void)target; (void)level; (void)format; (void)width; (void)height; (void)border; (void)bytes; (void)data;
    fail(GL_INVALID_ENUM);
}

void glUniformMatrix4fv(GLint loc, GLsizei count, GLboolean transpose, const GLfloat* values) {
    if (count < 0 || count > 256 || (count && !values)) { fail(GL_INVALID_VALUE); return; }
    uint32_t args[3 + 16 * 256] = {loc, count, transpose};
    if (count) memcpy(args + 3, values, count * 16 * sizeof(*values));
    call(FROND_GPU_GL_UNIFORM_MATRIX4, args, (3 + count * 16) * 4, NULL, 0);
}

void glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* pixels) {
    GLint alignment[4];
    const uint32_t key = GL_PACK_ALIGNMENT;
    if (call(FROND_GPU_GL_GET_INT, &key, 4, alignment, sizeof(alignment)) != FROND_GPU_OK) return;
    const unsigned bytes = frond_gpu_image_bytes(width, height, format, type, alignment[0]);
    if (bytes == UINT_MAX || (bytes && !pixels)) { fail(GL_INVALID_VALUE); return; }
    const uint32_t args[] = {x, y, width, height, format, type};
    call(FROND_GPU_GL_READ_PIXELS, args, sizeof(args), pixels, bytes);
}

static struct FrondGpuAttrib* array_at(GLuint index) {
    struct FrondGpuAttrib* arrays = frond_gpu_vertex_arrays();
    if (!arrays) { fail(GL_INVALID_OPERATION); return NULL; }
    if (index >= FROND_GPU_MAX_ATTRIBUTES) { fail(GL_INVALID_VALUE); return NULL; }
    return arrays + index;
}

void glEnableVertexAttribArray(GLuint index) {
    struct FrondGpuAttrib* attribute = array_at(index);
    if (attribute) attribute->enabled = 1;
}

void glDisableVertexAttribArray(GLuint index) {
    struct FrondGpuAttrib* attribute = array_at(index);
    if (attribute) attribute->enabled = 0;
}

void glVertexAttribPointer(GLuint index, GLint count, GLenum type, GLboolean normal,
                           GLsizei stride, const void* pointer) {
    struct FrondGpuAttrib* attribute = array_at(index);
    if (!attribute) return;
    if (count < 1 || count > 4 || stride < 0) { fail(GL_INVALID_VALUE); return; }
    if (!frond_gpu_attrib_type_bytes(type)) { fail(GL_INVALID_ENUM); return; }
    *attribute = (struct FrondGpuAttrib){attribute->enabled, count, type, !!normal, stride, pointer};
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    struct FrondGpuAttrib* arrays = frond_gpu_vertex_arrays();
    if (!arrays) { fail(GL_INVALID_OPERATION); return; }
    if (first < 0 || count < 0 || count > 65536) { fail(GL_INVALID_VALUE); return; }
    struct FrondGpuVertexArray metadata[FROND_GPU_MAX_ATTRIBUTES];
    uint32_t strides[FROND_GPU_MAX_ATTRIBUTES], lengths[FROND_GPU_MAX_ATTRIBUTES];
    unsigned enabled = 0, payload_bytes = 0;
    for (unsigned i = 0; i < FROND_GPU_MAX_ATTRIBUTES; ++i) {
        const struct FrondGpuAttrib* attr = arrays + i;
        if (!attr->enabled) continue;
        const unsigned length = attr->components * frond_gpu_attrib_type_bytes(attr->type);
        const unsigned stride = attr->stride ? attr->stride : length;
        if (!length || (count && !attr->data) || (uint64_t)(first + (uint64_t)count) * stride > UINTPTR_MAX) {
            fail(GL_INVALID_OPERATION);
            return;
        }
        metadata[enabled] = (struct FrondGpuVertexArray){i, attr->components, attr->type, attr->normalized, payload_bytes};
        strides[enabled] = stride;
        lengths[enabled] = length;
        payload_bytes += count * length;
        ++enabled;
    }
    const uint32_t header[] = {mode, count, enabled};
    const unsigned prefix = sizeof(header) + enabled * sizeof(metadata[0]);
    if (payload_bytes > FROND_GPU_BUFFER_BYTES - sizeof(struct FrondGpuCommand) - prefix) {
        fail(GL_OUT_OF_MEMORY);
        return;
    }
    uint8_t* packet = malloc(prefix + payload_bytes);
    if (!packet) { fail(GL_OUT_OF_MEMORY); return; }
    memcpy(packet, header, sizeof(header));
    for (unsigned i = 0; i < enabled; ++i) {
        metadata[i].offset += prefix;
        const uint8_t* data = arrays[metadata[i].index].data;
        uint8_t* dest = packet + metadata[i].offset;
        for (GLsizei n = 0; n < count; ++n)
            memcpy(dest + n * lengths[i], data + (size_t)(first + n) * strides[i], lengths[i]);
    }
    memcpy(packet + sizeof(header), metadata, prefix - sizeof(header));
    call(FROND_GPU_GL_DRAW_ARRAYS, packet, prefix + payload_bytes, NULL, 0);
    free(packet);
}
