#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "guest_client.h"
#include "values.h"

enum { max_objects = 32, max_dimension = 1024 };
enum { window_surface = 1, pixmap_surface, pbuffer_surface };
struct Surface {
    uintptr_t id;
    unsigned kind, width, height, depth;
    Drawable drawable;
    GC gc;
    EGLBoolean bound, destroyed;
    EGLint texture_format;
};

static __thread Display* x11;
static __thread EGLint last_error;
static __thread EGLBoolean initialized;
static __thread struct { uintptr_t id; EGLBoolean destroyed; } contexts[max_objects];
static __thread uintptr_t current_context, current_draw, current_read;
static __thread struct Surface surfaces[max_objects];
static const uintptr_t display_id = 1, config_id = 1;

static EGLBoolean fail(EGLint code) {
    last_error = code;
    return EGL_FALSE;
}

static int valid_display(EGLDisplay display) {
    if ((uintptr_t)display != display_id) return fail(EGL_BAD_DISPLAY);
    if (!initialized) return fail(EGL_NOT_INITIALIZED);
    return 1;
}

static int valid_config(EGLConfig config) {
    return (uintptr_t)config == config_id || fail(EGL_BAD_CONFIG);
}

static struct Surface* surface(uintptr_t id) {
    for (unsigned i = 0; i < max_objects; ++i)
        if (surfaces[i].id == id) return &surfaces[i];
    return NULL;
}

static int context(uintptr_t id) {
    for (unsigned i = 0; i < max_objects; ++i)
        if (contexts[i].id == id && !contexts[i].destroyed) return (int)i;
    return -1;
}

static EGLBoolean command(uint32_t op, const uint32_t* args, uint32_t words, void* result, uint32_t bytes) {
    switch (frond_gpu_call(op, args, words * sizeof(uint32_t), result, bytes)) {
        case FROND_GPU_OK: return EGL_TRUE;
        case FROND_GPU_LIMIT: return fail(EGL_BAD_ALLOC);
        case FROND_GPU_BAD_SIZE: return fail(EGL_BAD_PARAMETER);
        case FROND_GPU_UNAVAILABLE: return fail(EGL_CONTEXT_LOST);
        default: return fail(EGL_BAD_MATCH);
    }
}

EGLDisplay eglGetDisplay(EGLNativeDisplayType display) {
    if (initialized && x11 != (Display*)display) { fail(EGL_BAD_ACCESS); return EGL_NO_DISPLAY; }
    x11 = (Display*)display;
    return (EGLDisplay)display_id;
}

EGLint eglGetError(void) {
    const EGLint error = last_error;
    last_error = EGL_SUCCESS;
    return error ? error : EGL_SUCCESS;
}

EGLBoolean eglInitialize(EGLDisplay display, EGLint* major, EGLint* minor) {
    if ((uintptr_t)display != display_id) return fail(EGL_BAD_DISPLAY);
    if (!initialized && !frond_gpu_connect()) return fail(EGL_NOT_INITIALIZED);
    initialized = EGL_TRUE;
    if (major) *major = 1;
    if (minor) *minor = 4;
    return EGL_TRUE;
}

EGLBoolean eglTerminate(EGLDisplay display) {
    if ((uintptr_t)display != display_id) return fail(EGL_BAD_DISPLAY);
    if (x11) {
        for (unsigned i = 0; i < max_objects; ++i)
            if (surfaces[i].gc) XFreeGC(x11, surfaces[i].gc);
    }
    memset(surfaces, 0, sizeof(surfaces));
    for (unsigned i = 0; i < max_objects; ++i) frond_gpu_forget_context(contexts[i].id);
    memset(contexts, 0, sizeof(contexts));
    current_context = current_draw = current_read = 0;
    initialized = EGL_FALSE;
    frond_gpu_disconnect();
    return EGL_TRUE;
}

