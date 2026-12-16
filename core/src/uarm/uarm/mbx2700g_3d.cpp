#include "mbx2700g_3d.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <optional>

#include "mbx2700g_pvrtc.h"

#include "mbx2700g_gpu.h"

// Round each product before adding, matching the shader's precise expressions on every CPU.
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

namespace {
constexpr uint32_t parameterDone = 1u << 6;
constexpr uint32_t contextDone = 1u << 8;
constexpr uint32_t listDone = 1u << 4;
constexpr uint32_t rasterDone = 1u << 2;

constexpr unsigned renderContext = 0x46ec, renderKick = 0x4680;
constexpr unsigned parameterCommand = 0x46d8;
constexpr unsigned selectedContext = 0x4810, initContext = 0x481c;
constexpr unsigned loadRegions = 0x4818, initContextAndRegions = 0x4814;
constexpr unsigned fogColourRegister = 0x463c;
constexpr unsigned targetFormat = 0x4650, targetWidth = 0x4654, targetHeight = 0x4658;
constexpr unsigned targetBase = 0x465c, targetStride = 0x4660;

constexpr uint32_t rgb565 = 1, rgb565WithOption = 9;
constexpr uint32_t floatTriangles = 0x70000000;
constexpr uint32_t d3dmFloatTriangles = 0x741a0000;
constexpr uint32_t d3dmFixedTriangles = 0x74060000;
constexpr uint32_t d3dmFixedFan = 0x54060000;
constexpr uint32_t d3dmFixedTexturedStrip = 0x44120000;
constexpr uint32_t fixedTriangles = 0x70020000;
constexpr uint32_t fixedTwoStageTriangles = 0x70030200;
constexpr uint32_t fixedFan = 0x50020000;
constexpr uint32_t fixedStrip = 0x40020000;
constexpr uint32_t floatStrip = 0x40000000;
constexpr uint32_t d3dmFixedStrip = 0x40100000;
constexpr uint32_t enableClip = 0x22207f80;
constexpr uint32_t disableClip = 0x22206f80;
constexpr uint32_t endList = 0xf0000000;
constexpr uint32_t replaceSecondRgb = 0xd6086e10, modulateSecondRgb = 0x8e086e10;
constexpr std::array<unsigned, 7> stateLengths{1, 1, 3, 3, 1, 1, 1};

bool IsState(uint32_t word) { return (word & 0xffffff80) == 0x10000000; }

unsigned StateWords(uint32_t word) {
    unsigned words = 0;
    for (unsigned bit = 0; bit < stateLengths.size(); ++bit) {
        if (word & (1u << bit)) words += stateLengths[bit];
    }
    return words;
}

unsigned TextureOffset(uint32_t state) { return unsigned(bool(state & 1)) + unsigned(bool(state & 2)); }

bool Textured(uint32_t word, const uint32_t* payload, bool previous) {
    if (!(word & 4)) return previous;
    const auto* texture = payload + TextureOffset(word);
    return texture[0] || texture[1];
}

bool ClipGeometry(uint32_t isp) { return isp == enableClip || isp == disableClip; }

constexpr unsigned clipVertexWords = 3;

unsigned GlesClipWords(uint32_t word, uint32_t isp) {
    if (word != floatStrip) return 0;
    if (isp == enableClip) return 4 * clipVertexWords;
    return isp == disableClip ? 3 * clipVertexWords : 0;
}

bool TriangleStrip(uint32_t word) {
    return word == floatStrip || word == fixedStrip ||
           word == d3dmFixedStrip || word == d3dmFixedTexturedStrip;
}

bool TriangleFan(uint32_t word) { return word == fixedFan || word == d3dmFixedFan; }

bool FloatVertices(uint32_t word) {
    return word == floatTriangles || word == d3dmFloatTriangles || word == floatStrip;
}

bool TextureEnabled(uint32_t isp) { return (isp & 0x000f0000) != 0; }

bool FogEnabled(uint32_t isp) { return (isp & 0x03800000) == 0x01800000; }

bool TwoTextureStages(uint32_t isp) {
    const uint32_t mode = isp & 0x000f0000;
    return mode == 0x00050000 || mode == 0x00090000;
}

unsigned VertexWords(uint32_t word, bool textured, uint32_t isp) {
    textured &= TextureEnabled(isp);
    const unsigned attributes = 5 + unsigned(FogEnabled(isp)) +
                                (textured ? (TwoTextureStages(isp) ? 4 : 2) : 0);
    switch (word) {
        case floatTriangles: case d3dmFloatTriangles: return 5;
        case d3dmFixedStrip: return ClipGeometry(isp) ? clipVertexWords : attributes;
        case floatStrip: case fixedTriangles: case fixedTwoStageTriangles: case fixedFan: case fixedStrip:
        case d3dmFixedTriangles: case d3dmFixedFan: case d3dmFixedTexturedStrip: return attributes;
        default: return 0;
    }
}

struct Vertex {
    float x{}, y{}, z{}, reciprocalW{}, u{}, v{};
    uint32_t colour{};
    float u2{}, v2{};
    uint32_t secondary{};
};

float Fixed(uint32_t word) { return static_cast<int32_t>(word) / 65536.0f; }

Vertex ReadVertex(const uint32_t* words, unsigned count, bool fixed, uint32_t isp) {
    const auto coordinate = [fixed](uint32_t word) {
        if (fixed) return Fixed(word);
        float value;
        std::memcpy(&value, &word, sizeof(value));
        return value;
    };
    Vertex vertex{coordinate(words[0]), coordinate(words[1]), coordinate(words[2]), coordinate(words[3]),
                  0, 0, words[4]};
    unsigned uv = 5;
    if (FogEnabled(isp) && count > uv) vertex.secondary = words[uv++];
    if (count >= uv + 2) {
        vertex.u = coordinate(words[uv]);
        vertex.v = coordinate(words[uv + 1]);
    }
    if (count >= uv + 4) {
        vertex.u2 = coordinate(words[uv + 2]);
        vertex.v2 = coordinate(words[uv + 3]);
    }
    return vertex;
}

struct Texture {
    uint32_t descriptor, address;
    unsigned width, height;
    std::vector<uint8_t> rgba;
    uint32_t offset{};

