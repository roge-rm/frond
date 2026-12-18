#ifndef FROND_GLES_HLE_GL_H
#define FROND_GLES_HLE_GL_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// The host side of the GLES HLE (gles_hle.h): a GLES 3 context on a thread of its own that draws the frames the
// guest's GL ES 1.0 calls describe. The emulation thread records a frame (vertices already in floats, one state
// block per state change, commands in order) and hands it over at eglSwapBuffers, glFinish or glReadPixels.

namespace gleshle {

// One vertex as the shaders take it: position, colour, two texture coordinate sets, normal.
struct Vertex {
    float pos[4];
    float color[4];
    float tex[2][4];
    float normal[4];
};

// The fixed-function state one draw needs, as the shaders' uniform block reads it (vec4 rows, see kBlock*).
constexpr unsigned kBlockRows = 88;
struct Block {
    float row[kBlockRows][4];
};
// Rows of Block.
enum : unsigned {
    kRowModelview = 0,
    kRowProjection = 4,
    kRowTexMatrix = 8,  // 4 rows a unit, 2 units
    kRowNormalMatrix = 16,  // 3 rows
    kRowMatAmbient = 19,
    kRowMatDiffuse,
    kRowMatSpecular,
    kRowMatEmission,
    kRowMisc,  // shininess, alpha ref, point size, fog density
    kRowModelAmbient,
    kRowFogColor,
    kRowFog,  // start, end, mode (0 linear 1 exp 2 exp2), alpha func (0-7)
    kRowEnvColor,  // 2 rows
    kRowFlags = 29,  // flags, env mode 0, env mode 1, unused
    kRowTexFormat,  // unit 0 has rgb, has alpha, unit 1 has rgb, has alpha
    kRowLights = 31,  // 7 rows a light, 8 lights
};
enum : unsigned {
    kFlagLighting = 1,
    kFlagColorMaterial = 2,
    kFlagNormalize = 4,
    kFlagFog = 8,
    kFlagAlphaTest = 16,
    kFlagTex0 = 32,
    kFlagTex1 = 64,
    kFlagLight0 = 256,  // 8 bits, one a light
};

// Host pipeline state for a draw or a clear, beside the uniform block.
struct Raster {
    int32_t viewport[4];
    int32_t scissor[4];
    float depthRange[2];
    float polygonOffset[2];
    float lineWidth;
    uint32_t blendSrc, blendDst, depthFunc, cullFace, frontFace;
    uint32_t stencilFunc, stencilRef, stencilMask, stencilFail, stencilZfail, stencilZpass, stencilWriteMask;
    uint32_t texture[2];  // host texture keys, 0 for none
    uint8_t blend, depthTest, depthMask, cull, scissorTest, stencilTest, polygonOffsetFill, flat;
    uint8_t colorMask[4];
};

struct Command {
    enum Type : uint8_t {
        surface, clear, draw, texImage, texSubImage, texParams, texDelete, copyTexImage, copyTexSubImage, readPixels,
        readTexture, surfaceImage
    } type;
    uint32_t a = 0, b = 0, c = 0, d = 0;  // per type, below
    uint32_t state = 0;  // the Block and Raster index for clear and draw
    // surface: a key, b width, c height. clear: a GL mask, colour in f[0-3], depth f[4], stencil b.
    // draw: a mode, b first vertex, c count. texImage: a key, b level, c width, d height, pixels in data (RGBA8).
    // texSubImage: as texImage plus x, y in e[0-1]. texParams: a key, b min, c mag, d wrap s, e[0] wrap t,
    // e[1] the highest level. texDelete: a key. copyTexImage: a key, b level, x y w h in e[0-3]. copyTexSubImage: as
    // copyTexImage plus the offset in the texture in c, d. readPixels: x y w h in e[0-3], RGBA8 rows bottom first
    // into out. readTexture: a key, b level, c width, d height, RGBA8 rows bottom first into out. surfaceImage: as
    // surface, its colour from data (RGBA8 rows bottom first), depth and stencil cleared.
    float f[5] = {};
    int32_t e[4] = {};
    std::vector<uint8_t> data;
    std::shared_ptr<std::vector<uint8_t>> out;
};

struct Frame {
    std::vector<Vertex> vertices;
    std::vector<Block> blocks;
    std::vector<Raster> rasters;
    std::vector<Command> commands;
    void clear() {
        vertices.clear();
        blocks.clear();
        rasters.clear();
        commands.clear();
    }
};

// A surface read back for the guest: RGB565, turned by rotation (0, 90, 180 or 270) from the GL image (width x
// height, rows top first) into bufferHeight rows of pitch pixels, bufferWidth of them used.
struct Readback {
    uint32_t width = 0, height = 0, rotation = 0, bufferWidth = 0, bufferHeight = 0, pitch = 0;
    std::vector<uint16_t> packed;  // empty when the surface wasn't the size given
};

class Renderer {
   public:
    // Null with why in error when there is no usable host GLES 3.
    static std::unique_ptr<Renderer> Create(std::string &error);
    virtual ~Renderer() = default;
    // Queues the frame's commands for the renderer's thread and empties frame; returns its ticket for Wait. When
    // readSurface is non-zero, that surface is read back into out (when given) after the frame and its depth and
    // stencil are cleared for the next one. out stays the caller's until Wait(ticket) returns.
    virtual uint64_t Run(Frame &frame, uint32_t readSurface, std::shared_ptr<Readback> out) = 0;
    // Waits until the frame with ticket (and every one before it) is done.
    virtual void Wait(uint64_t ticket) = 0;
    virtual void DropSurface(uint32_t key) = 0;
    virtual const std::string &Name() const = 0;
    // Host time so far. On the emulation thread: Run calls (waiting for room in the queue included) and Wait
    // calls. On the renderer's thread: drawing and the readbacks (waiting for the GPU to finish included).
    struct Times {
        uint64_t runNs = 0, waitNs = 0, drawNs = 0, readNs = 0, runs = 0, waits = 0, reads = 0;
    };
    virtual Times Spent() = 0;
};

}  // namespace gleshle

#endif