const char* eglQueryString(EGLDisplay display, EGLint name) {
    if (!valid_display(display)) return NULL;
    switch (name) {
        case EGL_VENDOR: return "Frond";
        case EGL_VERSION: return "1.4 Frond";
        case EGL_CLIENT_APIS: return "OpenGL_ES";
        case EGL_EXTENSIONS: return "EGL_NOK_texture_from_pixmap";
        default: fail(EGL_BAD_PARAMETER); return NULL;
    }
}

EGLBoolean eglBindAPI(EGLenum api) {
    return api == EGL_OPENGL_ES_API || fail(EGL_BAD_PARAMETER);
}

EGLenum eglQueryAPI(void) { return EGL_OPENGL_ES_API; }

static int config_attrib(EGLint key, EGLint* value) {
    switch (key) {
        case EGL_CONFIG_ID: *value = config_id; return 1;
        case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE: case EGL_ALPHA_SIZE:
        case EGL_STENCIL_SIZE: *value = 8; return 1;
        case EGL_COLOR_BUFFER_TYPE: *value = EGL_RGB_BUFFER; return 1;
        case EGL_BUFFER_SIZE: *value = 32; return 1;
        case EGL_DEPTH_SIZE: *value = 16; return 1;
        case EGL_SURFACE_TYPE: *value = EGL_WINDOW_BIT | EGL_PIXMAP_BIT | EGL_PBUFFER_BIT; return 1;
        case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT: *value = EGL_OPENGL_ES2_BIT; return 1;
        case EGL_CONFIG_CAVEAT: case EGL_TRANSPARENT_TYPE: *value = EGL_NONE; return 1;
        case EGL_NATIVE_RENDERABLE: case EGL_BIND_TO_TEXTURE_RGB: case EGL_BIND_TO_TEXTURE_RGBA:
            *value = EGL_TRUE; return 1;
        case EGL_NATIVE_VISUAL_TYPE: *value = x11 ? DefaultVisual(x11, DefaultScreen(x11))->class : 0; return 1;
        case EGL_NATIVE_VISUAL_ID: *value = x11 ? DefaultVisual(x11, DefaultScreen(x11))->visualid : 0; return 1;
        case EGL_MAX_PBUFFER_WIDTH: case EGL_MAX_PBUFFER_HEIGHT: *value = max_dimension; return 1;
        case EGL_MAX_PBUFFER_PIXELS: *value = max_dimension * max_dimension; return 1;
        case EGL_LEVEL: case EGL_SAMPLE_BUFFERS: case EGL_SAMPLES: case EGL_Y_INVERTED_NOK:
        case EGL_MIN_SWAP_INTERVAL: case EGL_MAX_SWAP_INTERVAL: *value = 0; return 1;
        default: return 0;
    }
}

EGLBoolean eglGetConfigAttrib(EGLDisplay display, EGLConfig config, EGLint key, EGLint* value) {
    if (!valid_display(display) || !valid_config(config)) return EGL_FALSE;
    if (!value) return fail(EGL_BAD_PARAMETER);
    return config_attrib(key, value) || fail(EGL_BAD_ATTRIBUTE);
}

EGLBoolean eglChooseConfig(EGLDisplay display, const EGLint* attrs, EGLConfig* configs,
                           EGLint size, EGLint* count) {
    if (!valid_display(display)) return EGL_FALSE;
    if (!count || size < 0) return fail(EGL_BAD_PARAMETER);
    int match = 1;
    for (unsigned i = 0; attrs && attrs[i] != EGL_NONE; i += 2) {
        if (i >= 128) return fail(EGL_BAD_ATTRIBUTE);
        const EGLint key = attrs[i], wanted = attrs[i + 1];
        EGLint available;
        if (!config_attrib(key, &available)) return fail(EGL_BAD_ATTRIBUTE);
        if (wanted == EGL_DONT_CARE) continue;
        switch (key) {
            case EGL_BUFFER_SIZE: case EGL_RED_SIZE: case EGL_BLUE_SIZE: case EGL_GREEN_SIZE: case EGL_ALPHA_SIZE:
            case EGL_DEPTH_SIZE: case EGL_STENCIL_SIZE: case EGL_SAMPLE_BUFFERS: case EGL_SAMPLES:
                match &= available >= wanted;
                break;
            case EGL_SURFACE_TYPE: case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT:
                match &= (available & wanted) == wanted;
                break;
            default:
                match &= available == wanted;
                break;
        }
    }
    *count = match && (!configs || size > 0);
    if (configs && *count) *configs = (EGLConfig)config_id;
    return EGL_TRUE;
}