    std::array<float, 4> Sample(float u, float v) const {
        const bool clampU = descriptor & 0x80000000, clampV = descriptor & 0x20000000;
        const bool linear = address & 0x80000000;
        const auto coordinate = [](float fraction, unsigned size, bool clamp) {
            const float value = clamp ? std::clamp(fraction, 0.0f, 1.0f) : fraction - std::floor(fraction);
            return value * static_cast<float>(size);
        };
        const auto index = [](int texel, unsigned size, bool clamp) {
            return clamp ? unsigned(std::clamp(texel, 0, int(size) - 1)) : unsigned(texel) & (size - 1);
        };
        const auto pixel = [&](int x, int y) {
            return rgba.data() + 4 * (size_t(index(y, height, clampV)) * width + index(x, width, clampU));
        };

        const float x = coordinate(u, width, clampU) - (linear ? 0.5f : 0.0f);
        const float y = coordinate(v, height, clampV) - (linear ? 0.5f : 0.0f);
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        const auto* p = pixel(x0, y0);
        if (!linear) return {float(p[0]), float(p[1]), float(p[2]), float(p[3])};
        const auto* q = pixel(x0 + 1, y0);
        const auto* r = pixel(x0, y0 + 1);
        const auto* s = pixel(x0 + 1, y0 + 1);
        const float dx = x - x0, dy = y - y0;
        std::array<float, 4> result;
        for (unsigned c = 0; c < result.size(); ++c)
            result[c] = (p[c] * (1 - dx) + q[c] * dx) * (1 - dy) +
                        (r[c] * (1 - dx) + s[c] * dx) * dy;
        return result;
    }
};

unsigned MortonTexel(unsigned x, unsigned y, unsigned width, unsigned height) {
    const unsigned side = std::min(width, height);
    unsigned index = (width >= height ? x / side : y / side) * side * side;
    for (unsigned bit = 1, shift = 0; bit < side; bit <<= 1, ++shift)
        index |= ((y & bit) << shift) | ((x & bit) << (shift + 1));
    return index;
}

unsigned TextureBytes(uint32_t format) {
    switch (format) {
        case 0x00000: case 0x04000: case 0x08000: case 0x10000: return 2;
        case 0x14000: return 1;
        case 0x18000: return 4;
        default: return 0;
    }
}

void UnpackTexel(uint32_t format, const uint8_t* packed, uint8_t* rgba) {
    const uint16_t word = format == 0x14000 ? packed[0] : uint16_t(packed[0]) | (uint16_t(packed[1]) << 8);
    const auto scale5 = [](unsigned value) { return (value << 3) | (value >> 2); };
    rgba[3] = 255;
    switch (format) {
        case 0x00000:
            rgba[0] = scale5((word >> 10) & 31);
            rgba[1] = scale5((word >> 5) & 31);
            rgba[2] = scale5(word & 31);
            rgba[3] = word & 0x8000 ? 255 : 0;
            break;
        case 0x04000:
            rgba[0] = scale5(word >> 11);
            rgba[1] = (((word >> 5) & 63) << 2) | ((word >> 9) & 3);
            rgba[2] = scale5(word & 31);
            break;
        case 0x08000:
            rgba[0] = ((word >> 8) & 15) * 17;
            rgba[1] = ((word >> 4) & 15) * 17;
            rgba[2] = (word & 15) * 17;
            rgba[3] = (word >> 12) * 17;
            break;
        case 0x10000:
            rgba[0] = rgba[1] = rgba[2] = packed[0];
            rgba[3] = packed[1];
            break;
        case 0x14000:
            rgba[0] = rgba[1] = rgba[2] = rgba[3] = packed[0];
            break;
        case 0x18000:
            rgba[0] = packed[2];
            rgba[1] = packed[1];
            rgba[2] = packed[0];
            rgba[3] = packed[3];
            break;
    }
}

const Texture* FindTexture(std::deque<Texture>& textures, size_t& pixels, const uint32_t* state,
                           uint8_t* memory, size_t size, Mbx2700gGpu* gpu,
                           size_t targetStart = 0, size_t targetEnd = 0) {
    const uint32_t descriptor = state[0], address = state[1];
    for (const auto& texture : textures) {
        if (texture.descriptor == descriptor && texture.address == address) return &texture;
    }
    const auto format = descriptor & 0x3c000;
    const bool compressed = format == 0x38000 || format == 0x20000;
    const unsigned pixelBytes = TextureBytes(format);
    if (!compressed && !pixelBytes) return nullptr;
    const unsigned xShift = (descriptor >> 24) & 15, yShift = (descriptor >> 20) & 15;
    if (xShift > 8 || yShift > 8) return nullptr;
    const unsigned width = 8u << xShift, height = 8u << yShift;
    const bool twoBit = format == 0x20000;
    const size_t dataBytes = compressed ? size_t(std::max(width, twoBit ? 16u : 8u)) * height / (twoBit ? 4 : 2)
                                        : size_t(width) * height * pixelBytes;
    const size_t base = (address & 0x3ffff) << 7;
    // The GPU snapshots all textures before the first pixel. Keep feedback draws on the CPU.
    if (targetEnd && base < targetEnd && base + dataBytes > targetStart) return nullptr;
    const size_t pixelLimit = targetEnd ? 256u << 10 : 16u << 20;
    if (base >= size || dataBytes > size - base || size_t(width) * height > pixelLimit - pixels)
        return nullptr;
    if (gpu) gpu->Read(base, base + dataBytes);

    Texture texture{descriptor, address, width, height, std::vector<uint8_t>(size_t(width) * height * 4)};
    if (compressed) {
        // The SDK decoder reads the stream as aligned uint32_t words.
        std::vector<uint32_t> words(dataBytes / sizeof(uint32_t));
        std::memcpy(words.data(), memory + base, dataBytes);
        pvr::PVRTDecompressPVRTC(words.data(), twoBit, width, height, texture.rgba.data());
    } else {
        const bool twiddled = descriptor & 0x1000;
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const size_t texel = twiddled ? MortonTexel(x, y, width, height) : size_t(y) * width + x;
                UnpackTexel(format, memory + base + texel * pixelBytes,
                            texture.rgba.data() + 4 * (size_t(y) * width + x));
            }
        }
    }
    pixels += size_t(width) * height;
    textures.push_back(std::move(texture));
    return &textures.back();
}

