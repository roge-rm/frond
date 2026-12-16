#pragma once

// One fragment owns the pixel throughout the tile's ordered draws. Each record holds
// four words, including four unpacked RGBA texels when it belongs to a texture.
inline constexpr char mbx2700gTileShader[] = R"(#version 320 es
precision highp float;
precision highp int;
precision highp usampler2D;
uniform usampler2D under;
uniform usampler2D packets;
uniform ivec4 target;
layout(location = 0) out uint result;

uvec4 recordAt(uint i) {
    return texelFetch(packets, ivec2(int(i & 255u), int(i >> 8)), 0);
}
vec4 unpackColour(uint colour) {
    return vec4((uvec4(colour) >> uvec4(16, 8, 0, 24)) & 255u);
}
vec4 fetchTexel(uvec4 info, ivec2 p, ivec2 size, bvec2 clipped) {
    p = mix(p & (size - 1), clamp(p, ivec2(0), size - 1), clipped);
    uint index = uint(p.y * size.x + p.x);
    uint colour = recordAt(info.x + (index >> 2))[int(index & 3u)];
    return unpackColour(colour).bgra;
}
vec4 sampleTexture(uvec4 info, vec2 uv) {
    ivec2 size = ivec2(8) << ivec2((uvec2(info.y) >> uvec2(24, 20)) & 15u);
    bvec2 clipped = notEqual(uvec2(info.y) & uvec2(0x80000000u, 0x20000000u), uvec2(0));
    bool linear = (info.z & 0x80000000u) != 0u;
    precise vec2 point = mix(fract(uv), clamp(uv, 0.0, 1.0), clipped) * vec2(size);
    if (linear) point -= 0.5;
    ivec2 p = ivec2(floor(point));
    vec4 a = fetchTexel(info, p, size, clipped);
    if (!linear) return a;
    vec4 b = fetchTexel(info, p + ivec2(1, 0), size, clipped);
    vec4 c = fetchTexel(info, p + ivec2(0, 1), size, clipped);
    vec4 d = fetchTexel(info, p + 1, size, clipped);
    precise vec2 f = point - vec2(p);
    precise vec4 filtered = (a * (1.0 - f.x) + b * f.x) * (1.0 - f.y) +
                            (c * (1.0 - f.x) + d * f.x) * f.y;
    return filtered;
}
float edge(vec2 a, vec2 b, vec2 p) {
    precise float value = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
    return value;
}
bool covered(float value, vec2 a, vec2 b) {
    return value > 0.0 || (value == 0.0 && (b.y < a.y || (a.y == b.y && a.x < b.x)));
}
bool passes(uint test, float value, float previous) {
    switch (test) {
        case 0u: return false;
        case 1u: return value < previous;
        case 2u: return value == previous;
        case 3u: return value <= previous;
        case 4u: return value > previous;
        case 5u: return value != previous;
        case 6u: return value >= previous;
        default: return true;
    }
}
// Correct the reciprocal approximation before rounding interpolated values.
float quotient(float n, float d) {
    precise float q = n / d;
    if (isinf(q) || isnan(q)) return q;
    precise float corrected = q + fma(-q, d, n) / d;
    return corrected;
}
vec4 normalizeColour(vec4 value) {
    precise vec4 q = value / 255.0;
    precise vec4 corrected = q + fma(-q, vec4(255.0), value) / 255.0;
    return corrected;
}
vec3 factor(uint mode, vec3 other, float alpha) {
    switch (mode) {
        case 0u: case 7u: return vec3(0.0);
        case 1u: case 6u: return vec3(1.0);
        case 2u: return normalizeColour(vec4(other, 0.0)).rgb;
        case 3u: return 1.0 - normalizeColour(vec4(other, 0.0)).rgb;
        case 4u: return vec3(quotient(alpha, 255.0));
        default: return vec3(1.0 - quotient(alpha, 255.0));
    }
}
uint blend565(uint isp, vec4 src, uint before) {
    uvec3 rgb = (uvec3(before) >> uvec3(11, 5, 0)) & uvec3(31, 63, 31);
    vec3 dst = vec3(rgb * 255u / uvec3(31, 63, 31));
    precise vec3 value = src.rgb * factor(isp >> 29, dst, src.a) +
                         dst * factor((isp >> 26) & 7u, src.rgb, src.a) + 0.5;
    uvec3 packedRgb = uvec3(clamp(value, 0.0, 255.0)) >> uvec3(3, 2, 3);
    return (packedRgb.r << 11) | (packedRgb.g << 5) | packedRgb.b;
}
void main() {
    ivec2 location = ivec2(gl_FragCoord.xy);
    int address = location.y * 2048 + location.x - target.x;
    if (address < 0) discard;
    uint y = uint(address / target.y), x = uint(address - int(y) * target.y);
    if (x >= uint(target.z) || y >= uint(target.w)) discard;
    vec2 p = vec2(x, y) + 0.5;
    uint columns = (uint(target.z) + 15u) >> 4;
    uvec2 bin = recordAt((y >> 4) * columns + (x >> 4)).xy;
    float depth = 1.0;
    uint pixel = texelFetch(under, location, 0).r;
    for (uint i = 0u; i < bin.y; ++i) {
        uint start = recordAt(bin.x + (i >> 2))[int(i & 3u)];
        uvec4 bounds = recordAt(start + 1u);
        if (x < bounds.x || x >= bounds.y || y < bounds.z || y >= bounds.w) continue;
        vec4 a = uintBitsToFloat(recordAt(start + 3u));
        vec4 b = uintBitsToFloat(recordAt(start + 5u));
        vec4 c = uintBitsToFloat(recordAt(start + 7u));
        precise float wa = edge(b.xy, c.xy, p);
        precise float wb = edge(c.xy, a.xy, p);
        precise float wc = edge(a.xy, b.xy, p);
        if (!covered(wa, b.xy, c.xy) || !covered(wb, c.xy, a.xy) || !covered(wc, a.xy, b.xy)) continue;
        uvec4 state = recordAt(start);
        uint isp = state.x, tsp = state.y;
        float area = uintBitsToFloat(state.w);
        precise float zNumerator = a.z * wa + b.z * wb + c.z * wc;
        float z = quotient(zNumerator, area);
        if (!passes((isp >> 9) & 7u, z, depth)) continue;
        uvec4 av = recordAt(start + 4u), bv = recordAt(start + 6u), cv = recordAt(start + 8u);
        precise vec4 colour = unpackColour(state.z);
        if ((isp & 0x400000u) != 0u) {
            precise vec4 n = unpackColour(av.z) * wa + unpackColour(bv.z) * wb + unpackColour(cv.z) * wc;
            colour = vec4(quotient(n.r, area), quotient(n.g, area), quotient(n.b, area), quotient(n.a, area));
        }
        uvec4 info = recordAt(start + 2u);
        if (info.x != 0u) {
            precise vec3 weights = vec3(wa, wb, wc) * vec3(a.w, b.w, c.w);
            precise float sum = weights.x + weights.y + weights.z;
            precise vec2 n = uintBitsToFloat(av.xy) * weights.x + uintBitsToFloat(bv.xy) * weights.y +
                             uintBitsToFloat(cv.xy) * weights.z;
            vec2 uv = vec2(quotient(n.x, sum), quotient(n.y, sum));
            if (any(isnan(uv)) || any(isinf(uv))) continue;
            vec4 texel = normalizeColour(sampleTexture(info, uv));
            colour.rgb *= texel.rgb;
            if (info.w == 0x86084610u) colour.a *= texel.a;
        }
        if (!passes(tsp >> 29, colour.a, float((tsp >> 21) & 255u))) continue;
        if ((isp & 0x80u) == 0u) depth = z;
        pixel = blend565(isp, colour, pixel);
    }
    result = pixel;
})";