EGLBoolean eglGetConfigs(EGLDisplay display, EGLConfig* configs, EGLint size, EGLint* count) {
    return eglChooseConfig(display, NULL, configs, size, count);
}

EGLContext eglCreateContext(EGLDisplay display, EGLConfig config, EGLContext share,
                            const EGLint* attrs) {
    if (!valid_display(display) || !valid_config(config)) return EGL_NO_CONTEXT;
    if (!attrs || attrs[0] != EGL_CONTEXT_CLIENT_VERSION || attrs[1] != 2 || attrs[2] != EGL_NONE) {
        fail(EGL_BAD_MATCH);
        return EGL_NO_CONTEXT;
    }
    if (share && context((uintptr_t)share) < 0) { fail(EGL_BAD_CONTEXT); return EGL_NO_CONTEXT; }
    int slot = context(0);
    if (slot < 0) { fail(EGL_BAD_ALLOC); return EGL_NO_CONTEXT; }
    uint32_t args[] = {(uintptr_t)share}, id;
    if (!command(FROND_GPU_CREATE_CONTEXT, args, 1, &id, 4)) return EGL_NO_CONTEXT;
    contexts[slot].id = id;
    return (EGLContext)(uintptr_t)id;
}

EGLBoolean eglDestroyContext(EGLDisplay display, EGLContext handle) {
    if (!valid_display(display)) return EGL_FALSE;
    const int slot = handle ? context((uintptr_t)handle) : -1;
    if (slot < 0) return fail(EGL_BAD_CONTEXT);
    const uint32_t args[] = {(uintptr_t)handle};
    if (!command(FROND_GPU_DESTROY_CONTEXT, args, 1, NULL, 0)) return EGL_FALSE;
    if ((uintptr_t)handle == current_context) contexts[slot].destroyed = EGL_TRUE;
    else {
        frond_gpu_forget_context(contexts[slot].id);
        contexts[slot].id = 0;
    }
    return EGL_TRUE;
}

static EGLSurface make_surface(EGLDisplay display, EGLConfig config, unsigned kind, Drawable drawable,
                               const EGLint* attrs) {
    if (!valid_display(display) || !valid_config(config)) return EGL_NO_SURFACE;
    struct Surface* slot = surface(0);
    if (!slot) { fail(EGL_BAD_ALLOC); return EGL_NO_SURFACE; }
    unsigned width = 0, height = 0, depth = 0;
    EGLint format = EGL_NO_TEXTURE;
    for (unsigned i = 0; attrs && attrs[i] != EGL_NONE; i += 2) {
        if (i >= 32) { fail(EGL_BAD_ATTRIBUTE); return EGL_NO_SURFACE; }
        switch (attrs[i]) {
            case EGL_WIDTH: if (kind == pbuffer_surface) { width = attrs[i + 1]; continue; } break;
            case EGL_HEIGHT: if (kind == pbuffer_surface) { height = attrs[i + 1]; continue; } break;
            case EGL_TEXTURE_FORMAT:
                if (kind == pixmap_surface && (attrs[i + 1] == EGL_TEXTURE_RGB ||
                                               attrs[i + 1] == EGL_TEXTURE_RGBA ||
                                               attrs[i + 1] == EGL_NO_TEXTURE)) {
                    format = attrs[i + 1];
                    continue;
                }
                break;
            case EGL_TEXTURE_TARGET:
                if (kind == pixmap_surface && (attrs[i + 1] == EGL_TEXTURE_2D || attrs[i + 1] == EGL_NO_TEXTURE))
                    continue;
                break;
            case EGL_MIPMAP_TEXTURE:
                if (kind == pixmap_surface && attrs[i + 1] == EGL_FALSE) continue;
                break;
        }
        fail(EGL_BAD_ATTRIBUTE);
        return EGL_NO_SURFACE;
    }
    if (kind != pbuffer_surface) {
        Window root;
        int x, y;
        unsigned border;
        if (!x11 || !drawable || !XGetGeometry(x11, drawable, &root, &x, &y, &width, &height, &border, &depth)) {
            fail(kind == window_surface ? EGL_BAD_NATIVE_WINDOW : EGL_BAD_NATIVE_PIXMAP);
            return EGL_NO_SURFACE;
        }
    }
    if (!width || !height || width > max_dimension || height > max_dimension) {
        fail(EGL_BAD_ALLOC);
        return EGL_NO_SURFACE;
    }
    uint32_t id = 0;
    if (kind == pixmap_surface) {
        /* Pixmap imports use XGetImage and need no host draw surface. */
        static __thread uint32_t next_pixmap = 0x80000000u;
        if (next_pixmap == UINT32_MAX) { fail(EGL_BAD_ALLOC); return EGL_NO_SURFACE; }
        id = next_pixmap++;
    } else {
        const uint32_t args[] = {width, height};
        if (!command(FROND_GPU_CREATE_SURFACE, args, 2, &id, 4)) return EGL_NO_SURFACE;
    }
    *slot = (struct Surface){id, kind, width, height, depth, drawable, NULL, EGL_FALSE, EGL_FALSE, format};
    return (EGLSurface)(uintptr_t)id;
}