struct RasterTarget {
    uint8_t* pixels;
    float* depth;
    unsigned width, height, stride;
};

struct ClipRect {
    float left, top, right, bottom;

    void Include(float x, float y) {
        left = std::min(left, x);
        top = std::min(top, y);
        right = std::max(right, x);
        bottom = std::max(bottom, y);
    }
};

struct DrawState {
    uint32_t isp{0x20000e80}, tsp{0xe0000000};
    std::array<uint32_t, 3> texture{}, secondTexture{};
    std::optional<ClipRect> clip;
    bool textured{};

    bool UsesTexture() const { return textured && TextureEnabled(isp); }
};

float Edge(Vertex a, Vertex b, float x, float y) {
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}

bool TopLeft(Vertex a, Vertex b) { return b.y < a.y || (b.y == a.y && a.x < b.x); }

unsigned Channel(uint32_t colour, unsigned shift) { return (colour >> shift) & 255; }

bool PassDepth(unsigned compare, float z, float previous) {
    switch (compare) {
        case 0: return false;
        case 1: return z < previous;
        case 2: return z == previous;
        case 3: return z <= previous;
        case 4: return z > previous;
        case 5: return z != previous;
        case 6: return z >= previous;
        default: return true;
    }
}

float BlendFactor(unsigned method, float other, float alpha, float otherAlpha) {
    switch (method) {
        case 0: return 0;
        case 1: return 1;
        case 2: return other / 255.0f;
        case 3: return 1 - other / 255.0f;
        case 4: return alpha / 255.0f;
        case 5: return 1 - alpha / 255.0f;
        case 6: return otherAlpha / 255.0f;
        case 7: return 1 - otherAlpha / 255.0f;
        default: return 0;
    }
}

void CombineTexture(std::array<float, 4>& diffuse, const std::array<float, 4>& texel, uint32_t operation) {
    switch (operation) {
        case 0xc6084610:
            diffuse[3] *= texel[3] / 255.0f;
            return;
        case 0xc6087610:
            diffuse[3] = texel[3];
            return;
        case 0xd6086610:
        case 0xd6087610:
            std::copy_n(texel.begin(), 3, diffuse.begin());
            if (operation == 0xd6087610) diffuse[3] = texel[3];
            return;
        case 0xb1846610:
            for (unsigned channel = 0; channel < 3; ++channel)
                diffuse[channel] += (texel[channel] - diffuse[channel]) * texel[3] / 255.0f;
            return;
        case 0xc6806610:
        case 0xc6804610:
            for (unsigned channel = 0; channel < 3; ++channel)
                diffuse[channel] = std::min(255.0f, diffuse[channel] + texel[channel]);
            if (operation == 0xc6804610) diffuse[3] *= texel[3] / 255.0f;
            return;
        default:
            for (unsigned channel = 0; channel < 3; ++channel) diffuse[channel] *= texel[channel] / 255.0f;
            if (operation == 0x86084610) diffuse[3] *= texel[3] / 255.0f;
            return;
    }
}

