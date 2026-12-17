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
    enum Type : uint8_t { surface, clear, draw, texImage, texSubImage, texParams, texDelete, copyTexImage } type;
    uint32_t a = 0, b = 0, c = 0, d = 0;  // per type, below
    uint32_t state = 0;  // the Block and Raster index for clear and draw
    // surface: a key, b width, c height. clear: a GL mask, colour in f[0-3], depth f[4], stencil b.
    // draw: a mode, b first vertex, c count. texImage: a key, b level, c width, d height, pixels in data (RGBA8).
    // texSubImage: as texImage plus x, y in e[0-1]. texParams: a key, b min, c mag, d wrap s, e[0] wrap t,
    // e[1] the highest level. texDelete: a key. copyTexImage: a key, b level, x y w h in e[0-3].
    float f[5] = {};
    int32_t e[4] = {};
    std::vector<uint8_t> data;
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

class Renderer {
   public:
    // Null with why in error when there is no usable host GLES 3.
    static std::unique_ptr<Renderer> Create(std::string &error);
    virtual ~Renderer() = default;
    // Draws the frame's commands (and empties it). When readSurface is non-zero, then reads that surface back as
    // RGBA8 rows top first into pixels (width x height as its surface command gave), and clears its depth and
    // stencil for the next frame. Waits for both.
    virtual void Run(Frame &frame, uint32_t readSurface, std::vector<uint32_t> *pixels) = 0;
    virtual void DropSurface(uint32_t key) = 0;
    virtual const std::string &Name() const = 0;
    // Host time so far: whole Run calls, and the readbacks in them (waiting for the GPU to finish included).
    struct Times {
        uint64_t runNs = 0, readNs = 0, runs = 0, reads = 0;
    };
    virtual Times Spent() const = 0;
};

}  // namespace gleshle

#endif