EGLSurface eglCreateWindowSurface(EGLDisplay display, EGLConfig config, EGLNativeWindowType window,
                                  const EGLint* attrs) {
    return make_surface(display, config, window_surface, (Drawable)window, attrs);
}

EGLSurface eglCreatePixmapSurface(EGLDisplay display, EGLConfig config, EGLNativePixmapType pixmap,
                                  const EGLint* attrs) {
    return make_surface(display, config, pixmap_surface, (Drawable)pixmap, attrs);
}

EGLSurface eglCreatePbufferSurface(EGLDisplay display, EGLConfig config, const EGLint* attrs) {
    return make_surface(display, config, pbuffer_surface, 0, attrs);
}

EGLBoolean eglDestroySurface(EGLDisplay display, EGLSurface handle) {
    if (!valid_display(display)) return EGL_FALSE;
    struct Surface* slot = handle ? surface((uintptr_t)handle) : NULL;
    if (!slot || slot->destroyed) return fail(EGL_BAD_SURFACE);
    const uint32_t args[] = {slot->id};
    if (slot->kind != pixmap_surface && !command(FROND_GPU_DESTROY_SURFACE, args, 1, NULL, 0)) return EGL_FALSE;
    if (slot->id == current_draw || slot->id == current_read) slot->destroyed = EGL_TRUE;
    else {
        if (slot->gc) XFreeGC(x11, slot->gc);
        *slot = (struct Surface){0};
    }
    return EGL_TRUE;
}

EGLBoolean eglMakeCurrent(EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext handle) {
    if (!valid_display(display)) return EGL_FALSE;
    if (handle && context((uintptr_t)handle) < 0) return fail(EGL_BAD_CONTEXT);
    struct Surface* dst = draw ? surface((uintptr_t)draw) : NULL;
    struct Surface* src = read ? surface((uintptr_t)read) : NULL;
    if ((draw && (!dst || dst->destroyed)) || (read && (!src || src->destroyed))) return fail(EGL_BAD_SURFACE);
    if ((dst && dst->kind == pixmap_surface) || (src && src->kind == pixmap_surface)) return fail(EGL_BAD_MATCH);
    const uint32_t args[] = {(uintptr_t)handle, (uintptr_t)draw, (uintptr_t)read};
    if (!command(FROND_GPU_MAKE_CURRENT, args, 3, NULL, 0)) return EGL_FALSE;
    frond_gpu_select_context((uintptr_t)handle);
    current_context = (uintptr_t)handle;
    current_draw = (uintptr_t)draw;
    current_read = (uintptr_t)read;
    for (unsigned i = 0; i < max_objects; ++i) {
        if (contexts[i].destroyed && contexts[i].id != current_context) {
            frond_gpu_forget_context(contexts[i].id);
            contexts[i].id = 0;
            contexts[i].destroyed = EGL_FALSE;
        }
        struct Surface* old = &surfaces[i];
        if (old->destroyed && old->id != current_draw && old->id != current_read) {
            if (old->gc) XFreeGC(x11, old->gc);
            *old = (struct Surface){0};
        }
    }
    return EGL_TRUE;
}