struct TriangleBounds {
    float area;
    unsigned xs, xe, ys, ye;
};

std::optional<TriangleBounds> PrepareTriangle(std::array<Vertex, 3>& vertices, const DrawState& state,
                                              unsigned width, unsigned height) {
    for (const auto& vertex : vertices) {
        if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y)) return {};
        if (std::abs(vertex.x) > 65536.0f || std::abs(vertex.y) > 65536.0f) return {};
    }
    float area = Edge(vertices[0], vertices[1], vertices[2].x, vertices[2].y);
    if (area == 0 || !std::isfinite(area)) return {};
    if (area < 0) {
        std::swap(vertices[1], vertices[2]);
        area = -area;
    }
    const auto& [a, b, c] = vertices;
    const auto bound = [](float x, unsigned limit) {
        return static_cast<unsigned>(std::clamp(std::ceil(x - 0.5f), 0.0f, static_cast<float>(limit)));
    };
    ClipRect bounds{std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y}),
                    std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y})};
    if (state.clip) {
        bounds.left = std::max(bounds.left, state.clip->left);
        bounds.top = std::max(bounds.top, state.clip->top);
        bounds.right = std::min(bounds.right, state.clip->right);
        bounds.bottom = std::min(bounds.bottom, state.clip->bottom);
    }
    const unsigned xs = bound(bounds.left, width), xe = bound(bounds.right, width);
    const unsigned ys = bound(bounds.top, height), ye = bound(bounds.bottom, height);
    if (xs >= xe || ys >= ye) return {};
    return TriangleBounds{area, xs, xe, ys, ye};
}

bool Triangle(RasterTarget target, std::array<Vertex, 3> vertices, const DrawState& state,
              uint32_t flatColour, const Texture* texture, const Texture* secondTexture, uint32_t fogColour) {
    const auto bounds = PrepareTriangle(vertices, state, target.width, target.height);
    if (!bounds) return false;
    const float area = bounds->area;
    const auto& a = vertices[0];
    const auto& b = vertices[1];
    const auto& c = vertices[2];
    const bool includeA = TopLeft(b, c), includeB = TopLeft(c, a), includeC = TopLeft(a, b);
    const uint32_t isp = state.isp, tsp = state.tsp;
    const bool fog = FogEnabled(isp);
    bool changed = false;
    for (unsigned y = bounds->ys; y < bounds->ye; ++y) {
        auto* pixel = target.pixels + size_t(y) * target.stride + size_t(bounds->xs) * 2;
        for (unsigned x = bounds->xs; x < bounds->xe; ++x, pixel += 2) {
            const float wa = Edge(b, c, x + 0.5f, y + 0.5f);
            const float wb = Edge(c, a, x + 0.5f, y + 0.5f);
            const float wc = Edge(a, b, x + 0.5f, y + 0.5f);
            if ((wa < 0 || (wa == 0 && !includeA)) || (wb < 0 || (wb == 0 && !includeB)) ||
                (wc < 0 || (wc == 0 && !includeC))) continue;
            const unsigned compare = (isp >> 9) & 7;
            const float z = (a.z * wa + b.z * wb + c.z * wc) / area;
            auto& previousDepth = target.depth[size_t(y) * target.width + x];
            if (!PassDepth(compare, z, previousDepth)) continue;
            const auto colour = [&](unsigned shift) {
                if (!(isp & 0x400000)) return float(Channel(flatColour, shift));
                return (Channel(a.colour, shift) * wa + Channel(b.colour, shift) * wb +
                        Channel(c.colour, shift) * wc) / area;
            };
            std::array<float, 4> channels{colour(16), colour(8), colour(0), colour(24)};
            if (texture) {
                const float w0 = wa * a.reciprocalW, w1 = wb * b.reciprocalW, w2 = wc * c.reciprocalW;
                const float weight = w0 + w1 + w2;
                const float u = (a.u * w0 + b.u * w1 + c.u * w2) / weight;
                const float v = (a.v * w0 + b.v * w1 + c.v * w2) / weight;
                if (!std::isfinite(u) || !std::isfinite(v)) continue;
                const auto texel = texture->Sample(u, v);
                CombineTexture(channels, texel, state.texture[2]);
                if (secondTexture) {
                    const float u2 = (a.u2 * w0 + b.u2 * w1 + c.u2 * w2) / weight;
                    const float v2 = (a.v2 * w0 + b.v2 * w1 + c.v2 * w2) / weight;
                    if (!std::isfinite(u2) || !std::isfinite(v2)) continue;
                    const auto texel2 = secondTexture->Sample(u2, v2);
                    if (state.secondTexture[2] == replaceSecondRgb) {
                        std::copy_n(texel2.begin(), 3, channels.begin());
                    } else {
                        for (unsigned channel = 0; channel < 3; ++channel)
                            channels[channel] *= texel2[channel] / 255.0f;
                    }
                }
            }
            if (fog) {
                const float visibility = (Channel(a.secondary, 24) * wa + Channel(b.secondary, 24) * wb +
                                          Channel(c.secondary, 24) * wc) / (area * 255.0f);
                for (unsigned channel = 0; channel < 3; ++channel) {
                    const float fogChannel = Channel(fogColour, 16 - 8 * channel);
                    channels[channel] = fogChannel + (channels[channel] - fogChannel) * visibility;
                }
            }
            if (!PassDepth(tsp >> 29, channels[3], float((tsp >> 21) & 255))) continue;
            if (!(isp & 0x80)) previousDepth = z;
            const unsigned srcBlend = isp >> 29, dstBlend = (isp >> 26) & 7;
            const unsigned before = pixel[0] | (unsigned(pixel[1]) << 8);
            const std::array<unsigned, 3> previous{
                (before >> 11) * 255 / 31, ((before >> 5) & 63) * 255 / 63, (before & 31) * 255 / 31};
            std::array<unsigned, 3> output;
            for (unsigned c = 0; c < output.size(); ++c) {
                const float src = channels[c], dst = float(previous[c]);
                const float srcFactor = BlendFactor(srcBlend, dst, channels[3], 255);
                const float dstFactor = BlendFactor(dstBlend, src, channels[3], 255);
                output[c] = static_cast<unsigned>(std::clamp(src * srcFactor + dst * dstFactor + 0.5f, 0.0f, 255.0f));
            }
            const unsigned rgb = ((output[0] >> 3) << 11) | ((output[1] >> 2) << 5) | (output[2] >> 3);
            pixel[0] = rgb & 255;
            pixel[1] = rgb >> 8;
            changed = true;
        }
    }
    return changed;
}

