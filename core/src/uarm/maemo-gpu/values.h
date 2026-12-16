#ifndef FROND_MAEMO_GPU_VALUES_H
#define FROND_MAEMO_GPU_VALUES_H

#include <GLES2/gl2.h>
#include <limits.h>

#define FROND_GPU_MAX_DIMENSION 1024u
#define FROND_GPU_MAX_ATTRIBUTES 8u

static inline unsigned frond_gpu_image_bytes(unsigned width, unsigned height, GLenum format, GLenum type,
                                             unsigned alignment) {
    unsigned pixel = 0;
    if (type == GL_UNSIGNED_BYTE) {
        switch (format) {
            case GL_ALPHA: case GL_LUMINANCE: pixel = 1; break;
            case GL_LUMINANCE_ALPHA: pixel = 2; break;
            case GL_RGB: pixel = 3; break;
            case GL_RGBA: pixel = 4; break;
        }
    } else if ((type == GL_UNSIGNED_SHORT_5_6_5 && format == GL_RGB) ||
               ((type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1) &&
                format == GL_RGBA)) pixel = 2;
    if (!pixel || width > FROND_GPU_MAX_DIMENSION || height > FROND_GPU_MAX_DIMENSION) return UINT_MAX;
    if (!width || !height) return 0;
    const unsigned row = width * pixel;
    return ((row + alignment - 1) & ~(alignment - 1)) * (height - 1) + row;
}

static inline unsigned frond_gpu_gl_values(GLenum pname) {
    switch (pname) {
        case GL_VIEWPORT: case GL_SCISSOR_BOX: case GL_COLOR_WRITEMASK:
        case GL_COLOR_CLEAR_VALUE: case GL_BLEND_COLOR:
            return 4;
        case GL_MAX_VIEWPORT_DIMS: case GL_ALIASED_LINE_WIDTH_RANGE: case GL_ALIASED_POINT_SIZE_RANGE:
        case GL_DEPTH_RANGE:
            return 2;
        case GL_ACTIVE_TEXTURE: case GL_ALPHA_BITS: case GL_ARRAY_BUFFER_BINDING:
        case GL_BLEND: case GL_BLEND_DST_ALPHA: case GL_BLEND_DST_RGB: case GL_BLEND_EQUATION_ALPHA:
        case GL_BLEND_EQUATION_RGB: case GL_BLEND_SRC_ALPHA: case GL_BLEND_SRC_RGB: case GL_BLUE_BITS:
        case GL_CULL_FACE: case GL_CULL_FACE_MODE: case GL_CURRENT_PROGRAM:
        case GL_DEPTH_BITS: case GL_DEPTH_CLEAR_VALUE: case GL_DEPTH_FUNC: case GL_DEPTH_TEST:
        case GL_DEPTH_WRITEMASK: case GL_DITHER: case GL_ELEMENT_ARRAY_BUFFER_BINDING: case GL_FRAMEBUFFER_BINDING:
        case GL_FRONT_FACE: case GL_GENERATE_MIPMAP_HINT: case GL_GREEN_BITS: case GL_IMPLEMENTATION_COLOR_READ_FORMAT:
        case GL_IMPLEMENTATION_COLOR_READ_TYPE: case GL_LINE_WIDTH: case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS:
        case GL_MAX_CUBE_MAP_TEXTURE_SIZE: case GL_MAX_FRAGMENT_UNIFORM_VECTORS: case GL_MAX_RENDERBUFFER_SIZE:
        case GL_MAX_TEXTURE_IMAGE_UNITS: case GL_MAX_TEXTURE_SIZE: case GL_MAX_VARYING_VECTORS:
        case GL_MAX_VERTEX_ATTRIBS: case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: case GL_MAX_VERTEX_UNIFORM_VECTORS:
        case GL_NUM_COMPRESSED_TEXTURE_FORMATS: case GL_NUM_SHADER_BINARY_FORMATS:
        case GL_PACK_ALIGNMENT: case GL_POLYGON_OFFSET_FACTOR: case GL_POLYGON_OFFSET_FILL: case GL_POLYGON_OFFSET_UNITS:
        case GL_RED_BITS: case GL_RENDERBUFFER_BINDING: case GL_SAMPLE_ALPHA_TO_COVERAGE: case GL_SAMPLE_BUFFERS:
        case GL_SAMPLE_COVERAGE: case GL_SAMPLE_COVERAGE_INVERT: case GL_SAMPLE_COVERAGE_VALUE:
        case GL_SAMPLES: case GL_SCISSOR_TEST: case GL_SHADER_COMPILER: case GL_STENCIL_BACK_FAIL:
        case GL_STENCIL_BACK_FUNC: case GL_STENCIL_BACK_PASS_DEPTH_FAIL: case GL_STENCIL_BACK_PASS_DEPTH_PASS:
        case GL_STENCIL_BACK_REF: case GL_STENCIL_BACK_VALUE_MASK: case GL_STENCIL_BACK_WRITEMASK: case GL_STENCIL_BITS:
        case GL_STENCIL_CLEAR_VALUE: case GL_STENCIL_FAIL: case GL_STENCIL_FUNC: case GL_STENCIL_PASS_DEPTH_FAIL:
        case GL_STENCIL_PASS_DEPTH_PASS: case GL_STENCIL_REF: case GL_STENCIL_TEST: case GL_STENCIL_VALUE_MASK:
        case GL_STENCIL_WRITEMASK: case GL_SUBPIXEL_BITS: case GL_TEXTURE_BINDING_2D:
        case GL_TEXTURE_BINDING_CUBE_MAP: case GL_UNPACK_ALIGNMENT:
            return 1;
        default: return 0;
    }
}

static inline unsigned frond_gpu_attrib_type_bytes(GLenum type) {
    switch (type) {
        case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
        case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
        case GL_FLOAT: case GL_FIXED: return 4;
        default: return 0;
    }
}

#endif