EGLBoolean eglQuerySurface(EGLDisplay display, EGLSurface handle, EGLint key, EGLint* value) {
    if (!valid_display(display)) return EGL_FALSE;
    struct Surface* slot = handle ? surface((uintptr_t)handle) : NULL;
    if (!slot || slot->destroyed) return fail(EGL_BAD_SURFACE);
    if (!value) return fail(EGL_BAD_PARAMETER);
    switch (key) {
        case EGL_WIDTH: *value = slot->width; return EGL_TRUE;
        case EGL_HEIGHT: *value = slot->height; return EGL_TRUE;
        case EGL_CONFIG_ID: *value = config_id; return EGL_TRUE;
        default: return fail(EGL_BAD_ATTRIBUTE);
    }
}

EGLBoolean eglSwapBuffers(EGLDisplay display, EGLSurface handle) {
    if (!valid_display(display)) return EGL_FALSE;
    struct Surface* slot = handle ? surface((uintptr_t)handle) : NULL;
    if (!slot || slot->destroyed) return fail(EGL_BAD_SURFACE);
    if (slot->kind != window_surface || !current_context || current_draw != slot->id) return fail(EGL_BAD_MATCH);
    const unsigned width = slot->width, height = slot->height;
    uint8_t* pixels = malloc(width * height * 4);
    if (!pixels) return fail(EGL_BAD_ALLOC);
    const uint32_t args[] = {slot->id};
    if (!command(FROND_GPU_PRESENT, args, 1, pixels, width * height * 4)) {
        free(pixels);
        return EGL_FALSE;
    }
    XWindowAttributes info;
    if (!XGetWindowAttributes(x11, slot->drawable, &info)) {
        free(pixels);
        return fail(EGL_BAD_NATIVE_WINDOW);
    }
    XImage* image = XCreateImage(x11, info.visual, info.depth, ZPixmap, 0, NULL, width, height, 32, 0);
    if (!image) { free(pixels); return fail(EGL_BAD_ALLOC); }
    image->data = malloc((size_t)image->bytes_per_line * height);
    if (!image->data) { XDestroyImage(image); free(pixels); return fail(EGL_BAD_ALLOC); }
    const unsigned long rmask = image->red_mask, gmask = image->green_mask, bmask = image->blue_mask;
    for (unsigned y = 0; y < height; ++y) {
        const uint8_t* row = pixels + (height - y - 1) * width * 4;
        for (unsigned x = 0; x < width; ++x, row += 4) {
            const unsigned long red = rmask ? (row[0] * (rmask / (rmask & -rmask)) / 255) * (rmask & -rmask) : 0;
            const unsigned long green = gmask ? (row[1] * (gmask / (gmask & -gmask)) / 255) * (gmask & -gmask) : 0;
            const unsigned long blue = bmask ? (row[2] * (bmask / (bmask & -bmask)) / 255) * (bmask & -bmask) : 0;
            XPutPixel(image, x, y, red | green | blue);
        }
    }
    free(pixels);
    if (!slot->gc) slot->gc = XCreateGC(x11, slot->drawable, 0, NULL);
    if (!slot->gc) { XDestroyImage(image); return fail(EGL_BAD_ALLOC); }
    XPutImage(x11, slot->drawable, slot->gc, image, 0, 0, 0, 0, width, height);
    XDestroyImage(image);
    XFlush(x11);
    return EGL_TRUE;
}