template <typename List, typename Draw>
bool WalkDraws(const List& list, Draw draw) {
    const auto& words = list.words;
    const auto& primitiveRestarts = list.primitiveRestarts;
    const auto& primitiveEnds = list.primitiveEnds;
    DrawState state;
    uint32_t command = 0;
    unsigned vertexWords = 0, vertexCount = 0;
    size_t payloadEnd = 0;
    std::array<Vertex, 3> vertices{};
    auto restart = primitiveRestarts.begin();
    for (size_t i = 0; i < words.size();) {
        // Older saves can contain a restart inside a float or clip packet.
        while (restart != primitiveRestarts.end() && *restart <= i) {
            if (*restart == i && (i >= payloadEnd || vertexCount >= 3)) vertexCount = 0;
            ++restart;
        }
        const uint32_t word = words[i];
        const bool atPacketBoundary = i >= payloadEnd;
        if (atPacketBoundary && IsState(word)) {
            const unsigned count = StateWords(word);
            if (count >= words.size() - i) return false;
            const auto* payload = words.data() + i + 1;
            if (word & 1) state.isp = payload[0];
            if (word & 2) state.tsp = payload[unsigned(bool(word & 1))];
            if (word & 4) {
                state.textured = Textured(word, payload, state.textured);
                std::copy_n(payload + TextureOffset(word), state.texture.size(), state.texture.begin());
            }
            if (word & 8) {
                const auto* texture = payload + TextureOffset(word) + ((word & 4) ? state.texture.size() : 0);
                std::copy_n(texture, state.secondTexture.size(), state.secondTexture.begin());
            }
            i += count + 1;
            continue;
        }
        if (const unsigned count = atPacketBoundary ? GlesClipWords(word, state.isp) : 0) {
            if (count >= words.size() - i) return false;
            state.clip.reset();
            if (state.isp == enableClip) {
                const auto* payload = words.data() + i + 1;
                for (unsigned offset = 0; offset < count; offset += clipVertexWords) {
                    std::array<float, 2> position;
                    std::memcpy(position.data(), payload + offset, sizeof(position));
                    const auto [x, y] = position;
                    if (!std::isfinite(x) || !std::isfinite(y)) return false;
                    if (state.clip) state.clip->Include(x, y);
                    else state.clip = ClipRect{x, y, x, y};
                }
            }
            vertexWords = 0;
            i += count + 1;
            continue;
        }
        if (const unsigned count = atPacketBoundary ? VertexWords(word, state.textured, state.isp) : 0) {
            command = word;
            vertexWords = count;
            vertexCount = 0;
            ++i;
            payloadEnd = i;
            if (FloatVertices(word)) {
                // Unmarked lists only guarantee three vertices. Dell ends a whole draw on the second FIFO.
                payloadEnd = i + 3 * vertexWords;
                const auto end = std::upper_bound(primitiveEnds.begin(), primitiveEnds.end(), i);
                if (i > list.legacyWords && end != primitiveEnds.end()) {
                    if (*end < payloadEnd || (*end - i) % vertexWords) return false;
                    payloadEnd = *end;
                }
            }
            if (payloadEnd > words.size()) return false;
            continue;
        }
        if (!vertexWords || vertexWords > words.size() - i) return false;
        const auto* vertex = words.data() + i;
        i += vertexWords;
        if (ClipGeometry(state.isp)) continue;
        const bool fixed = !FloatVertices(command);
        const auto decoded = ReadVertex(vertex, vertexWords, fixed, state.isp);
        if (TriangleFan(command) && vertexCount >= 3) {
            vertices[1] = vertices[2];
            vertices[2] = decoded;
        } else {
            vertices[vertexCount % 3] = decoded;
        }
        ++vertexCount;
        if (vertexCount < 3 || (!TriangleFan(command) && !TriangleStrip(command) && vertexCount % 3 != 0)) continue;
        if (!draw(vertices, state, decoded.colour)) return false;
    }
    return true;
}

