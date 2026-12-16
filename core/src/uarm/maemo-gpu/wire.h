#ifndef FROND_MAEMO_GPU_WIRE_H
#define FROND_MAEMO_GPU_WIRE_H

#include <stdint.h>

#define FROND_GPU_BUFFER_ADDRESS UINT32_C(0x51000000)
#define FROND_GPU_CONTROL_ADDRESS UINT32_C(0x52000000)
#define FROND_GPU_SIGNATURE UINT32_C(0x47505246)
#define FROND_GPU_VERSION 1u
/* Room for a 1024 by 1024 RGBA image and the command header. */
#define FROND_GPU_BUFFER_BYTES (0x400000u + 0x1000u)

enum FrondGpuRegister {
    FROND_GPU_ID = 0,
    FROND_GPU_ABI = 4,
    FROND_GPU_SUBMIT = 8,
    FROND_GPU_RESULT = 12,
};

enum FrondGpuStatus {
    FROND_GPU_OK,
    FROND_GPU_BAD_COMMAND,
    FROND_GPU_BAD_SIZE,
    FROND_GPU_BAD_HANDLE,
    FROND_GPU_UNSUPPORTED,
    FROND_GPU_UNAVAILABLE,
    FROND_GPU_DRIVER_ERROR,
    FROND_GPU_LIMIT,
};

enum FrondGpuOpcode {
    FROND_GPU_OPEN = 1,
    FROND_GPU_CLOSE,
    FROND_GPU_CREATE_CONTEXT,
    FROND_GPU_DESTROY_CONTEXT,
    FROND_GPU_CREATE_SURFACE,
    FROND_GPU_DESTROY_SURFACE,
    FROND_GPU_MAKE_CURRENT,
    FROND_GPU_PRESENT,
    FROND_GPU_RESET,
    FROND_GPU_GL_FIRST = 255,
#define GPU_VOID(name, ...) FROND_GPU_##name,
#define GPU_VALUE(type, fallback, name, ...) FROND_GPU_##name,
#include "scalar.inc"
#undef GPU_VOID
#undef GPU_VALUE
    FROND_GPU_GL_SHADER_SOURCE,
    FROND_GPU_GL_BIND_ATTRIB_LOCATION,
    FROND_GPU_GL_GET_UNIFORM_LOCATION,
    FROND_GPU_GL_GET_STRING,
    FROND_GPU_GL_GET_INT,
    FROND_GPU_GL_GET_FLOAT,
    FROND_GPU_GL_GET_PROGRAM,
    FROND_GPU_GL_GET_SHADER,
    FROND_GPU_GL_LOG_PROGRAM,
    FROND_GPU_GL_LOG_SHADER,
    FROND_GPU_GL_GEN_OBJECTS,
    FROND_GPU_GL_DELETE_OBJECTS,
    FROND_GPU_GL_TEX_IMAGE,
    FROND_GPU_GL_TEX_SUBIMAGE,
    FROND_GPU_GL_UNIFORM_MATRIX4,
    FROND_GPU_GL_DRAW_ARRAYS,
    FROND_GPU_GL_READ_PIXELS,
    FROND_GPU_GL_GET_TEX_PARAM,
    FROND_GPU_GL_RENDERBUFFER_STORAGE,
};

enum FrondGpuObject {
    FROND_GPU_TEXTURE,
    FROND_GPU_FRAMEBUFFER,
    FROND_GPU_RENDERBUFFER,
};

struct FrondGpuVertexArray {
    uint32_t index, components, type, normalized, offset;
};

/* All fields and scalar payload entries use little-endian 32-bit words.
 * Input follows the header. A successful reply overwrites it from byte zero. */
struct FrondGpuCommand {
    uint32_t opcode;
    uint32_t client;
    uint32_t inputBytes;
    uint32_t outputBytes;
};

#endif