static uint8_t component(unsigned long pixel, unsigned long mask) {
    if (!mask) return 0;
    const unsigned long bit = mask & -mask;
    return ((pixel & mask) / bit * 255 + (mask / bit) / 2) / (mask / bit);
}

EGLBoolean eglBindTexImage(EGLDisplay display, EGLSurface handle, EGLint buffer) {
    if (!valid_display(display)) return EGL_FALSE;
    struct Surface* slot = handle ? surface((uintptr_t)handle) : NULL;
    if (!slot || slot->destroyed) return fail(EGL_BAD_SURFACE);
    if (slot->kind != pixmap_surface || buffer != EGL_BACK_BUFFER || !current_context ||
        slot->texture_format == EGL_NO_TEXTURE) return fail(EGL_BAD_MATCH);
    if (slot->bound) return fail(EGL_BAD_ACCESS);
    const unsigned width = slot->width, height = slot->height;
    XImage* image = XGetImage(x11, slot->drawable, 0, 0, width, height, AllPlanes, ZPixmap);
    if (!image) return fail(EGL_BAD_NATIVE_PIXMAP);
    uint8_t* pixels = malloc(width * height * 4);
    if (!pixels) { XDestroyImage(image); return fail(EGL_BAD_ALLOC); }
    unsigned long rmask = image->red_mask, gmask = image->green_mask, bmask = image->blue_mask;
    if (!rmask && !gmask && !bmask) {
        rmask = slot->depth == 16 ? 0xf800 : 0xff0000;
        gmask = slot->depth == 16 ? 0x07e0 : 0x00ff00;
        bmask = slot->depth == 16 ? 0x001f : 0x0000ff;
    }
    const unsigned long amask = slot->depth == 32 && slot->texture_format == EGL_TEXTURE_RGBA ? 0xffffffffu & ~(rmask | gmask | bmask) : 0;
    for (unsigned y = 0; y < height; ++y) {
        uint8_t* row = pixels + y * width * 4;
        for (unsigned x = 0; x < width; ++x, row += 4) {
            const unsigned long pixel = XGetPixel(image, x, y);
            row[0] = component(pixel, rmask);
            row[1] = component(pixel, gmask);
            row[2] = component(pixel, bmask);
            row[3] = amask ? component(pixel, amask) : 255;
        }
    }
    XDestroyImage(image);
    GLint old = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &old);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glPixelStorei(GL_UNPACK_ALIGNMENT, old);
    free(pixels);
    if (glGetError() != GL_NO_ERROR) return fail(EGL_BAD_MATCH);
    slot->bound = EGL_TRUE;
    return EGL_TRUE;
}

EGLBoolean eglReleaseTexImage(EGLDisplay display, EGLSurface handle, EGLint buffer) {
    if (!valid_display(display)) return EGL_FALSE;
    struct Surface* slot = handle ? surface((uintptr_t)handle) : NULL;
    if (!slot || slot->destroyed) return fail(EGL_BAD_SURFACE);
    if (slot->kind != pixmap_surface || buffer != EGL_BACK_BUFFER) return fail(EGL_BAD_MATCH);
    if (!slot->bound) return fail(EGL_BAD_SURFACE);
    slot->bound = EGL_FALSE;
    return EGL_TRUE;
}

EGLBoolean eglWaitGL(void) {
    return !current_context || command(FROND_GPU_glFinish, NULL, 0, NULL, 0);
}

EGLBoolean eglWaitClient(void) { return eglWaitGL(); }

EGLContext eglGetCurrentContext(void) { return (EGLContext)current_context; }
EGLDisplay eglGetCurrentDisplay(void) { return current_context ? (EGLDisplay)display_id : EGL_NO_DISPLAY; }

EGLSurface eglGetCurrentSurface(EGLint which) {
    if (which == EGL_DRAW) return (EGLSurface)current_draw;
    if (which == EGL_READ) return (EGLSurface)current_read;
    fail(EGL_BAD_PARAMETER);
    return EGL_NO_SURFACE;
}

__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char* name) {
    (void)name;
    return NULL;
}