// Each tile lists the triangles touching it, in submission order. Both the GPU and error
// recovery own the decoded texture bytes until the worker confirms the draw.
struct TileBatch final : GraphicsRgb565Tiles {
    struct Primitive {
        std::array<Vertex, 3> vertices;
        DrawState state;
        uint32_t colour;
        const Texture* texture;
    };

    TileBatch(const GraphicsRgb565Triangles& draw)
        : base(draw.base), width(draw.width), height(draw.height), stride(draw.pitch),
          columns((width + 15) / 16), bins(columns * ((height + 15) / 16)) {
        records.resize(bins.size());
    }

    void DrawOnCpu(uint8_t* memory) const override {
        std::vector<float> depth(size_t(width) * height, 1.0f);
        RasterTarget target{memory + base, depth.data(), width, height, stride};
        for (const auto& draw : primitives)
            Triangle(target, draw.vertices, draw.state, draw.colour, draw.texture, nullptr, 0);
    }

    static uint32_t Bits(float value) {
        uint32_t word;
        std::memcpy(&word, &value, sizeof(word));
        return word;
    }

    bool Add(std::array<Vertex, 3> vertices, const DrawState& state, uint32_t colour,
             uint8_t* memory, size_t size, Mbx2700gGpu* gpu) {
        if (FogEnabled(state.isp) || TwoTextureStages(state.isp) || primitives.size() >= 4096) return false;
        const auto bounds = PrepareTriangle(vertices, state, width, height);
        if (!bounds) return true;
        const auto [area, xs, xe, ys, ye] = *bounds;
        const Texture* texture = nullptr;
        Record sampler{};
        if (state.UsesTexture()) {
            if (state.texture[2] != 0x86084610 && state.texture[2] != 0x86086610) return false;
            for (const auto& v : vertices)
                if (!std::isfinite(v.u) || !std::isfinite(v.v) || !std::isfinite(v.reciprocalW) ||
                    v.reciprocalW <= 0) return false;
            const size_t previous = textures.size();
            texture = FindTexture(textures, pixels, state.texture.data(), memory, size, gpu,
                                  base, base + (height - 1) * stride + width * 2);
            if (!texture) return false;
            if (previous != textures.size()) {
                textures.back().offset = uint32_t(records.size());
                records.resize(records.size() + texture->rgba.size() / sizeof(Record));
                std::memcpy(records.data() + texture->offset, texture->rgba.data(), texture->rgba.size());
            }
            sampler = {texture->offset, texture->descriptor, texture->address, state.texture[2]};
        }
        const auto first = uint32_t(records.size());
        // The fragment shader reads two state records, a sampler and two records per vertex.
        records.push_back({state.isp, state.tsp, colour, Bits(area)});
        records.push_back({xs, xe, ys, ye});
        records.push_back(sampler);
        for (const auto& v : vertices) {
            records.push_back({Bits(v.x), Bits(v.y), Bits(v.z), Bits(v.reciprocalW)});
            records.push_back({Bits(v.u), Bits(v.v), v.colour, 0});
        }
        primitives.push_back({vertices, state, colour, texture});
        for (unsigned y = ys / 16; y <= (ye - 1) / 16; ++y) {
            for (unsigned x = xs / 16; x <= (xe - 1) / 16; ++x) {
                auto& bin = bins[y * columns + x];
                if (bin.size() >= 512 || references >= 131072) return false;
                bin.push_back(first);
                ++references;
            }
        }
        return true;
    }

    void Finish() {
        for (size_t i = 0; i < bins.size(); ++i) {
            const auto& bin = bins[i];
            records[i] = {uint32_t(records.size()), uint32_t(bin.size()), 0, 0};
            for (size_t j = 0; j < bin.size(); ++j) {
                if ((j % 4) == 0) records.push_back({});
                records.back()[j % 4] = bin[j];
            }
        }
        bins.clear();
        records.resize((records.size() + rowWidth - 1) / rowWidth * rowWidth);
    }

    unsigned base, width, height, stride, columns;
    std::vector<std::vector<uint32_t>> bins;
    std::vector<Primitive> primitives;
    std::deque<Texture> textures;
    size_t references{}, pixels{};
};

bool AppendOpaqueTriangle(GraphicsRgb565Triangles& draw, const std::array<Vertex, 3>& vertices,
                          const DrawState& state, uint32_t flatColour) {
    const uint32_t colourAndDepthOptions = 0x02600080;
    if (state.UsesTexture() || state.clip || (state.isp & ~colourAndDepthOptions) != 0x20000e00 || state.tsp != 0xe0000000)
        return false;
    GraphicsRgb565Triangles::Triangle triangle{};
    for (unsigned i = 0; i < vertices.size(); ++i) {
        const auto& vertex = vertices[i];
        // Integer positions in this range give the same half-pixel edges in the CPU and GPU.
        if ((state.isp & 0x400000) && vertex.colour != flatColour) return false;
        if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) ||
            vertex.x < -256 || vertex.x > 1536 || vertex.y < -256 || vertex.y > 1536 ||
            vertex.x != std::trunc(vertex.x) || vertex.y != std::trunc(vertex.y)) return false;
        triangle[2 * i] = int32_t(vertex.x);
        triangle[2 * i + 1] = int32_t(vertex.y);
    }
    auto& [ax, ay, bx, by, cx, cy, colour, pad] = triangle;
    const auto area = GraphicsRgb565Triangles::Edge(ax, ay, bx, by, cx, cy);
    if (area == 0) return true;
    if (draw.triangles.size() >= GraphicsRgb565Triangles::limit) return false;
    if (area < 0) {
        std::swap(bx, cx);
        std::swap(by, cy);
    }
    colour = ((flatColour >> 8) & 0xf800) | ((flatColour >> 5) & 0x07e0) | ((flatColour >> 3) & 0x001f);
    draw.triangles.push_back(triangle);
    return true;
}

}  // namespace

bool Mbx2700g3d::IsRegister(unsigned reg) {
    switch (reg) {
        case 0x4608: case 0x460c: case 0x4610: case 0x4614: case 0x4618: case 0x461c:
        case fogColourRegister: case 0x4644: case 0x4648: case 0x464c: case 0x4650: case 0x4654:
        case 0x4658: case 0x465c: case 0x4660: case 0x4674: case 0x4680: case 0x46d0:
        case 0x46d8: case 0x46dc: case 0x46ec:
        case 0x4800: case 0x4804: case 0x4810: case 0x4814: case 0x4818: case 0x481c:
        case 0x4820: case 0x4824: case 0x4828: case 0x482c: case 0x4838: case 0x483c:
        case 0x4840: case 0x4844: case 0x4848: case 0x484c: case 0x4850: case 0x4854:
        case 0x4858: case 0x485c: case 0x4860: case 0x4864:
            return true;
        default:
            return false;
    }
}

uint32_t Mbx2700g3d::Read(unsigned reg) const { return regs[(reg - rasterBase) / 4]; }

uint32_t Mbx2700g3d::Write(unsigned reg, uint32_t value, uint8_t* memory, size_t size, Mbx2700gGpu* gpu,
                          bool& dirty) {
    regs[(reg - rasterBase) / 4] = value;
    switch (reg) {
        case parameterCommand:
            return value == 0x09000000 ? parameterDone : 0;
        case selectedContext:
            selected = value & 1;
            return 0;
        case initContext: case initContextAndRegions:
            if (value != 1) return 0;
            lists[selected] = {};
            return contextDone;
        case loadRegions:
            return value == 1 ? contextDone : 0;
        case renderKick:
            if (!(value & 1)) return 0;
            dirty |= Render(memory, size, gpu);
            return rasterDone | parameterDone;
        default:
            return 0;
    }
}

uint32_t Mbx2700g3d::Submit(uint32_t word) {
    auto& list = lists[selected];
    if (list.complete) list = {};
    if (list.remaining) {
        --list.remaining;
    } else if (list.floatPayload && word != endList) {
        // The second FIFO ends the draw. X can have the same bits as a state packet.
        list.remaining = list.vertexWords - 1;
    } else if (IsState(word)) {
        list.remaining = StateWords(word);
        list.pendingState = word;
    } else if (const unsigned clipWords = GlesClipWords(word, list.isp)) {
        list.remaining = clipWords;
        list.vertexWords = 0;
    } else if (const unsigned vertexWords = VertexWords(word, list.textured, list.isp)) {
        list.vertexWords = vertexWords;
        list.floatPayload = FloatVertices(word);
        list.remaining = list.floatPayload ? 3 * vertexWords : 0;
    } else if (word == endList) {
        list.complete = true;
        return listDone;
    } else {
        if (list.vertexWords) list.remaining = list.vertexWords - 1;
        else list.supported = false;
    }
    if (list.words.size() == listSizeLimit) {
        list.supported = false;
        return 0;
    }
    list.words.push_back(word);
    if (list.pendingState && !list.remaining) {
        const unsigned words = StateWords(list.pendingState);
        if (list.words.size() > words) {
            const auto* payload = list.words.data() + list.words.size() - words;
            if (list.pendingState & 1) list.isp = *payload;
            list.textured = Textured(list.pendingState, payload, list.textured);
        }
        list.pendingState = 0;
    }
    return 0;
}

void Mbx2700g3d::EndPrimitive() {
    auto& list = lists[selected];
    if (list.complete || list.words.empty()) return;
    const auto offset = static_cast<uint32_t>(list.words.size());
    if (list.primitiveEnds.empty() || list.primitiveEnds.back() != offset)
        list.primitiveEnds.push_back(offset);
    list.floatPayload = false;
    list.remaining = list.vertexWords = list.pendingState = 0;
}

void Mbx2700g3d::RestartPrimitive() {
    auto& list = lists[selected];
    if (list.complete || list.remaining || !list.vertexWords || list.words.empty()) return;
    const auto offset = static_cast<uint32_t>(list.words.size());
    if (list.primitiveRestarts.empty() || list.primitiveRestarts.back() != offset)
        list.primitiveRestarts.push_back(offset);
    if (list.floatPayload) list.remaining = 3 * list.vertexWords;
}

void Mbx2700g3d::RestoreLegacyCursor(List& list) {
    if (list.complete || !list.supported || list.words.empty()) return;
    // Older saves lack end markers. Only the last open draw can get one after resume.
    Mbx2700g3d replay;
    auto& cursor = replay.lists[0];
    uint32_t first = list.words.size();
    for (const uint32_t word : list.words) {
        if (!cursor.remaining && (IsState(word) || VertexWords(word, cursor.textured, cursor.isp)))
            first = list.words.size();
        cursor.floatPayload = false;
        if (replay.Submit(word) == listDone) return;
        if (cursor.floatPayload) first = cursor.words.size() - 1;
    }
    if (!cursor.supported) return;
    list.legacyWords = first;
    list.floatPayload = first < list.words.size();
    list.remaining = cursor.remaining;
    list.vertexWords = cursor.vertexWords;
    list.pendingState = cursor.pendingState;
    list.isp = cursor.isp;
    list.textured = cursor.textured;
}

bool Mbx2700g3d::Render(uint8_t* memory, size_t size, Mbx2700gGpu* gpu) {
    const auto& list = lists[Read(renderContext) & 1];
    if ((Read(targetFormat) != rgb565 && Read(targetFormat) != rgb565WithOption) || !list.complete || !list.supported) return false;
    const size_t base = Read(targetBase) & 0x1fffffc;
    const unsigned width = (Read(targetWidth) >> 16) + 1;
    const unsigned height = (Read(targetHeight) >> 16) + 1;
    const unsigned stride = (Read(targetStride) & 0xffff) * 4;
    if (width > 4096 || height > 4096 || stride < width * 2 || base >= size ||
        size_t(height - 1) * stride + size_t(width) * 2 > size - base) return false;

    const size_t end = base + size_t(height - 1) * stride + size_t(width) * 2;
    const uint32_t fogColour = Read(fogColourRegister);
    const auto software = [&](uint8_t* bytes) {
        std::vector<float> depth(size_t(width) * height, 1.0f);
        RasterTarget target{bytes + base, depth.data(), width, height, stride};
        std::deque<Texture> textures;
        size_t texturePixels = 0;
        bool changed = false;
        WalkDraws(list, [&](const auto& vertices, const DrawState& state, uint32_t flatColour) {
            const auto* texture = state.UsesTexture()
                                    ? FindTexture(textures, texturePixels, state.texture.data(), bytes, size, gpu) : nullptr;
            const auto op = state.secondTexture[2];
            const auto* secondTexture =
                texture && TwoTextureStages(state.isp) && (op == replaceSecondRgb || op == modulateSecondRgb)
                    ? FindTexture(textures, texturePixels, state.secondTexture.data(), bytes, size, gpu)
                    : nullptr;
            if (!state.UsesTexture() || texture)
                changed |= Triangle(target, vertices, state, flatColour, texture, secondTexture, fogColour);
            return true;
        });
        return changed;
    };
    if (gpu && gpu->CanDrawTriangles() && width <= 1024 && height <= 1024) {
        GraphicsRgb565Triangles draw{uint32_t(base), stride, width, height, {}};
        if (WalkDraws(list, [&](const auto& vertices, const DrawState& state, uint32_t flatColour) {
                return AppendOpaqueTriangle(draw, vertices, state, flatColour);
            }) && !draw.triangles.empty() && gpu->DrawTriangles(std::move(draw), software)) return true;
        if (gpu->CanDrawTiles()) {
            draw.triangles.clear();
            auto batch = std::make_shared<TileBatch>(draw);
            const bool ready = WalkDraws(list,
                [&](const auto& vertices, const DrawState& state, uint32_t colour) {
                    return batch->Add(vertices, state, colour, memory, size, gpu);
                });
            if (ready && !batch->primitives.empty()) {
                batch->Finish();
                draw.tiles = std::move(batch);
                if (gpu->DrawTriangles(std::move(draw), software)) return true;
            }
        }
    }
    if (gpu) {
        gpu->Read(base, end);
        gpu->Write(base, end);
    }
    return software(memory);
}

void Mbx2700g3d::Reset() {
    regs.fill(0);
    for (auto& list : lists) list = {};
    selected = 0;
}
