#ifdef __linux__

#define _GNU_SOURCE
#include "linux.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

// Weak so headless builds/tests link without linux_window.c.
__attribute__((weak)) void *nkw_display(void);
__attribute__((weak)) void *nkw_surface(void);
__attribute__((weak)) void *nkw_symbol(const char *name);

// Constants shared with pkg/mac/gpu.blood
enum {
    NK_PX_COVERAGE = 0,
    NK_PX_COLOR = 1,
    NK_PX_SUMS = 2,
};

enum {
    NK_DRAW_OVER = 0,
    NK_DRAW_ADD = 1,
    NK_DRAW_MAX = 2,
    NK_DRAW_REPLACE = 3,
};

#ifndef EGL_PLATFORM_WAYLAND_KHR
#define EGL_PLATFORM_WAYLAND_KHR 0x31D8
#endif
#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif
#ifndef EGL_PLATFORM_DEVICE_EXT
#define EGL_PLATFORM_DEVICE_EXT 0x313F
#endif
#ifndef GL_TEXTURE_BORDER_COLOR_EXT
#define GL_TEXTURE_BORDER_COLOR_EXT 0x1004
#endif
#ifndef GL_CLAMP_TO_BORDER_EXT
#define GL_CLAMP_TO_BORDER_EXT 0x812D
#endif
#ifndef GL_TIME_ELAPSED_EXT
#define GL_TIME_ELAPSED_EXT 0x88BF
#endif
#ifndef GL_QUERY_RESULT_EXT
#define GL_QUERY_RESULT_EXT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE_EXT
#define GL_QUERY_RESULT_AVAILABLE_EXT 0x8867
#endif

// ---- Dynamically loaded EGL / GLES / wayland-egl ----------------------------

typedef struct {
    int loaded;
    int ok;
    void *egl_lib;
    void *gles_lib;
    void *wl_egl_lib;

    // EGL core
    EGLDisplay (*eglGetDisplay)(EGLNativeDisplayType);
    EGLBoolean (*eglInitialize)(EGLDisplay, EGLint *, EGLint *);
    EGLBoolean (*eglTerminate)(EGLDisplay);
    EGLBoolean (*eglBindAPI)(EGLenum);
    EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    EGLBoolean (*eglDestroyContext)(EGLDisplay, EGLContext);
    EGLSurface (*eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
    EGLSurface (*eglCreateWindowSurface)(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint *);
    EGLBoolean (*eglDestroySurface)(EGLDisplay, EGLSurface);
    EGLBoolean (*eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLBoolean (*eglSwapBuffers)(EGLDisplay, EGLSurface);
    EGLBoolean (*eglSwapInterval)(EGLDisplay, EGLint);
    const char *(*eglQueryString)(EGLDisplay, EGLint);
    EGLint (*eglGetError)(void);
    __eglMustCastToProperFunctionPointerType (*eglGetProcAddress)(const char *);

    // EGL extensions
    EGLDisplay (*eglGetPlatformDisplayEXT)(EGLenum, void *, const EGLint *);
    EGLBoolean (*eglQueryDevicesEXT)(EGLint, EGLDeviceEXT *, EGLint *);
    const char *(*eglQueryDeviceStringEXT)(EGLDeviceEXT, EGLint);

    // wayland-egl
    void *(*wl_egl_window_create)(void *surface, int w, int h);
    void (*wl_egl_window_destroy)(void *win);
    void (*wl_egl_window_resize)(void *win, int w, int h, int dx, int dy);

    // GLES 3.1
    const GLubyte *(*glGetString)(GLenum);
    const GLubyte *(*glGetStringi)(GLenum, GLuint);
    void (*glGetIntegerv)(GLenum, GLint *);
    GLenum (*glGetError)(void);
    void (*glFlush)(void);
    void (*glFinish)(void);
    void (*glPixelStorei)(GLenum, GLint);
    void (*glViewport)(GLint, GLint, GLsizei, GLsizei);
    void (*glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*glClear)(GLbitfield);
    void (*glEnable)(GLenum);
    void (*glDisable)(GLenum);
    void (*glBlendFunc)(GLenum, GLenum);
    void (*glBlendEquation)(GLenum);
    void (*glColorMask)(GLboolean, GLboolean, GLboolean, GLboolean);

    void (*glGenTextures)(GLsizei, GLuint *);
    void (*glDeleteTextures)(GLsizei, const GLuint *);
    void (*glBindTexture)(GLenum, GLuint);
    void (*glActiveTexture)(GLenum);
    void (*glTexStorage2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
    void (*glTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
    void (*glTexParameteri)(GLenum, GLenum, GLint);
    void (*glGenerateMipmap)(GLenum);

    void (*glGenSamplers)(GLsizei, GLuint *);
    void (*glDeleteSamplers)(GLsizei, const GLuint *);
    void (*glBindSampler)(GLuint, GLuint);
    void (*glSamplerParameteri)(GLuint, GLenum, GLint);
    void (*glSamplerParameterfv)(GLuint, GLenum, const GLfloat *);

    void (*glGenBuffers)(GLsizei, GLuint *);
    void (*glDeleteBuffers)(GLsizei, const GLuint *);
    void (*glBindBuffer)(GLenum, GLuint);
    void (*glBindBufferRange)(GLenum, GLuint, GLuint, GLintptr, GLsizeiptr);
    void (*glBufferData)(GLenum, GLsizeiptr, const void *, GLenum);
    void (*glBufferSubData)(GLenum, GLintptr, GLsizeiptr, const void *);

    void (*glGenFramebuffers)(GLsizei, GLuint *);
    void (*glDeleteFramebuffers)(GLsizei, const GLuint *);
    void (*glBindFramebuffer)(GLenum, GLuint);
    void (*glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum (*glCheckFramebufferStatus)(GLenum);
    void (*glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    void (*glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);

    void (*glGenVertexArrays)(GLsizei, GLuint *);
    void (*glDeleteVertexArrays)(GLsizei, const GLuint *);
    void (*glBindVertexArray)(GLuint);
    void (*glDrawArraysInstanced)(GLenum, GLint, GLsizei, GLsizei);
    void (*glDrawArrays)(GLenum, GLint, GLsizei);

    GLuint (*glCreateShader)(GLenum);
    void (*glDeleteShader)(GLuint);
    void (*glShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
    void (*glCompileShader)(GLuint);
    void (*glGetShaderiv)(GLuint, GLenum, GLint *);
    void (*glGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);

    GLuint (*glCreateProgram)(void);
    void (*glDeleteProgram)(GLuint);
    void (*glAttachShader)(GLuint, GLuint);
    void (*glDetachShader)(GLuint, GLuint);
    void (*glLinkProgram)(GLuint);
    void (*glGetProgramiv)(GLuint, GLenum, GLint *);
    void (*glGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
    void (*glUseProgram)(GLuint);
    GLint (*glGetUniformLocation)(GLuint, const GLchar *);
    void (*glUniform1ui)(GLint, GLuint);

    GLsync (*glFenceSync)(GLenum, GLbitfield);
    void (*glDeleteSync)(GLsync);
    GLenum (*glClientWaitSync)(GLsync, GLbitfield, GLuint64);
    void (*glWaitSync)(GLsync, GLbitfield, GLuint64);

    // Optional GL_EXT_disjoint_timer_query
    void (*glGenQueriesEXT)(GLsizei, GLuint *);
    void (*glDeleteQueriesEXT)(GLsizei, const GLuint *);
    void (*glBeginQueryEXT)(GLenum, GLuint);
    void (*glEndQueryEXT)(GLenum);
    void (*glGetQueryObjectui64vEXT)(GLuint, GLenum, GLuint64 *);
} GLAPI;

static pthread_mutex_t g_api_lock = PTHREAD_MUTEX_INITIALIZER;
static GLAPI g_api;

static void *sym_egl(const char *name) {
    void *p = dlsym(g_api.egl_lib, name);
    if (!p && g_api.eglGetProcAddress) p = (void *)g_api.eglGetProcAddress(name);
    return p;
}

static void *sym_gl(const char *name) {
    void *p = g_api.eglGetProcAddress ? (void *)g_api.eglGetProcAddress(name) : NULL;
    if (!p) p = dlsym(g_api.gles_lib, name);
    return p;
}

static int load_api(void) {
    pthread_mutex_lock(&g_api_lock);
    if (g_api.loaded) {
        int ok = g_api.ok;
        pthread_mutex_unlock(&g_api_lock);
        return ok;
    }
    g_api.loaded = 1;
    g_api.egl_lib = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!g_api.egl_lib) g_api.egl_lib = dlopen("libEGL.so", RTLD_LAZY | RTLD_LOCAL);
    g_api.gles_lib = dlopen("libGLESv2.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (!g_api.gles_lib) g_api.gles_lib = dlopen("libGLESv2.so", RTLD_LAZY | RTLD_LOCAL);
    if (!g_api.egl_lib || !g_api.gles_lib) {
        pthread_mutex_unlock(&g_api_lock);
        return 0;
    }

#define LOAD_EGL(fn) do { g_api.fn = (__typeof__(g_api.fn))sym_egl(#fn); if (!g_api.fn) goto fail; } while (0)
#define LOAD_EGL_OPT(fn) do { g_api.fn = (__typeof__(g_api.fn))sym_egl(#fn); } while (0)
#define LOAD_GL(fn) do { g_api.fn = (__typeof__(g_api.fn))sym_gl(#fn); if (!g_api.fn) goto fail; } while (0)
#define LOAD_GL_OPT(fn) do { g_api.fn = (__typeof__(g_api.fn))sym_gl(#fn); } while (0)

    LOAD_EGL(eglGetProcAddress);
    LOAD_EGL(eglGetDisplay);
    LOAD_EGL(eglInitialize);
    LOAD_EGL(eglTerminate);
    LOAD_EGL(eglBindAPI);
    LOAD_EGL(eglChooseConfig);
    LOAD_EGL(eglCreateContext);
    LOAD_EGL(eglDestroyContext);
    LOAD_EGL(eglCreatePbufferSurface);
    LOAD_EGL(eglCreateWindowSurface);
    LOAD_EGL(eglDestroySurface);
    LOAD_EGL(eglMakeCurrent);
    LOAD_EGL(eglSwapBuffers);
    LOAD_EGL(eglSwapInterval);
    LOAD_EGL(eglQueryString);
    LOAD_EGL(eglGetError);
    LOAD_EGL_OPT(eglGetPlatformDisplayEXT);
    LOAD_EGL_OPT(eglQueryDevicesEXT);
    LOAD_EGL_OPT(eglQueryDeviceStringEXT);

    LOAD_GL(glGetString);
    LOAD_GL(glGetStringi);
    LOAD_GL(glGetIntegerv);
    LOAD_GL(glGetError);
    LOAD_GL(glFlush);
    LOAD_GL(glFinish);
    LOAD_GL(glPixelStorei);
    LOAD_GL(glViewport);
    LOAD_GL(glClearColor);
    LOAD_GL(glClear);
    LOAD_GL(glEnable);
    LOAD_GL(glDisable);
    LOAD_GL(glBlendFunc);
    LOAD_GL(glBlendEquation);
    LOAD_GL(glColorMask);

    LOAD_GL(glGenTextures);
    LOAD_GL(glDeleteTextures);
    LOAD_GL(glBindTexture);
    LOAD_GL(glActiveTexture);
    LOAD_GL(glTexStorage2D);
    LOAD_GL(glTexSubImage2D);
    LOAD_GL(glTexParameteri);
    LOAD_GL(glGenerateMipmap);

    LOAD_GL(glGenSamplers);
    LOAD_GL(glDeleteSamplers);
    LOAD_GL(glBindSampler);
    LOAD_GL(glSamplerParameteri);
    LOAD_GL(glSamplerParameterfv);

    LOAD_GL(glGenBuffers);
    LOAD_GL(glDeleteBuffers);
    LOAD_GL(glBindBuffer);
    LOAD_GL(glBindBufferRange);
    LOAD_GL(glBufferData);
    LOAD_GL(glBufferSubData);

    LOAD_GL(glGenFramebuffers);
    LOAD_GL(glDeleteFramebuffers);
    LOAD_GL(glBindFramebuffer);
    LOAD_GL(glFramebufferTexture2D);
    LOAD_GL(glCheckFramebufferStatus);
    LOAD_GL(glBlitFramebuffer);
    LOAD_GL(glReadPixels);

    LOAD_GL(glGenVertexArrays);
    LOAD_GL(glDeleteVertexArrays);
    LOAD_GL(glBindVertexArray);
    LOAD_GL(glDrawArraysInstanced);
    LOAD_GL(glDrawArrays);

    LOAD_GL(glCreateShader);
    LOAD_GL(glDeleteShader);
    LOAD_GL(glShaderSource);
    LOAD_GL(glCompileShader);
    LOAD_GL(glGetShaderiv);
    LOAD_GL(glGetShaderInfoLog);

    LOAD_GL(glCreateProgram);
    LOAD_GL(glDeleteProgram);
    LOAD_GL(glAttachShader);
    LOAD_GL(glDetachShader);
    LOAD_GL(glLinkProgram);
    LOAD_GL(glGetProgramiv);
    LOAD_GL(glGetProgramInfoLog);
    LOAD_GL(glUseProgram);
    LOAD_GL(glGetUniformLocation);
    LOAD_GL(glUniform1ui);

    LOAD_GL(glFenceSync);
    LOAD_GL(glDeleteSync);
    LOAD_GL(glClientWaitSync);
    LOAD_GL(glWaitSync);

    LOAD_GL_OPT(glGenQueriesEXT);
    LOAD_GL_OPT(glDeleteQueriesEXT);
    LOAD_GL_OPT(glBeginQueryEXT);
    LOAD_GL_OPT(glEndQueryEXT);
    LOAD_GL_OPT(glGetQueryObjectui64vEXT);

#undef LOAD_EGL
#undef LOAD_EGL_OPT
#undef LOAD_GL
#undef LOAD_GL_OPT

    g_api.ok = 1;
    pthread_mutex_unlock(&g_api_lock);
    return 1;

fail:
    pthread_mutex_unlock(&g_api_lock);
    return 0;
}

static int load_wayland_egl(void) {
    pthread_mutex_lock(&g_api_lock);
    if (g_api.wl_egl_lib) {
        pthread_mutex_unlock(&g_api_lock);
        return g_api.wl_egl_window_create != NULL;
    }
    void *lib = dlopen("libwayland-egl.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) lib = dlopen("libwayland-egl.so", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) {
        pthread_mutex_unlock(&g_api_lock);
        return 0;
    }
    g_api.wl_egl_lib = lib;
    g_api.wl_egl_window_create = (__typeof__(g_api.wl_egl_window_create))dlsym(lib, "wl_egl_window_create");
    g_api.wl_egl_window_destroy = (__typeof__(g_api.wl_egl_window_destroy))dlsym(lib, "wl_egl_window_destroy");
    g_api.wl_egl_window_resize = (__typeof__(g_api.wl_egl_window_resize))dlsym(lib, "wl_egl_window_resize");
    int ok = g_api.wl_egl_window_create && g_api.wl_egl_window_destroy && g_api.wl_egl_window_resize;
    pthread_mutex_unlock(&g_api_lock);
    return ok;
}

// ---- Refcounted objects & 32-bit handle table -------------------------------
// Handles fit in uint32_t so nkg_drawable() can return a texture handle directly.

typedef enum {
    OBJ_DEVICE = 1,
    OBJ_QUEUE,
    OBJ_LIBRARY,
    OBJ_PIPELINE,
    OBJ_BUFFER,
    OBJ_TEXTURE,
    OBJ_COMMANDS,
    OBJ_PASS,
} ObjKind;

typedef struct SyncWrap {
    _Atomic int refs;
    GLsync sync;
    void *submit_ctx;
} SyncWrap;

typedef struct ObjHeader {
    ObjKind kind;
    _Atomic int refs;
} ObjHeader;

typedef struct DeviceObj DeviceObj;
typedef struct ThreadCtx ThreadCtx;

struct DeviceObj {
    ObjHeader h;
    _Atomic int mem_refs; // keeps struct alive until all ThreadCtxs release it
    uint64_t id;
    EGLDisplay dpy;
    int owns_dpy;
    int is_wayland;
    EGLConfig cfg;
    int needs_pbuffer;
    EGLContext root_ctx;
    uint32_t max_tex_size;
    int has_border_clamp;
    int has_timer_query;
    int ubo_align;
    int ssbo_align;
    _Atomic uint64_t allocated_bytes;
    GLuint present_prog;

    pthread_mutex_t sync_lock;
    GLsync *dead_syncs;
    size_t dead_sync_len;
    size_t dead_sync_cap;
};

struct ThreadCtx {
    DeviceObj *dev;
    uint64_t dev_id;
    EGLContext ctx;
    EGLSurface surf;
    GLuint vao;
    GLuint fbo;
    GLuint copy_src_fbo;
    GLuint copy_dst_fbo;
    GLuint small_ubo;
    size_t small_ubo_cap;
    GLuint samplers[6]; // 0:clamp, 1:sums(nearest), 2:colors(nearest), 3:repeat, 4:mirror, 5:border
    int valid;
};

typedef struct QueueObj {
    ObjHeader h;
    DeviceObj *dev;
} QueueObj;

typedef struct ShaderEntry {
    char *name;
    int is_vert;
    GLuint shader;
} ShaderEntry;

typedef struct LibObj {
    ObjHeader h;
    DeviceObj *dev;
    char *source;
    ShaderEntry *shaders;
    size_t shader_len;
    size_t shader_cap;
} LibObj;

typedef struct PipeObj {
    ObjHeader h;
    DeviceObj *dev;
    GLuint prog;
    GLint loc_base_instance;
    uint32_t format;
    uint32_t blend;
} PipeObj;

typedef struct BufObj {
    ObjHeader h;
    DeviceObj *dev;
    uint8_t *cpu_data;
    uint64_t size;
    GLuint gl_buf;
    uint64_t gl_cap;
} BufObj;

typedef struct TexObj {
    ObjHeader h;
    DeviceObj *dev;
    GLuint gl_tex;
    uint32_t format;
    uint32_t w;
    uint32_t height;
    uint32_t levels;
    uint32_t target;
    uint64_t bytes;
    pthread_mutex_t lock;
    SyncWrap *write_sync;
} TexObj;

typedef enum {
    OP_BEGIN_PASS = 1,
    OP_PIPELINE,
    OP_BUFFER,
    OP_SMALL,
    OP_TEXTURE,
    OP_QUADS,
    OP_MAKE_MIPS,
    OP_COPY_WHOLE,
} OpKind;

typedef struct CmdOp {
    OpKind kind;
    union {
        struct {
            TexObj *target;
            uint32_t clear;
            float r, g, b, a;
        } pass;
        struct {
            PipeObj *pipe;
        } pipe;
        struct {
            BufObj *buf;
            uint64_t offset;
            uint32_t slot;
        } buf;
        struct {
            uint8_t *data;
            uint32_t len;
            uint32_t slot;
        } small;
        struct {
            TexObj *tex;
            uint32_t slot;
        } tex;
        struct {
            uint32_t first;
            uint32_t count;
        } quads;
        struct {
            TexObj *tex;
        } mips;
        struct {
            TexObj *src;
            TexObj *dst;
        } copy;
    } u;
} CmdOp;

typedef struct CmdObj {
    ObjHeader h;
    QueueObj *queue;
    pthread_mutex_t lock;
    CmdOp *ops;
    size_t ops_len;
    size_t ops_cap;
    int committed;
    int state; // 0 working, 1 done, 2 failed
    SyncWrap *fence;
    GLuint timer_query;
    pthread_t submit_thread;
    int has_timer_query;
    uint64_t gpu_time_ns;
    uint64_t submit_wall_ns;
} CmdObj;

typedef struct PassObj {
    ObjHeader h;
    CmdObj *cmd;
    TexObj *target;
    uint32_t clear;
    float r, g, b, a;
    CmdOp *ops;
    size_t ops_len;
    size_t ops_cap;
    int ended;
} PassObj;

static pthread_mutex_t g_handle_lock = PTHREAD_MUTEX_INITIALIZER;
static ObjHeader **g_handles = NULL;
static uint32_t g_handle_cap = 0;
static _Atomic uint64_t g_next_dev_id = 1;

static uint32_t handle_alloc(ObjHeader *obj) {
    pthread_mutex_lock(&g_handle_lock);
    for (uint32_t i = 1; i < g_handle_cap; i++) {
        if (!g_handles[i]) {
            g_handles[i] = obj;
            pthread_mutex_unlock(&g_handle_lock);
            return i;
        }
    }
    uint32_t new_cap = g_handle_cap ? g_handle_cap * 2 : 256;
    if (new_cap >= 0x7FFFFFFFu) {
        pthread_mutex_unlock(&g_handle_lock);
        return 0;
    }
    ObjHeader **arr = (ObjHeader **)realloc(g_handles, (size_t)new_cap * sizeof(ObjHeader *));
    if (!arr) {
        pthread_mutex_unlock(&g_handle_lock);
        return 0;
    }
    uint32_t old = g_handle_cap ? g_handle_cap : 1;
    memset(arr + old, 0, (size_t)(new_cap - old) * sizeof(ObjHeader *));
    arr[0] = NULL;
    g_handles = arr;
    g_handle_cap = new_cap;
    g_handles[old] = obj;
    pthread_mutex_unlock(&g_handle_lock);
    return old;
}

static ObjHeader *handle_retain(uint64_t h, ObjKind want) {
    if (h == 0 || h >= 0x80000000ull) return NULL;
    pthread_mutex_lock(&g_handle_lock);
    ObjHeader *obj = (h < g_handle_cap) ? g_handles[h] : NULL;
    if (obj && (want == 0 || obj->kind == want)) {
        atomic_fetch_add(&obj->refs, 1);
    } else {
        obj = NULL;
    }
    pthread_mutex_unlock(&g_handle_lock);
    return obj;
}

static ObjHeader *handle_take(uint64_t h) {
    if (h == 0 || h >= 0x80000000ull) return NULL;
    pthread_mutex_lock(&g_handle_lock);
    ObjHeader *obj = (h < g_handle_cap) ? g_handles[h] : NULL;
    if (obj) g_handles[h] = NULL;
    pthread_mutex_unlock(&g_handle_lock);
    return obj;
}

static void obj_retain(ObjHeader *obj) {
    if (obj) atomic_fetch_add(&obj->refs, 1);
}

static void obj_unref(ObjHeader *obj);
static ThreadCtx *ensure_ctx(DeviceObj *dev);
static void destroy_tctx(ThreadCtx *tc);
static void dev_mem_unref(DeviceObj *dev);
static void flush_dead_syncs(DeviceObj *dev);

static pthread_key_t g_tctx_key;
static pthread_once_t g_tctx_once = PTHREAD_ONCE_INIT;

static void tctx_destructor(void *ptr) {
    ThreadCtx *tc = (ThreadCtx *)ptr;
    if (tc) {
        DeviceObj *dev = tc->dev;
        destroy_tctx(tc);
        free(tc);
        if (dev) dev_mem_unref(dev);
    }
}

static void tctx_init_key(void) {
    pthread_key_create(&g_tctx_key, tctx_destructor);
}

static uint64_t now_ns_monotonic(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void sync_retain(SyncWrap *s) {
    if (s) atomic_fetch_add(&s->refs, 1);
}

static void sync_unref(DeviceObj *dev, SyncWrap *s) {
    if (!s) return;
    if (atomic_fetch_sub(&s->refs, 1) != 1) return;
    if (s->sync) {
        pthread_once(&g_tctx_once, tctx_init_key);
        ThreadCtx *tc = (ThreadCtx *)pthread_getspecific(g_tctx_key);
        if (tc && tc->dev == dev && tc->valid) {
            g_api.glDeleteSync(s->sync);
        } else {
            pthread_mutex_lock(&dev->sync_lock);
            if (dev->dead_sync_len == dev->dead_sync_cap) {
                size_t nc = dev->dead_sync_cap ? dev->dead_sync_cap * 2 : 16;
                GLsync *arr = (GLsync *)realloc(dev->dead_syncs, nc * sizeof(GLsync));
                if (arr) {
                    dev->dead_syncs = arr;
                    dev->dead_sync_cap = nc;
                }
            }
            if (dev->dead_sync_len < dev->dead_sync_cap) {
                dev->dead_syncs[dev->dead_sync_len++] = s->sync;
            }
            pthread_mutex_unlock(&dev->sync_lock);
        }
    }
    free(s);
}

static void flush_dead_syncs(DeviceObj *dev) {
    GLsync *list = NULL;
    size_t n = 0;
    pthread_mutex_lock(&dev->sync_lock);
    if (dev->dead_sync_len > 0) {
        list = dev->dead_syncs;
        n = dev->dead_sync_len;
        dev->dead_syncs = NULL;
        dev->dead_sync_len = 0;
        dev->dead_sync_cap = 0;
    }
    pthread_mutex_unlock(&dev->sync_lock);
    for (size_t i = 0; i < n; i++) g_api.glDeleteSync(list[i]);
    free(list);
}

static void wait_tex_sync(ThreadCtx *tc, TexObj *tex) {
    pthread_mutex_lock(&tex->lock);
    SyncWrap *s = tex->write_sync;
    if (s) sync_retain(s);
    pthread_mutex_unlock(&tex->lock);
    if (s && s->sync && s->submit_ctx != tc) {
        g_api.glWaitSync(s->sync, 0, GL_TIMEOUT_IGNORED);
    }
    sync_unref(tc->dev, s);
}

static void set_tex_sync(TexObj *tex, SyncWrap *s) {
    if (s) sync_retain(s);
    pthread_mutex_lock(&tex->lock);
    SyncWrap *old = tex->write_sync;
    tex->write_sync = s;
    pthread_mutex_unlock(&tex->lock);
    sync_unref(tex->dev, old);
}

// ---- EGLDisplay tracking & software renderer detection ----------------------

static int contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle) return 0;
    size_t nlen = strlen(needle);
    if (nlen == 0) return 1;
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return 1;
    }
    return 0;
}

static int ext_in_list(const char *exts, const char *name) {
    if (!exts || !name) return 0;
    size_t nlen = strlen(name);
    const char *p = exts;
    while (*p) {
        while (*p == ' ') p++;
        const char *end = p;
        while (*end && *end != ' ') end++;
        if ((size_t)(end - p) == nlen && memcmp(p, name, nlen) == 0) return 1;
        p = end;
    }
    return 0;
}

static int has_gl_ext(const char *name) {
    GLint n = 0;
    g_api.glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++) {
        const char *e = (const char *)g_api.glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && strcmp(e, name) == 0) return 1;
    }
    return 0;
}

static int is_software_renderer(const char *renderer) {
    if (!renderer) return 0;
    return contains_ci(renderer, "llvmpipe") ||
           contains_ci(renderer, "softpipe") ||
           contains_ci(renderer, "swrast") ||
           contains_ci(renderer, "lavapipe") ||
           contains_ci(renderer, "swiftshader") ||
           contains_ci(renderer, "subzero");
}

static int allow_software_env(void) {
    const char *env = getenv("NAPKIN_GPU");
    return env && strcmp(env, "software") == 0;
}

static int parse_gles_version(const char *ver, int *out_maj, int *out_min) {
    *out_maj = 0;
    *out_min = 0;
    if (!ver) return 0;
    const char *p = strstr(ver, "OpenGL ES ");
    p = p ? p + 10 : ver;
    while (*p && !isdigit((unsigned char)*p)) p++;
    if (sscanf(p, "%d.%d", out_maj, out_min) == 2) return 1;
    return 0;
}

// Track active EGLDisplays so eglTerminate is only called when no device uses it.
typedef struct DpyRef {
    EGLDisplay dpy;
    int refs;
} DpyRef;
static pthread_mutex_t g_dpy_lock = PTHREAD_MUTEX_INITIALIZER;
static DpyRef *g_dpys = NULL;
static size_t g_dpy_len = 0;
static size_t g_dpy_cap = 0;

static void dpy_ref(EGLDisplay dpy) {
    pthread_mutex_lock(&g_dpy_lock);
    for (size_t i = 0; i < g_dpy_len; i++) {
        if (g_dpys[i].dpy == dpy) {
            g_dpys[i].refs++;
            pthread_mutex_unlock(&g_dpy_lock);
            return;
        }
    }
    if (g_dpy_len == g_dpy_cap) {
        size_t nc = g_dpy_cap ? g_dpy_cap * 2 : 8;
        DpyRef *arr = (DpyRef *)realloc(g_dpys, nc * sizeof(DpyRef));
        if (arr) {
            g_dpys = arr;
            g_dpy_cap = nc;
        }
    }
    if (g_dpy_len < g_dpy_cap) {
        g_dpys[g_dpy_len++] = (DpyRef){ dpy, 1 };
    }
    pthread_mutex_unlock(&g_dpy_lock);
}

static void dpy_unref(EGLDisplay dpy) {
    int do_term = 0;
    pthread_mutex_lock(&g_dpy_lock);
    for (size_t i = 0; i < g_dpy_len; i++) {
        if (g_dpys[i].dpy == dpy) {
            g_dpys[i].refs--;
            if (g_dpys[i].refs <= 0) {
                do_term = 1;
                g_dpys[i] = g_dpys[--g_dpy_len];
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_dpy_lock);
    if (do_term && dpy != EGL_NO_DISPLAY) g_api.eglTerminate(dpy);
}

// ---- Thread-local shared GL context -----------------------------------------

static void setup_samplers(GLuint samplers[6], int has_border_clamp) {
    g_api.glGenSamplers(6, samplers);
    // 0: clamp_to_edge linear+mipmap
    g_api.glSamplerParameteri(samplers[0], GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    g_api.glSamplerParameteri(samplers[0], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_api.glSamplerParameteri(samplers[0], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g_api.glSamplerParameteri(samplers[0], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // 1: sums nearest
    g_api.glSamplerParameteri(samplers[1], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    g_api.glSamplerParameteri(samplers[1], GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    g_api.glSamplerParameteri(samplers[1], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g_api.glSamplerParameteri(samplers[1], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // 2: colors nearest
    g_api.glSamplerParameteri(samplers[2], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    g_api.glSamplerParameteri(samplers[2], GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    g_api.glSamplerParameteri(samplers[2], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g_api.glSamplerParameteri(samplers[2], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // 3: repeat linear+mipmap
    g_api.glSamplerParameteri(samplers[3], GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    g_api.glSamplerParameteri(samplers[3], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_api.glSamplerParameteri(samplers[3], GL_TEXTURE_WRAP_S, GL_REPEAT);
    g_api.glSamplerParameteri(samplers[3], GL_TEXTURE_WRAP_T, GL_REPEAT);
    // 4: mirrored repeat linear+mipmap
    g_api.glSamplerParameteri(samplers[4], GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    g_api.glSamplerParameteri(samplers[4], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_api.glSamplerParameteri(samplers[4], GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
    g_api.glSamplerParameteri(samplers[4], GL_TEXTURE_WRAP_T, GL_MIRRORED_REPEAT);
    // 5: clamp_to_border (0,0,0,0) when supported, else clamp_to_edge (shader fades)
    g_api.glSamplerParameteri(samplers[5], GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    g_api.glSamplerParameteri(samplers[5], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (has_border_clamp) {
        static const GLfloat zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        g_api.glSamplerParameteri(samplers[5], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER_EXT);
        g_api.glSamplerParameteri(samplers[5], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER_EXT);
        g_api.glSamplerParameterfv(samplers[5], GL_TEXTURE_BORDER_COLOR_EXT, zero);
    } else {
        g_api.glSamplerParameteri(samplers[5], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g_api.glSamplerParameteri(samplers[5], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
}

static void destroy_tctx(ThreadCtx *tc) {
    if (!tc || !tc->dev || tc->ctx == EGL_NO_CONTEXT) return;
    DeviceObj *dev = tc->dev;
    if (g_api.eglMakeCurrent(dev->dpy, tc->surf, tc->surf, tc->ctx)) {
        flush_dead_syncs(dev);
        if (tc->vao) g_api.glDeleteVertexArrays(1, &tc->vao);
        if (tc->fbo) g_api.glDeleteFramebuffers(1, &tc->fbo);
        if (tc->copy_src_fbo) g_api.glDeleteFramebuffers(1, &tc->copy_src_fbo);
        if (tc->copy_dst_fbo) g_api.glDeleteFramebuffers(1, &tc->copy_dst_fbo);
        if (tc->small_ubo) g_api.glDeleteBuffers(1, &tc->small_ubo);
        if (tc->samplers[0]) g_api.glDeleteSamplers(6, tc->samplers);
    }
    g_api.eglMakeCurrent(dev->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    g_api.eglDestroyContext(dev->dpy, tc->ctx);
    if (tc->surf != EGL_NO_SURFACE) g_api.eglDestroySurface(dev->dpy, tc->surf);
    tc->ctx = EGL_NO_CONTEXT;
    tc->surf = EGL_NO_SURFACE;
    tc->valid = 0;
}

static ThreadCtx *ensure_ctx(DeviceObj *dev) {
    if (!dev) return NULL;
    pthread_once(&g_tctx_once, tctx_init_key);
    ThreadCtx *tc = (ThreadCtx *)pthread_getspecific(g_tctx_key);
    if (tc && tc->dev == dev && tc->valid) {
        g_api.eglMakeCurrent(dev->dpy, tc->surf, tc->surf, tc->ctx);
        flush_dead_syncs(dev);
        return tc;
    }
    if (tc) {
        DeviceObj *old = tc->dev;
        destroy_tctx(tc);
        free(tc);
        pthread_setspecific(g_tctx_key, NULL);
        if (old) dev_mem_unref(old);
    }

    static const EGLint ctx_attr[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 1,
        EGL_NONE,
    };
    g_api.eglBindAPI(EGL_OPENGL_ES_API);
    EGLContext ctx = g_api.eglCreateContext(dev->dpy, dev->cfg, dev->root_ctx, ctx_attr);
    if (ctx == EGL_NO_CONTEXT) return NULL;

    EGLSurface surf = EGL_NO_SURFACE;
    if (dev->needs_pbuffer) {
        static const EGLint pb_attr[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
        surf = g_api.eglCreatePbufferSurface(dev->dpy, dev->cfg, pb_attr);
        if (surf == EGL_NO_SURFACE) {
            g_api.eglDestroyContext(dev->dpy, ctx);
            return NULL;
        }
    }
    if (!g_api.eglMakeCurrent(dev->dpy, surf, surf, ctx)) {
        if (surf != EGL_NO_SURFACE) g_api.eglDestroySurface(dev->dpy, surf);
        g_api.eglDestroyContext(dev->dpy, ctx);
        return NULL;
    }

    tc = (ThreadCtx *)calloc(1, sizeof(ThreadCtx));
    if (!tc) {
        g_api.eglMakeCurrent(dev->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surf != EGL_NO_SURFACE) g_api.eglDestroySurface(dev->dpy, surf);
        g_api.eglDestroyContext(dev->dpy, ctx);
        return NULL;
    }
    tc->dev = dev;
    tc->dev_id = dev->id;
    tc->ctx = ctx;
    tc->surf = surf;
    tc->valid = 1;
    atomic_fetch_add(&dev->mem_refs, 1);

    g_api.glGenVertexArrays(1, &tc->vao);
    g_api.glGenFramebuffers(1, &tc->fbo);
    g_api.glGenFramebuffers(1, &tc->copy_src_fbo);
    g_api.glGenFramebuffers(1, &tc->copy_dst_fbo);
    setup_samplers(tc->samplers, dev->has_border_clamp);
    g_api.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    g_api.glPixelStorei(GL_PACK_ALIGNMENT, 1);

    pthread_setspecific(g_tctx_key, tc);
    flush_dead_syncs(dev);
    return tc;
}

// ---- Device creation & capability probing -----------------------------------

static int probe_device(DeviceObj *dev, int allow_sw) {
    static const EGLint ctx_attr[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 1,
        EGL_NONE,
    };
    const char *egl_exts = g_api.eglQueryString(dev->dpy, EGL_EXTENSIONS);
    int surfaceless = ext_in_list(egl_exts, "EGL_KHR_surfaceless_context");

    EGLint cfg_attr[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_SURFACE_TYPE, dev->is_wayland ? EGL_WINDOW_BIT : (surfaceless ? 0 : EGL_PBUFFER_BIT),
        EGL_NONE,
    };
    EGLConfig cfg = NULL;
    EGLint ncfg = 0;
    if (!g_api.eglChooseConfig(dev->dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg == 0) {
        // Retry without requiring alpha 8 for headless devices
        EGLint fallback_attr[] = {
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_NONE,
        };
        if (!g_api.eglChooseConfig(dev->dpy, fallback_attr, &cfg, 1, &ncfg) || ncfg == 0) {
            return 0;
        }
    }
    dev->cfg = cfg;
    g_api.eglBindAPI(EGL_OPENGL_ES_API);
    EGLContext ctx = g_api.eglCreateContext(dev->dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (ctx == EGL_NO_CONTEXT) return 0;

    EGLSurface surf = EGL_NO_SURFACE;
    int needs_pbuffer = 0;
    if (!surfaceless || !g_api.eglMakeCurrent(dev->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
        static const EGLint pb_attr[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
        surf = g_api.eglCreatePbufferSurface(dev->dpy, cfg, pb_attr);
        if (surf == EGL_NO_SURFACE || !g_api.eglMakeCurrent(dev->dpy, surf, surf, ctx)) {
            if (surf != EGL_NO_SURFACE) g_api.eglDestroySurface(dev->dpy, surf);
            g_api.eglDestroyContext(dev->dpy, ctx);
            return 0;
        }
        needs_pbuffer = 1;
    }

    int ok = 0;
    const char *ver = (const char *)g_api.glGetString(GL_VERSION);
    const char *renderer = (const char *)g_api.glGetString(GL_RENDERER);
    int maj = 0, min = 0;
    if (!parse_gles_version(ver, &maj, &min) || maj < 3 || (maj == 3 && min < 1)) goto done;
    if (!allow_sw && is_software_renderer(renderer)) goto done;

    // Required shader storage block limits and alignment (list.blood aligns to 256)
    GLint vs_ssbo = 0, fs_ssbo = 0, comb_ssbo = 0, ssbo_align = 0, ubo_align = 0, max_tex = 0;
    g_api.glGetIntegerv(GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS, &vs_ssbo);
    g_api.glGetIntegerv(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS, &fs_ssbo);
    g_api.glGetIntegerv(GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS, &comb_ssbo);
    g_api.glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &ssbo_align);
    g_api.glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &ubo_align);
    g_api.glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);

    if (vs_ssbo < 2 || fs_ssbo < 4 || comb_ssbo < 4) goto done;
    if (ssbo_align <= 0 || ssbo_align > 256 || (256 % ssbo_align) != 0) goto done;
    if (max_tex < 2048) goto done;

    // R16F render targets + float blending check
    int has_r16f_rt = has_gl_ext("GL_EXT_color_buffer_float") || has_gl_ext("GL_EXT_color_buffer_half_float");
    if (!has_r16f_rt) goto done;

    // Verify 1x1 R16F FBO is actually complete on this driver
    {
        GLuint t = 0, f = 0;
        g_api.glGenTextures(1, &t);
        g_api.glBindTexture(GL_TEXTURE_2D, t);
        g_api.glTexStorage2D(GL_TEXTURE_2D, 1, GL_R16F, 1, 1);
        g_api.glGenFramebuffers(1, &f);
        g_api.glBindFramebuffer(GL_FRAMEBUFFER, f);
        g_api.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
        GLenum st = g_api.glCheckFramebufferStatus(GL_FRAMEBUFFER);
        g_api.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        g_api.glDeleteFramebuffers(1, &f);
        g_api.glDeleteTextures(1, &t);
        if (st != GL_FRAMEBUFFER_COMPLETE) goto done;
    }

    dev->max_tex_size = (uint32_t)(max_tex > 16384 ? 16384 : max_tex);
    dev->ubo_align = ubo_align > 0 ? ubo_align : 256;
    dev->ssbo_align = ssbo_align;
    dev->needs_pbuffer = needs_pbuffer;
    dev->has_border_clamp = (maj > 3 || (maj == 3 && min >= 2)) ||
                            has_gl_ext("GL_EXT_texture_border_clamp") ||
                            has_gl_ext("GL_OES_texture_border_clamp");
    dev->has_timer_query = g_api.glGenQueriesEXT && g_api.glDeleteQueriesEXT &&
                           g_api.glBeginQueryEXT && g_api.glEndQueryEXT &&
                           g_api.glGetQueryObjectui64vEXT &&
                           has_gl_ext("GL_EXT_disjoint_timer_query");
    ok = 1;

done:
    g_api.eglMakeCurrent(dev->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (surf != EGL_NO_SURFACE) g_api.eglDestroySurface(dev->dpy, surf);
    if (!ok) {
        g_api.eglDestroyContext(dev->dpy, ctx);
        return 0;
    }
    dev->root_ctx = ctx;
    return 1;
}

static DeviceObj *create_device_on_display(EGLDisplay dpy, int is_wayland, int allow_sw) {
    if (dpy == EGL_NO_DISPLAY) return NULL;
    EGLint maj = 0, min = 0;
    if (!g_api.eglInitialize(dpy, &maj, &min)) return NULL;
    dpy_ref(dpy);

    DeviceObj *dev = (DeviceObj *)calloc(1, sizeof(DeviceObj));
    if (!dev) {
        dpy_unref(dpy);
        return NULL;
    }
    dev->h.kind = OBJ_DEVICE;
    atomic_init(&dev->h.refs, 1);
    atomic_init(&dev->mem_refs, 1);
    dev->id = atomic_fetch_add(&g_next_dev_id, 1);
    dev->dpy = dpy;
    dev->owns_dpy = 1;
    dev->is_wayland = is_wayland;
    pthread_mutex_init(&dev->sync_lock, NULL);

    if (!probe_device(dev, allow_sw)) {
        pthread_mutex_destroy(&dev->sync_lock);
        free(dev);
        dpy_unref(dpy);
        return NULL;
    }
    return dev;
}

static DeviceObj *create_headless_device(void) {
    if (!load_api()) return NULL;
    int allow_sw = allow_software_env();

    // If a Wayland window is already open, share its EGLDisplay so resources stay on it.
    if (nkw_display) {
        void *wld = nkw_display();
        if (wld && g_api.eglGetPlatformDisplayEXT) {
            EGLDisplay dpy = g_api.eglGetPlatformDisplayEXT(EGL_PLATFORM_WAYLAND_KHR, wld, NULL);
            DeviceObj *dev = create_device_on_display(dpy, 1, allow_sw);
            if (dev) return dev;
        }
    }

    // Try EGL_PLATFORM_DEVICE_EXT first so we can skip software devices when a hardware GPU exists.
    const char *client_exts = g_api.eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    if (g_api.eglQueryDevicesEXT && g_api.eglGetPlatformDisplayEXT &&
        ext_in_list(client_exts, "EGL_EXT_device_enumeration") &&
        ext_in_list(client_exts, "EGL_EXT_platform_device")) {
        EGLDeviceEXT devs[16];
        EGLint ndev = 0;
        if (g_api.eglQueryDevicesEXT(16, devs, &ndev) && ndev > 0) {
            for (EGLint i = 0; i < ndev; i++) {
                if (!allow_sw && g_api.eglQueryDeviceStringEXT) {
                    const char *dexts = g_api.eglQueryDeviceStringEXT(devs[i], EGL_EXTENSIONS);
                    if (ext_in_list(dexts, "EGL_MESA_device_software")) continue;
                }
                EGLDisplay dpy = g_api.eglGetPlatformDisplayEXT(EGL_PLATFORM_DEVICE_EXT, devs[i], NULL);
                DeviceObj *dev = create_device_on_display(dpy, 0, allow_sw);
                if (dev) return dev;
            }
            if (!allow_sw) return NULL;
        }
    }

    if (g_api.eglGetPlatformDisplayEXT && ext_in_list(client_exts, "EGL_MESA_platform_surfaceless")) {
        EGLDisplay dpy = g_api.eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
        DeviceObj *dev = create_device_on_display(dpy, 0, allow_sw);
        if (dev) return dev;
    }

    EGLDisplay dpy = g_api.eglGetDisplay(EGL_DEFAULT_DISPLAY);
    return create_device_on_display(dpy, 0, allow_sw);
}

static void dev_mem_unref(DeviceObj *dev) {
    if (!dev) return;
    if (atomic_fetch_sub(&dev->mem_refs, 1) != 1) return;
    flush_dead_syncs(dev);
    if (dev->root_ctx != EGL_NO_CONTEXT) {
        g_api.eglDestroyContext(dev->dpy, dev->root_ctx);
        dev->root_ctx = EGL_NO_CONTEXT;
    }
    if (dev->owns_dpy && dev->dpy != EGL_NO_DISPLAY) {
        dpy_unref(dev->dpy);
        dev->dpy = EGL_NO_DISPLAY;
    }
    pthread_mutex_destroy(&dev->sync_lock);
    free(dev->dead_syncs);
    free(dev);
}

static void dev_user_unref(DeviceObj *dev) {
    if (!dev) return;
    obj_unref(&dev->h);
}

// ---- Shader compilation & linking -------------------------------------------

static void copy_log(const char *msg, uint8_t *err_buf, uint64_t err_cap, uint64_t *err_len) {
    if (err_len) *err_len = 0;
    if (!msg || !err_buf || err_cap == 0) return;
    size_t n = strlen(msg);
    if (n > (size_t)err_cap) n = (size_t)err_cap;
    memcpy(err_buf, msg, n);
    if (err_len) *err_len = (uint64_t)n;
}

static GLuint compile_stage(DeviceObj *dev, GLenum stage, const char *source, const char *def_name,
                            uint8_t *err_buf, uint64_t err_cap, uint64_t *err_len) {
    char header[512];
    int hlen;
    if (def_name) {
        hlen = snprintf(header, sizeof(header), "#version 310 es\n#define %s 1\n%s",
                        def_name, dev->has_border_clamp ? "#define NK_HAS_BORDER_CLAMP 1\n" : "");
    } else {
        hlen = snprintf(header, sizeof(header), "#version 310 es\n%s",
                        dev->has_border_clamp ? "#define NK_HAS_BORDER_CLAMP 1\n" : "");
    }
    if (hlen < 0 || (size_t)hlen >= sizeof(header)) return 0;

    // Strip any leading #version line from source so our header #version stays first.
    const char *body = source;
    if (strncmp(body, "#version", 8) == 0) {
        const char *nl = strchr(body, '\n');
        body = nl ? nl + 1 : "";
    }

    const GLchar *parts[2] = { header, body };
    GLuint sh = g_api.glCreateShader(stage);
    if (!sh) return 0;
    g_api.glShaderSource(sh, 2, parts, NULL);
    g_api.glCompileShader(sh);
    GLint ok = 0;
    g_api.glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint log_len = 0;
        g_api.glGetShaderiv(sh, GL_INFO_LOG_LENGTH, &log_len);
        if (log_len > 0) {
            char *log = (char *)malloc((size_t)log_len + 1);
            if (log) {
                g_api.glGetShaderInfoLog(sh, log_len, NULL, log);
                log[log_len] = '\0';
                copy_log(log, err_buf, err_cap, err_len);
                free(log);
            }
        }
        g_api.glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static int lib_has_shader(LibObj *lib, const char *name, int is_vert) {
    for (size_t i = 0; i < lib->shader_len; i++) {
        if (lib->shaders[i].is_vert == is_vert && strcmp(lib->shaders[i].name, name) == 0) return 1;
    }
    return 0;
}

static GLuint lib_find_shader(LibObj *lib, const char *name, int is_vert) {
    for (size_t i = 0; i < lib->shader_len; i++) {
        if (lib->shaders[i].is_vert == is_vert && strcmp(lib->shaders[i].name, name) == 0) {
            return lib->shaders[i].shader;
        }
    }
    return 0;
}

static int lib_add_shader(LibObj *lib, const char *name, int is_vert, GLuint shader) {
    if (lib->shader_len == lib->shader_cap) {
        size_t nc = lib->shader_cap ? lib->shader_cap * 2 : 12;
        ShaderEntry *arr = (ShaderEntry *)realloc(lib->shaders, nc * sizeof(ShaderEntry));
        if (!arr) return 0;
        lib->shaders = arr;
        lib->shader_cap = nc;
    }
    char *copy = strdup(name);
    if (!copy) return 0;
    lib->shaders[lib->shader_len++] = (ShaderEntry){ copy, is_vert, shader };
    return 1;
}

static int is_ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

// ---- Object destruction -----------------------------------------------------

static void free_cmd_ops(DeviceObj *dev, CmdOp *ops, size_t n) {
    for (size_t i = 0; i < n; i++) {
        switch (ops[i].kind) {
            case OP_BEGIN_PASS: obj_unref(&ops[i].u.pass.target->h); break;
            case OP_PIPELINE: obj_unref(&ops[i].u.pipe.pipe->h); break;
            case OP_BUFFER: obj_unref(&ops[i].u.buf.buf->h); break;
            case OP_SMALL: free(ops[i].u.small.data); break;
            case OP_TEXTURE: obj_unref(&ops[i].u.tex.tex->h); break;
            case OP_MAKE_MIPS: obj_unref(&ops[i].u.mips.tex->h); break;
            case OP_COPY_WHOLE:
                obj_unref(&ops[i].u.copy.src->h);
                obj_unref(&ops[i].u.copy.dst->h);
                break;
            case OP_QUADS: break;
        }
    }
    (void)dev;
    free(ops);
}

static void obj_unref(ObjHeader *obj) {
    if (!obj) return;
    if (atomic_fetch_sub(&obj->refs, 1) != 1) return;

    switch (obj->kind) {
        case OBJ_DEVICE: {
            DeviceObj *dev = (DeviceObj *)obj;
            pthread_once(&g_tctx_once, tctx_init_key);
            ThreadCtx *tc = (ThreadCtx *)pthread_getspecific(g_tctx_key);
            if (tc && tc->dev == dev) {
                if (dev->present_prog && ensure_ctx(dev)) {
                    g_api.glDeleteProgram(dev->present_prog);
                    dev->present_prog = 0;
                }
                destroy_tctx(tc);
                free(tc);
                pthread_setspecific(g_tctx_key, NULL);
                dev_mem_unref(dev);
            }
            dev_mem_unref(dev);
            break;
        }
        case OBJ_QUEUE: {
            QueueObj *q = (QueueObj *)obj;
            DeviceObj *dev = q->dev;
            free(q);
            dev_user_unref(dev);
            break;
        }
        case OBJ_LIBRARY: {
            LibObj *lib = (LibObj *)obj;
            DeviceObj *dev = lib->dev;
            if (ensure_ctx(dev)) {
                for (size_t i = 0; i < lib->shader_len; i++) {
                    if (lib->shaders[i].shader) g_api.glDeleteShader(lib->shaders[i].shader);
                    free(lib->shaders[i].name);
                }
            } else {
                for (size_t i = 0; i < lib->shader_len; i++) free(lib->shaders[i].name);
            }
            free(lib->shaders);
            free(lib->source);
            free(lib);
            dev_user_unref(dev);
            break;
        }
        case OBJ_PIPELINE: {
            PipeObj *p = (PipeObj *)obj;
            DeviceObj *dev = p->dev;
            if (p->prog && ensure_ctx(dev)) g_api.glDeleteProgram(p->prog);
            free(p);
            dev_user_unref(dev);
            break;
        }
        case OBJ_BUFFER: {
            BufObj *b = (BufObj *)obj;
            DeviceObj *dev = b->dev;
            if (b->gl_buf && ensure_ctx(dev)) g_api.glDeleteBuffers(1, &b->gl_buf);
            atomic_fetch_sub(&dev->allocated_bytes, b->size);
            free(b->cpu_data);
            free(b);
            dev_user_unref(dev);
            break;
        }
        case OBJ_TEXTURE: {
            TexObj *t = (TexObj *)obj;
            DeviceObj *dev = t->dev;
            if (t->write_sync) {
                sync_unref(dev, t->write_sync);
                t->write_sync = NULL;
            }
            if (t->gl_tex && ensure_ctx(dev)) g_api.glDeleteTextures(1, &t->gl_tex);
            atomic_fetch_sub(&dev->allocated_bytes, t->bytes);
            pthread_mutex_destroy(&t->lock);
            free(t);
            dev_user_unref(dev);
            break;
        }
        case OBJ_COMMANDS: {
            CmdObj *c = (CmdObj *)obj;
            QueueObj *q = c->queue;
            DeviceObj *dev = q->dev;
            if (c->timer_query && c->has_timer_query && pthread_equal(pthread_self(), c->submit_thread)) {
                if (ensure_ctx(dev)) g_api.glDeleteQueriesEXT(1, &c->timer_query);
                c->timer_query = 0;
            }
            if (c->fence) {
                sync_unref(dev, c->fence);
                c->fence = NULL;
            }
            free_cmd_ops(dev, c->ops, c->ops_len);
            pthread_mutex_destroy(&c->lock);
            free(c);
            obj_unref(&q->h);
            break;
        }
        case OBJ_PASS: {
            PassObj *p = (PassObj *)obj;
            CmdObj *c = p->cmd;
            DeviceObj *dev = c->queue->dev;
            free_cmd_ops(dev, p->ops, p->ops_len);
            obj_unref(&p->target->h);
            obj_unref(&c->h);
            free(p);
            break;
        }
    }
}

// ---- Command recording helpers ----------------------------------------------

static int push_op(CmdOp **arr, size_t *len, size_t *cap, CmdOp op) {
    if (*len == *cap) {
        size_t nc = *cap ? *cap * 2 : 32;
        CmdOp *na = (CmdOp *)realloc(*arr, nc * sizeof(CmdOp));
        if (!na) return 0;
        *arr = na;
        *cap = nc;
    }
    (*arr)[(*len)++] = op;
    return 1;
}

static uint64_t format_bpp(uint32_t fmt) {
    switch (fmt) {
        case NK_PX_COVERAGE: return 1;
        case NK_PX_SUMS: return 2;
        default: return 4;
    }
}

static GLenum format_internal(uint32_t fmt) {
    switch (fmt) {
        case NK_PX_COVERAGE: return GL_R8;
        case NK_PX_SUMS: return GL_R16F;
        default: return GL_RGBA8;
    }
}

static uint32_t mip_levels(uint32_t w, uint32_t h) {
    uint32_t m = w > h ? w : h;
    uint32_t levels = 1;
    while (m > 1) {
        m >>= 1;
        levels++;
    }
    return levels;
}

static void swizzle_bgra_rgba(uint8_t *dst, const uint8_t *src, size_t pixels) {
    for (size_t i = 0; i < pixels; i++) {
        uint8_t b = src[i * 4 + 0];
        uint8_t g = src[i * 4 + 1];
        uint8_t r = src[i * 4 + 2];
        uint8_t a = src[i * 4 + 3];
        dst[i * 4 + 0] = r;
        dst[i * 4 + 1] = g;
        dst[i * 4 + 2] = b;
        dst[i * 4 + 3] = a;
    }
}

static void record_write_sync(ThreadCtx *tc, TexObj *tex) {
    GLsync sync = g_api.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    g_api.glFlush();
    if (!sync) return;
    SyncWrap *sw = (SyncWrap *)calloc(1, sizeof(SyncWrap));
    if (!sw) {
        g_api.glDeleteSync(sync);
        return;
    }
    atomic_init(&sw->refs, 1);
    sw->sync = sync;
    sw->submit_ctx = tc;
    set_tex_sync(tex, sw);
    sync_unref(tc->dev, sw);
}

// ---- Public API called from pkg/mac/gpu.blood and pkg/mac/metal.blood -------

uint64_t nkg_new_device(void) {
    DeviceObj *dev = create_headless_device();
    if (!dev) return 0;
    uint32_t h = handle_alloc(&dev->h);
    if (!h) {
        obj_unref(&dev->h);
        return 0;
    }
    return h;
}

uint64_t nkg_new_queue(uint64_t device) {
    DeviceObj *dev = (DeviceObj *)handle_retain(device, OBJ_DEVICE);
    if (!dev) return 0;
    QueueObj *q = (QueueObj *)calloc(1, sizeof(QueueObj));
    if (!q) {
        dev_user_unref(dev);
        return 0;
    }
    q->h.kind = OBJ_QUEUE;
    atomic_init(&q->h.refs, 1);
    q->dev = dev;
    uint32_t h = handle_alloc(&q->h);
    if (!h) {
        obj_unref(&q->h);
        return 0;
    }
    return h;
}

uint64_t nkg_new_library(uint64_t device, const uint8_t *src_ptr, uint64_t src_len,
                         uint8_t *err_buf, uint64_t err_cap, uint64_t *err_len) {
    if (err_len) *err_len = 0;
    DeviceObj *dev = (DeviceObj *)handle_retain(device, OBJ_DEVICE);
    if (!dev) return 0;
    if (!src_ptr || src_len == 0) {
        copy_log("empty shader source", err_buf, err_cap, err_len);
        dev_user_unref(dev);
        return 0;
    }
    char *source = (char *)malloc((size_t)src_len + 1);
    if (!source) {
        dev_user_unref(dev);
        return 0;
    }
    memcpy(source, src_ptr, (size_t)src_len);
    source[src_len] = '\0';

    if (!ensure_ctx(dev)) {
        copy_log("cannot make OpenGL ES context current", err_buf, err_cap, err_len);
        free(source);
        dev_user_unref(dev);
        return 0;
    }

    LibObj *lib = (LibObj *)calloc(1, sizeof(LibObj));
    if (!lib) {
        free(source);
        dev_user_unref(dev);
        return 0;
    }
    lib->h.kind = OBJ_LIBRARY;
    atomic_init(&lib->h.refs, 1);
    lib->dev = dev;
    lib->source = source;

    int has_guards = strstr(source, "NK_VS_") != NULL || strstr(source, "NK_FS_") != NULL;
    if (!has_guards) {
        // Standalone shader snippet (e.g. broken shader test): compile directly to surface errors.
        GLuint sh = compile_stage(dev, GL_FRAGMENT_SHADER, source, NULL, err_buf, err_cap, err_len);
        if (sh) g_api.glDeleteShader(sh);
        if (!sh) {
            obj_unref(&lib->h);
            return 0;
        }
        uint32_t h = handle_alloc(&lib->h);
        if (!h) {
            obj_unref(&lib->h);
            return 0;
        }
        return h;
    }

    // Compile each #ifdef NK_VS_<name> / #ifdef NK_FS_<name> entry point once.
    const char *p = source;
    while ((p = strstr(p, "#ifdef ")) != NULL) {
        p += 7;
        while (*p == ' ' || *p == '\t') p++;
        int is_vert = 0;
        const char *name_start = NULL;
        if (strncmp(p, "NK_VS_", 6) == 0) {
            is_vert = 1;
            name_start = p + 6;
        } else if (strncmp(p, "NK_FS_", 6) == 0) {
            is_vert = 0;
            name_start = p + 6;
        } else {
            continue;
        }
        const char *name_end = name_start;
        while (is_ident_char(*name_end)) name_end++;
        if (name_end == name_start || (size_t)(name_end - name_start) > 120) continue;

        char name[128];
        size_t nlen = (size_t)(name_end - name_start);
        memcpy(name, name_start, nlen);
        name[nlen] = '\0';
        if (lib_has_shader(lib, name, is_vert)) continue;

        char def_name[160];
        snprintf(def_name, sizeof(def_name), "%s%s", is_vert ? "NK_VS_" : "NK_FS_", name);
        GLuint sh = compile_stage(dev, is_vert ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER, source, def_name,
                                  err_buf, err_cap, err_len);
        if (!sh || !lib_add_shader(lib, name, is_vert, sh)) {
            if (sh) g_api.glDeleteShader(sh);
            obj_unref(&lib->h);
            return 0;
        }
    }

    if (lib->shader_len == 0) {
        copy_log("no shader entry points found", err_buf, err_cap, err_len);
        obj_unref(&lib->h);
        return 0;
    }

    uint32_t h = handle_alloc(&lib->h);
    if (!h) {
        obj_unref(&lib->h);
        return 0;
    }
    return h;
}

uint64_t nkg_new_pipeline(uint64_t library, const uint8_t *v_ptr, uint64_t v_len,
                          const uint8_t *f_ptr, uint64_t f_len, uint32_t format, uint32_t blend) {
    if (!v_ptr || v_len == 0 || v_len > 120 || !f_ptr || f_len == 0 || f_len > 120) return 0;
    LibObj *lib = (LibObj *)handle_retain(library, OBJ_LIBRARY);
    if (!lib) return 0;
    DeviceObj *dev = lib->dev;
    if (!ensure_ctx(dev)) {
        obj_unref(&lib->h);
        return 0;
    }

    char vname[128], fname[128];
    memcpy(vname, v_ptr, (size_t)v_len);
    vname[v_len] = '\0';
    memcpy(fname, f_ptr, (size_t)f_len);
    fname[f_len] = '\0';

    GLuint vs = lib_find_shader(lib, vname, 1);
    GLuint fs = lib_find_shader(lib, fname, 0);
    if (!vs || !fs) {
        obj_unref(&lib->h);
        return 0;
    }

    GLuint prog = g_api.glCreateProgram();
    if (!prog) {
        obj_unref(&lib->h);
        return 0;
    }
    g_api.glAttachShader(prog, vs);
    g_api.glAttachShader(prog, fs);
    g_api.glLinkProgram(prog);
    g_api.glDetachShader(prog, vs);
    g_api.glDetachShader(prog, fs);

    GLint ok = 0;
    g_api.glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        g_api.glDeleteProgram(prog);
        obj_unref(&lib->h);
        return 0;
    }

    PipeObj *p = (PipeObj *)calloc(1, sizeof(PipeObj));
    if (!p) {
        g_api.glDeleteProgram(prog);
        obj_unref(&lib->h);
        return 0;
    }
    p->h.kind = OBJ_PIPELINE;
    atomic_init(&p->h.refs, 1);
    obj_retain(&dev->h);
    p->dev = dev;
    p->prog = prog;
    p->loc_base_instance = g_api.glGetUniformLocation(prog, "nk_base_instance");
    p->format = format;
    p->blend = blend;

    obj_unref(&lib->h);
    uint32_t h = handle_alloc(&p->h);
    if (!h) {
        obj_unref(&p->h);
        return 0;
    }
    return h;
}

uint64_t nkg_new_buffer(uint64_t device, uint64_t bytes) {
    DeviceObj *dev = (DeviceObj *)handle_retain(device, OBJ_DEVICE);
    if (!dev) return 0;
    size_t alloc_size = bytes > 0 ? (size_t)bytes : 1;
    uint8_t *mem = (uint8_t *)calloc(1, alloc_size);
    if (!mem) {
        dev_user_unref(dev);
        return 0;
    }
    BufObj *b = (BufObj *)calloc(1, sizeof(BufObj));
    if (!b) {
        free(mem);
        dev_user_unref(dev);
        return 0;
    }
    b->h.kind = OBJ_BUFFER;
    atomic_init(&b->h.refs, 1);
    b->dev = dev;
    b->cpu_data = mem;
    b->size = bytes;
    atomic_fetch_add(&dev->allocated_bytes, bytes);

    uint32_t h = handle_alloc(&b->h);
    if (!h) {
        obj_unref(&b->h);
        return 0;
    }
    return h;
}

uint64_t nkg_buffer_addr(uint64_t buffer, uint64_t *out_len) {
    if (out_len) *out_len = 0;
    BufObj *b = (BufObj *)handle_retain(buffer, OBJ_BUFFER);
    if (!b) return 0;
    uint64_t addr = (uint64_t)(uintptr_t)b->cpu_data;
    if (out_len) *out_len = b->size;
    obj_unref(&b->h);
    return addr;
}

uint64_t nkg_new_texture(uint64_t device, uint32_t format, uint32_t w, uint32_t h,
                         uint32_t mips, uint32_t target) {
    DeviceObj *dev = (DeviceObj *)handle_retain(device, OBJ_DEVICE);
    if (!dev) return 0;
    if (w == 0 || h == 0 || w > dev->max_tex_size || h > dev->max_tex_size) {
        dev_user_unref(dev);
        return 0;
    }
    if (!ensure_ctx(dev)) {
        dev_user_unref(dev);
        return 0;
    }
    uint32_t levels = mips ? mip_levels(w, h) : 1;
    GLuint gl_tex = 0;
    g_api.glGetError();
    g_api.glGenTextures(1, &gl_tex);
    g_api.glBindTexture(GL_TEXTURE_2D, gl_tex);
    g_api.glTexStorage2D(GL_TEXTURE_2D, (GLsizei)levels, format_internal(format), (GLsizei)w, (GLsizei)h);
    if (g_api.glGetError() != GL_NO_ERROR) {
        g_api.glDeleteTextures(1, &gl_tex);
        dev_user_unref(dev);
        return 0;
    }
    g_api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    g_api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (GLint)(levels - 1));
    g_api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    g_api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g_api.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    uint64_t bytes = (uint64_t)w * (uint64_t)h * format_bpp(format);
    if (mips) bytes = bytes * 4 / 3;

    TexObj *t = (TexObj *)calloc(1, sizeof(TexObj));
    if (!t) {
        g_api.glDeleteTextures(1, &gl_tex);
        dev_user_unref(dev);
        return 0;
    }
    t->h.kind = OBJ_TEXTURE;
    atomic_init(&t->h.refs, 1);
    t->dev = dev;
    t->gl_tex = gl_tex;
    t->format = format;
    t->w = w;
    t->height = h;
    t->levels = levels;
    t->target = target ? 1 : 0;
    t->bytes = bytes;
    pthread_mutex_init(&t->lock, NULL);
    atomic_fetch_add(&dev->allocated_bytes, bytes);

    uint32_t handle = handle_alloc(&t->h);
    if (!handle) {
        obj_unref(&t->h);
        return 0;
    }
    return handle;
}

static int tex_inside(TexObj *t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint64_t len, uint64_t *out_bpp) {
    uint64_t bpp = format_bpp(t->format);
    if (w == 0 || h == 0) return 0;
    if ((uint64_t)x + (uint64_t)w > (uint64_t)t->w) return 0;
    if ((uint64_t)y + (uint64_t)h > (uint64_t)t->height) return 0;
    if (len < (uint64_t)w * (uint64_t)h * bpp) return 0;
    if (out_bpp) *out_bpp = bpp;
    return 1;
}

uint32_t nkg_write_texture(uint64_t texture, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           const uint8_t *bytes, uint64_t len) {
    TexObj *t = (TexObj *)handle_retain(texture, OBJ_TEXTURE);
    if (!t) return 0;
    uint64_t bpp = 0;
    if (!bytes || t->target || !tex_inside(t, x, y, w, h, len, &bpp)) {
        obj_unref(&t->h);
        return 0;
    }
    ThreadCtx *tc = ensure_ctx(t->dev);
    if (!tc) {
        obj_unref(&t->h);
        return 0;
    }
    wait_tex_sync(tc, t);
    g_api.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    g_api.glBindTexture(GL_TEXTURE_2D, t->gl_tex);

    if (t->format == NK_PX_COLOR) {
        size_t px = (size_t)w * (size_t)h;
        uint8_t *tmp = (uint8_t *)malloc(px * 4);
        if (!tmp) {
            obj_unref(&t->h);
            return 0;
        }
        swizzle_bgra_rgba(tmp, bytes, px);
        g_api.glTexSubImage2D(GL_TEXTURE_2D, 0, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h,
                              GL_RGBA, GL_UNSIGNED_BYTE, tmp);
        free(tmp);
    } else if (t->format == NK_PX_COVERAGE) {
        g_api.glTexSubImage2D(GL_TEXTURE_2D, 0, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h,
                              GL_RED, GL_UNSIGNED_BYTE, bytes);
    } else {
        g_api.glTexSubImage2D(GL_TEXTURE_2D, 0, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h,
                              GL_RED, GL_HALF_FLOAT, bytes);
    }
    record_write_sync(tc, t);
    obj_unref(&t->h);
    return 1;
}

uint32_t nkg_write_words(uint64_t texture, uint32_t w, uint32_t h, const uint32_t *words, uint64_t count) {
    TexObj *t = (TexObj *)handle_retain(texture, OBJ_TEXTURE);
    if (!t) return 0;
    if (t->format != NK_PX_COLOR) {
        obj_unref(&t->h);
        return 0;
    }
    obj_unref(&t->h);
    return nkg_write_texture(texture, 0, 0, w, h, (const uint8_t *)words, count * 4);
}

uint32_t nkg_read_texture(uint64_t texture, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint8_t *out, uint64_t len) {
    TexObj *t = (TexObj *)handle_retain(texture, OBJ_TEXTURE);
    if (!t) return 0;
    uint64_t bpp = 0;
    if (!out || !tex_inside(t, x, y, w, h, len, &bpp)) {
        obj_unref(&t->h);
        return 0;
    }
    ThreadCtx *tc = ensure_ctx(t->dev);
    if (!tc) {
        obj_unref(&t->h);
        return 0;
    }
    wait_tex_sync(tc, t);

    g_api.glPixelStorei(GL_PACK_ALIGNMENT, 1);
    g_api.glBindFramebuffer(GL_FRAMEBUFFER, tc->fbo);
    g_api.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->gl_tex, 0);
    if (g_api.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        g_api.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        obj_unref(&t->h);
        return 0;
    }

    size_t px = (size_t)w * (size_t)h;
    int ok = 1;
    if (t->format == NK_PX_COLOR) {
        g_api.glReadPixels((GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, out);
        swizzle_bgra_rgba(out, out, px);
    } else if (t->format == NK_PX_COVERAGE) {
        uint8_t *tmp = (uint8_t *)malloc(px * 4);
        if (!tmp) ok = 0;
        else {
            g_api.glReadPixels((GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
            for (size_t i = 0; i < px; i++) out[i] = tmp[i * 4];
            free(tmp);
        }
    } else {
        uint16_t *tmp = (uint16_t *)malloc(px * 8);
        if (!tmp) ok = 0;
        else {
            g_api.glReadPixels((GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_HALF_FLOAT, tmp);
            uint16_t *dst = (uint16_t *)out;
            for (size_t i = 0; i < px; i++) dst[i] = tmp[i * 4];
            free(tmp);
        }
    }
    g_api.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    obj_unref(&t->h);
    return ok ? 1 : 0;
}

void nkg_free(uint64_t handle) {
    ObjHeader *obj = handle_take(handle);
    if (obj) obj_unref(obj);
}

uint32_t nkg_max_size(uint64_t device) {
    DeviceObj *dev = (DeviceObj *)handle_retain(device, OBJ_DEVICE);
    if (!dev) return 0;
    uint32_t m = dev->max_tex_size;
    dev_user_unref(dev);
    return m;
}

uint64_t nkg_memory(uint64_t device) {
    DeviceObj *dev = (DeviceObj *)handle_retain(device, OBJ_DEVICE);
    if (!dev) return 0;
    uint64_t bytes = atomic_load(&dev->allocated_bytes);
    dev_user_unref(dev);
    return bytes;
}

uint64_t nkg_new_commands(uint64_t queue) {
    QueueObj *q = (QueueObj *)handle_retain(queue, OBJ_QUEUE);
    if (!q) return 0;
    CmdObj *c = (CmdObj *)calloc(1, sizeof(CmdObj));
    if (!c) {
        obj_unref(&q->h);
        return 0;
    }
    c->h.kind = OBJ_COMMANDS;
    atomic_init(&c->h.refs, 1);
    c->queue = q;
    pthread_mutex_init(&c->lock, NULL);
    uint32_t h = handle_alloc(&c->h);
    if (!h) {
        obj_unref(&c->h);
        return 0;
    }
    return h;
}

uint64_t nkg_new_pass(uint64_t commands, uint64_t target, uint32_t clear,
                      double r, double g, double b, double a) {
    CmdObj *c = (CmdObj *)handle_retain(commands, OBJ_COMMANDS);
    if (!c) return 0;
    TexObj *t = (TexObj *)handle_retain(target, OBJ_TEXTURE);
    if (!t) {
        obj_unref(&c->h);
        return 0;
    }
    PassObj *p = (PassObj *)calloc(1, sizeof(PassObj));
    if (!p) {
        obj_unref(&t->h);
        obj_unref(&c->h);
        return 0;
    }
    p->h.kind = OBJ_PASS;
    atomic_init(&p->h.refs, 1);
    p->cmd = c;
    p->target = t;
    p->clear = clear ? 1 : 0;
    p->r = (float)r;
    p->g = (float)g;
    p->b = (float)b;
    p->a = (float)a;
    uint32_t h = handle_alloc(&p->h);
    if (!h) {
        obj_unref(&p->h);
        return 0;
    }
    return h;
}

void nkg_pipeline(uint64_t pass, uint64_t pipeline) {
    PassObj *p = (PassObj *)handle_retain(pass, OBJ_PASS);
    if (!p) return;
    PipeObj *pipe = (PipeObj *)handle_retain(pipeline, OBJ_PIPELINE);
    if (!pipe) {
        obj_unref(&p->h);
        return;
    }
    CmdOp op;
    op.kind = OP_PIPELINE;
    op.u.pipe.pipe = pipe;
    if (!push_op(&p->ops, &p->ops_len, &p->ops_cap, op)) obj_unref(&pipe->h);
    obj_unref(&p->h);
}

void nkg_buffer(uint64_t pass, uint64_t buffer, uint64_t at, uint32_t slot) {
    PassObj *p = (PassObj *)handle_retain(pass, OBJ_PASS);
    if (!p) return;
    BufObj *buf = (BufObj *)handle_retain(buffer, OBJ_BUFFER);
    if (!buf) {
        obj_unref(&p->h);
        return;
    }
    CmdOp op;
    op.kind = OP_BUFFER;
    op.u.buf.buf = buf;
    op.u.buf.offset = at;
    op.u.buf.slot = slot;
    if (!push_op(&p->ops, &p->ops_len, &p->ops_cap, op)) obj_unref(&buf->h);
    obj_unref(&p->h);
}

void nkg_small(uint64_t pass, const uint8_t *bytes, uint64_t len, uint32_t slot) {
    if (!bytes || len == 0 || len > 4096) return;
    PassObj *p = (PassObj *)handle_retain(pass, OBJ_PASS);
    if (!p) return;
    uint8_t *copy = (uint8_t *)malloc((size_t)len);
    if (!copy) {
        obj_unref(&p->h);
        return;
    }
    memcpy(copy, bytes, (size_t)len);
    CmdOp op;
    op.kind = OP_SMALL;
    op.u.small.data = copy;
    op.u.small.len = (uint32_t)len;
    op.u.small.slot = slot;
    if (!push_op(&p->ops, &p->ops_len, &p->ops_cap, op)) free(copy);
    obj_unref(&p->h);
}

void nkg_texture(uint64_t pass, uint64_t texture, uint32_t slot) {
    PassObj *p = (PassObj *)handle_retain(pass, OBJ_PASS);
    if (!p) return;
    TexObj *tex = (TexObj *)handle_retain(texture, OBJ_TEXTURE);
    if (!tex) {
        obj_unref(&p->h);
        return;
    }
    CmdOp op;
    op.kind = OP_TEXTURE;
    op.u.tex.tex = tex;
    op.u.tex.slot = slot;
    if (!push_op(&p->ops, &p->ops_len, &p->ops_cap, op)) obj_unref(&tex->h);
    obj_unref(&p->h);
}

void nkg_quads(uint64_t pass, uint32_t first, uint32_t count) {
    if (count == 0) return;
    PassObj *p = (PassObj *)handle_retain(pass, OBJ_PASS);
    if (!p) return;
    CmdOp op;
    op.kind = OP_QUADS;
    op.u.quads.first = first;
    op.u.quads.count = count;
    push_op(&p->ops, &p->ops_len, &p->ops_cap, op);
    obj_unref(&p->h);
}

void nkg_end_pass(uint64_t pass) {
    PassObj *p = (PassObj *)handle_take(pass);
    if (!p) return;
    if (!p->ended) {
        p->ended = 1;
        CmdObj *c = p->cmd;
        pthread_mutex_lock(&c->lock);
        if (!c->committed) {
            CmdOp begin;
            begin.kind = OP_BEGIN_PASS;
            obj_retain(&p->target->h);
            begin.u.pass.target = p->target;
            begin.u.pass.clear = p->clear;
            begin.u.pass.r = p->r;
            begin.u.pass.g = p->g;
            begin.u.pass.b = p->b;
            begin.u.pass.a = p->a;
            if (push_op(&c->ops, &c->ops_len, &c->ops_cap, begin)) {
                for (size_t i = 0; i < p->ops_len; i++) {
                    if (!push_op(&c->ops, &c->ops_len, &c->ops_cap, p->ops[i])) {
                        free_cmd_ops(c->queue->dev, p->ops + i, p->ops_len - i);
                        break;
                    }
                }
                free(p->ops);
                p->ops = NULL;
                p->ops_len = 0;
                p->ops_cap = 0;
            } else {
                obj_unref(&begin.u.pass.target->h);
            }
        }
        pthread_mutex_unlock(&c->lock);
    }
    obj_unref(&p->h);
}

void nkg_make_mips(uint64_t commands, uint64_t texture) {
    CmdObj *c = (CmdObj *)handle_retain(commands, OBJ_COMMANDS);
    if (!c) return;
    TexObj *t = (TexObj *)handle_retain(texture, OBJ_TEXTURE);
    if (!t || t->levels < 2) {
        if (t) obj_unref(&t->h);
        obj_unref(&c->h);
        return;
    }
    pthread_mutex_lock(&c->lock);
    if (!c->committed) {
        CmdOp op;
        op.kind = OP_MAKE_MIPS;
        op.u.mips.tex = t;
        if (!push_op(&c->ops, &c->ops_len, &c->ops_cap, op)) obj_unref(&t->h);
    } else {
        obj_unref(&t->h);
    }
    pthread_mutex_unlock(&c->lock);
    obj_unref(&c->h);
}

uint32_t nkg_copy_whole(uint64_t commands, uint64_t from, uint64_t to) {
    CmdObj *c = (CmdObj *)handle_retain(commands, OBJ_COMMANDS);
    if (!c) return 0;
    TexObj *src = (TexObj *)handle_retain(from, OBJ_TEXTURE);
    TexObj *dst = (TexObj *)handle_retain(to, OBJ_TEXTURE);
    if (!src || !dst || src->w != dst->w || src->height != dst->height || src->format != dst->format) {
        if (src) obj_unref(&src->h);
        if (dst) obj_unref(&dst->h);
        obj_unref(&c->h);
        return 0;
    }
    uint32_t ok = 0;
    pthread_mutex_lock(&c->lock);
    if (!c->committed) {
        CmdOp op;
        op.kind = OP_COPY_WHOLE;
        op.u.copy.src = src;
        op.u.copy.dst = dst;
        if (push_op(&c->ops, &c->ops_len, &c->ops_cap, op)) {
            ok = 1;
        } else {
            obj_unref(&src->h);
            obj_unref(&dst->h);
        }
    } else {
        obj_unref(&src->h);
        obj_unref(&dst->h);
    }
    pthread_mutex_unlock(&c->lock);
    obj_unref(&c->h);
    return ok;
}

static void apply_blend(uint32_t blend) {
    switch (blend) {
        case NK_DRAW_REPLACE:
            g_api.glDisable(GL_BLEND);
            break;
        case NK_DRAW_ADD:
            g_api.glEnable(GL_BLEND);
            g_api.glBlendEquation(GL_FUNC_ADD);
            g_api.glBlendFunc(GL_ONE, GL_ONE);
            break;
        case NK_DRAW_MAX:
            g_api.glEnable(GL_BLEND);
            g_api.glBlendEquation(GL_MAX);
            g_api.glBlendFunc(GL_ONE, GL_ONE);
            break;
        case NK_DRAW_OVER:
        default:
            g_api.glEnable(GL_BLEND);
            g_api.glBlendEquation(GL_FUNC_ADD);
            g_api.glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            break;
    }
}

static size_t align_up(size_t v, size_t a) {
    if (a <= 1) return v;
    return (v + a - 1) / a * a;
}

void nkg_commit(uint64_t commands) {
    CmdObj *c = (CmdObj *)handle_retain(commands, OBJ_COMMANDS);
    if (!c) return;
    DeviceObj *dev = c->queue->dev;

    pthread_mutex_lock(&c->lock);
    if (c->committed) {
        pthread_mutex_unlock(&c->lock);
        obj_unref(&c->h);
        return;
    }
    c->committed = 1;
    pthread_mutex_unlock(&c->lock);

    ThreadCtx *tc = ensure_ctx(dev);
    if (!tc) {
        pthread_mutex_lock(&c->lock);
        c->state = 2;
        pthread_mutex_unlock(&c->lock);
        obj_unref(&c->h);
        return;
    }

    // Clear stale error state before replaying this command buffer.
    while (g_api.glGetError() != GL_NO_ERROR) {}

    c->submit_wall_ns = now_ns_monotonic();
    if (dev->has_timer_query) {
        GLuint q = 0;
        g_api.glGenQueriesEXT(1, &q);
        if (q) {
            c->timer_query = q;
            c->has_timer_query = 1;
            c->submit_thread = pthread_self();
            g_api.glBeginQueryEXT(GL_TIME_ELAPSED_EXT, q);
        }
    }

    // Track buffers uploaded in this commit so each buffer uploads once.
    BufObj **uploaded = NULL;
    size_t uploaded_len = 0, uploaded_cap = 0;
    TexObj **written = NULL;
    size_t written_len = 0, written_cap = 0;

    // Reserve scratch UBO for small() uploads.
    size_t need_ubo = 0;
    for (size_t i = 0; i < c->ops_len; i++) {
        if (c->ops[i].kind == OP_SMALL) {
            size_t len = c->ops[i].u.small.len < 16 ? 16 : c->ops[i].u.small.len;
            need_ubo += align_up(len, (size_t)dev->ubo_align);
        }
    }
    if (need_ubo > 0) {
        if (!tc->small_ubo) g_api.glGenBuffers(1, &tc->small_ubo);
        size_t alloc = need_ubo < 65536 ? 65536 : need_ubo;
        g_api.glBindBuffer(GL_UNIFORM_BUFFER, tc->small_ubo);
        g_api.glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)alloc, NULL, GL_STREAM_DRAW);
        tc->small_ubo_cap = alloc;
    }
    size_t ubo_off = 0;

    PipeObj *cur_pipe = NULL;
    int pass_ok = 0;
    int failed = 0;

    g_api.glBindVertexArray(tc->vao);
    g_api.glDisable(GL_SCISSOR_TEST);
    g_api.glDisable(GL_DEPTH_TEST);
    g_api.glDisable(GL_STENCIL_TEST);
    g_api.glDisable(GL_CULL_FACE);
    g_api.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    for (size_t i = 0; i < c->ops_len; i++) {
        CmdOp *op = &c->ops[i];
        switch (op->kind) {
            case OP_MAKE_MIPS: {
                TexObj *t = op->u.mips.tex;
                wait_tex_sync(tc, t);
                g_api.glBindTexture(GL_TEXTURE_2D, t->gl_tex);
                g_api.glGenerateMipmap(GL_TEXTURE_2D);
                if (written_len == written_cap) {
                    size_t nc = written_cap ? written_cap * 2 : 8;
                    TexObj **na = (TexObj **)realloc(written, nc * sizeof(TexObj *));
                    if (na) { written = na; written_cap = nc; }
                }
                if (written_len < written_cap) written[written_len++] = t;
                break;
            }
            case OP_COPY_WHOLE: {
                TexObj *src = op->u.copy.src;
                TexObj *dst = op->u.copy.dst;
                wait_tex_sync(tc, src);
                wait_tex_sync(tc, dst);
                g_api.glBindFramebuffer(GL_READ_FRAMEBUFFER, tc->copy_src_fbo);
                g_api.glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src->gl_tex, 0);
                g_api.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, tc->copy_dst_fbo);
                g_api.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst->gl_tex, 0);
                if (g_api.glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                    g_api.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                    g_api.glBlitFramebuffer(0, 0, (GLint)src->w, (GLint)src->height,
                                            0, 0, (GLint)dst->w, (GLint)dst->height,
                                            GL_COLOR_BUFFER_BIT, GL_NEAREST);
                } else {
                    failed = 1;
                }
                g_api.glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
                g_api.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
                if (written_len == written_cap) {
                    size_t nc = written_cap ? written_cap * 2 : 8;
                    TexObj **na = (TexObj **)realloc(written, nc * sizeof(TexObj *));
                    if (na) { written = na; written_cap = nc; }
                }
                if (written_len < written_cap) written[written_len++] = dst;
                break;
            }
            case OP_BEGIN_PASS: {
                TexObj *t = op->u.pass.target;
                wait_tex_sync(tc, t);
                g_api.glBindFramebuffer(GL_FRAMEBUFFER, tc->fbo);
                g_api.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->gl_tex, 0);
                if (g_api.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                    pass_ok = 0;
                    failed = 1;
                    break;
                }
                pass_ok = 1;
                cur_pipe = NULL;
                g_api.glViewport(0, 0, (GLsizei)t->w, (GLsizei)t->height);
                if (op->u.pass.clear) {
                    g_api.glClearColor(op->u.pass.r, op->u.pass.g, op->u.pass.b, op->u.pass.a);
                    g_api.glClear(GL_COLOR_BUFFER_BIT);
                }
                if (written_len == written_cap) {
                    size_t nc = written_cap ? written_cap * 2 : 8;
                    TexObj **na = (TexObj **)realloc(written, nc * sizeof(TexObj *));
                    if (na) { written = na; written_cap = nc; }
                }
                if (written_len < written_cap) written[written_len++] = t;
                break;
            }
            case OP_PIPELINE: {
                cur_pipe = op->u.pipe.pipe;
                g_api.glUseProgram(cur_pipe->prog);
                apply_blend(cur_pipe->blend);
                break;
            }
            case OP_BUFFER: {
                BufObj *b = op->u.buf.buf;
                int seen = 0;
                for (size_t j = 0; j < uploaded_len; j++) {
                    if (uploaded[j] == b) { seen = 1; break; }
                }
                if (!seen) {
                    if (!b->gl_buf) g_api.glGenBuffers(1, &b->gl_buf);
                    g_api.glBindBuffer(GL_SHADER_STORAGE_BUFFER, b->gl_buf);
                    uint64_t sz = b->size > 0 ? b->size : 16;
                    if (b->gl_cap < sz) {
                        g_api.glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)sz,
                                           b->size > 0 ? b->cpu_data : NULL, GL_STREAM_DRAW);
                        b->gl_cap = sz;
                    } else if (b->size > 0) {
                        g_api.glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)b->size, b->cpu_data);
                    }
                    if (uploaded_len == uploaded_cap) {
                        size_t nc = uploaded_cap ? uploaded_cap * 2 : 8;
                        BufObj **na = (BufObj **)realloc(uploaded, nc * sizeof(BufObj *));
                        if (na) { uploaded = na; uploaded_cap = nc; }
                    }
                    if (uploaded_len < uploaded_cap) uploaded[uploaded_len++] = b;
                }
                if (b->gl_buf && op->u.buf.offset < b->size) {
                    g_api.glBindBufferRange(GL_SHADER_STORAGE_BUFFER, op->u.buf.slot, b->gl_buf,
                                            (GLintptr)op->u.buf.offset,
                                            (GLsizeiptr)(b->size - op->u.buf.offset));
                }
                break;
            }
            case OP_SMALL: {
                if (tc->small_ubo) {
                    size_t raw_len = op->u.small.len;
                    size_t padded = raw_len < 16 ? 16 : raw_len;
                    uint8_t pad[16] = { 0 };
                    g_api.glBindBuffer(GL_UNIFORM_BUFFER, tc->small_ubo);
                    if (raw_len < 16) {
                        memcpy(pad, op->u.small.data, raw_len);
                        g_api.glBufferSubData(GL_UNIFORM_BUFFER, (GLintptr)ubo_off, 16, pad);
                    } else {
                        g_api.glBufferSubData(GL_UNIFORM_BUFFER, (GLintptr)ubo_off, (GLsizeiptr)raw_len,
                                              op->u.small.data);
                    }
                    g_api.glBindBufferRange(GL_UNIFORM_BUFFER, op->u.small.slot, tc->small_ubo,
                                            (GLintptr)ubo_off, (GLsizeiptr)padded);
                    ubo_off += align_up(padded, (size_t)dev->ubo_align);
                }
                break;
            }
            case OP_TEXTURE: {
                TexObj *t = op->u.tex.tex;
                wait_tex_sync(tc, t);
                uint32_t slot = op->u.tex.slot;
                if (slot < 3) {
                    g_api.glActiveTexture(GL_TEXTURE0 + slot);
                    g_api.glBindTexture(GL_TEXTURE_2D, t->gl_tex);
                    g_api.glBindSampler(slot, tc->samplers[slot]);
                    if (slot == 0) {
                        // Also bind image on units 3, 4, 5 for repeat, mirror, and clamp_to_zero.
                        for (uint32_t u = 3; u <= 5; u++) {
                            g_api.glActiveTexture(GL_TEXTURE0 + u);
                            g_api.glBindTexture(GL_TEXTURE_2D, t->gl_tex);
                            g_api.glBindSampler(u, tc->samplers[u]);
                        }
                    }
                }
                break;
            }
            case OP_QUADS: {
                if (pass_ok && cur_pipe && op->u.quads.count > 0) {
                    if (cur_pipe->loc_base_instance >= 0) {
                        g_api.glUniform1ui(cur_pipe->loc_base_instance, op->u.quads.first);
                    }
                    g_api.glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei)op->u.quads.count);
                }
                break;
            }
        }
    }

    g_api.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (c->has_timer_query && c->timer_query) {
        g_api.glEndQueryEXT(GL_TIME_ELAPSED_EXT);
    }

    GLsync fence = g_api.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    g_api.glFlush();

    SyncWrap *sw = NULL;
    if (fence) {
        sw = (SyncWrap *)calloc(1, sizeof(SyncWrap));
        if (sw) {
            atomic_init(&sw->refs, 1);
            sw->sync = fence;
            sw->submit_ctx = tc;
        } else {
            g_api.glDeleteSync(fence);
        }
    }

    if (sw) {
        for (size_t i = 0; i < written_len; i++) set_tex_sync(written[i], sw);
    }

    GLenum err = g_api.glGetError();
    pthread_mutex_lock(&c->lock);
    c->fence = sw;
    if (failed || err != GL_NO_ERROR) c->state = 2;
    else if (!sw) c->state = 1;
    pthread_mutex_unlock(&c->lock);

    free(uploaded);
    free(written);
    obj_unref(&c->h);
}

static void finish_timer_query(CmdObj *c, DeviceObj *dev) {
    if (!c->has_timer_query || !c->timer_query) return;
    if (!pthread_equal(pthread_self(), c->submit_thread)) return;
    if (!ensure_ctx(dev)) return;
    GLuint64 ns = 0;
    g_api.glGetQueryObjectui64vEXT(c->timer_query, GL_QUERY_RESULT_EXT, &ns);
    g_api.glDeleteQueriesEXT(1, &c->timer_query);
    c->timer_query = 0;
    c->gpu_time_ns = (uint64_t)ns;
}

void nkg_wait(uint64_t commands) {
    CmdObj *c = (CmdObj *)handle_retain(commands, OBJ_COMMANDS);
    if (!c) return;
    DeviceObj *dev = c->queue->dev;

    pthread_mutex_lock(&c->lock);
    int committed = c->committed;
    int st = c->state;
    SyncWrap *sw = c->fence;
    if (sw) sync_retain(sw);
    pthread_mutex_unlock(&c->lock);

    if (!committed || st != 0) {
        if (st == 1) finish_timer_query(c, dev);
        sync_unref(dev, sw);
        obj_unref(&c->h);
        return;
    }

    if (sw && sw->sync && ensure_ctx(dev)) {
        GLenum res = g_api.glClientWaitSync(sw->sync, GL_SYNC_FLUSH_COMMANDS_BIT, 10000000000ull);
        int next = (res == GL_ALREADY_SIGNALED || res == GL_CONDITION_SATISFIED) ? 1 : 2;
        pthread_mutex_lock(&c->lock);
        if (c->state == 0) c->state = next;
        if (c->gpu_time_ns == 0 && next == 1) {
            uint64_t dt = now_ns_monotonic() - c->submit_wall_ns;
            c->gpu_time_ns = dt;
        }
        pthread_mutex_unlock(&c->lock);
        if (next == 1) finish_timer_query(c, dev);
    } else {
        pthread_mutex_lock(&c->lock);
        if (c->state == 0) c->state = 2;
        pthread_mutex_unlock(&c->lock);
    }

    sync_unref(dev, sw);
    obj_unref(&c->h);
}

uint32_t nkg_state(uint64_t commands) {
    CmdObj *c = (CmdObj *)handle_retain(commands, OBJ_COMMANDS);
    if (!c) return 2;
    DeviceObj *dev = c->queue->dev;

    pthread_mutex_lock(&c->lock);
    int committed = c->committed;
    int st = c->state;
    SyncWrap *sw = c->fence;
    if (sw) sync_retain(sw);
    pthread_mutex_unlock(&c->lock);

    if (!committed) {
        sync_unref(dev, sw);
        obj_unref(&c->h);
        return 0;
    }
    if (st == 0 && sw && sw->sync && ensure_ctx(dev)) {
        GLenum res = g_api.glClientWaitSync(sw->sync, 0, 0);
        if (res == GL_ALREADY_SIGNALED || res == GL_CONDITION_SATISFIED) st = 1;
        else if (res == GL_WAIT_FAILED) st = 2;
        if (st != 0) {
            pthread_mutex_lock(&c->lock);
            if (c->state == 0) c->state = st;
            pthread_mutex_unlock(&c->lock);
            if (st == 1) finish_timer_query(c, dev);
        }
    }

    sync_unref(dev, sw);
    obj_unref(&c->h);
    return (uint32_t)st;
}

uint64_t nkg_time_ns(uint64_t commands) {
    CmdObj *c = (CmdObj *)handle_retain(commands, OBJ_COMMANDS);
    if (!c) return 0;
    pthread_mutex_lock(&c->lock);
    uint64_t ns = c->gpu_time_ns;
    pthread_mutex_unlock(&c->lock);
    obj_unref(&c->h);
    return ns;
}

// ---- Window integration (linux.h + metal_device / metal_queue) --------------

static pthread_mutex_t g_win_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_win_dev = 0;
static uint64_t g_win_queue = 0;
static void *g_win_egl = NULL;
static EGLSurface g_win_surf = EGL_NO_SURFACE;
static uint32_t g_win_w = 0;
static uint32_t g_win_h = 0;
static uint32_t g_win_drawable = 0;
static uint32_t g_win_draw_w = 0;
static uint32_t g_win_draw_h = 0;
static int g_win_swap_set = 0;

static const char *PRESENT_VS =
    "#version 310 es\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "    vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
    "    v_uv = vec2(p.x, 1.0 - p.y);\n" // flip Y from top-left texture to bottom-left window
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

static const char *PRESENT_FS =
    "#version 310 es\n"
    "precision highp float;\n"
    "in vec2 v_uv;\n"
    "layout(binding = 0) uniform sampler2D u_tex;\n"
    "out vec4 out_color;\n"
    "void main() { out_color = texture(u_tex, v_uv); }\n";

static GLuint ensure_present_prog(DeviceObj *dev) {
    if (dev->present_prog) return dev->present_prog;
    GLuint vs = compile_stage(dev, GL_VERTEX_SHADER, PRESENT_VS, NULL, NULL, 0, NULL);
    GLuint fs = compile_stage(dev, GL_FRAGMENT_SHADER, PRESENT_FS, NULL, NULL, 0, NULL);
    if (!vs || !fs) {
        if (vs) g_api.glDeleteShader(vs);
        if (fs) g_api.glDeleteShader(fs);
        return 0;
    }
    GLuint prog = g_api.glCreateProgram();
    g_api.glAttachShader(prog, vs);
    g_api.glAttachShader(prog, fs);
    g_api.glLinkProgram(prog);
    g_api.glDeleteShader(vs);
    g_api.glDeleteShader(fs);
    GLint ok = 0;
    g_api.glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        g_api.glDeleteProgram(prog);
        return 0;
    }
    dev->present_prog = prog;
    return prog;
}

uint64_t nkg_window_device(void) {
    pthread_mutex_lock(&g_win_lock);
    uint64_t d = g_win_dev;
    pthread_mutex_unlock(&g_win_lock);
    return d;
}

uint64_t nkg_window_queue(void) {
    pthread_mutex_lock(&g_win_lock);
    uint64_t q = g_win_queue;
    pthread_mutex_unlock(&g_win_lock);
    return q;
}

int nkg_attach(void) {
    pthread_mutex_lock(&g_win_lock);
    if (g_win_surf != EGL_NO_SURFACE) {
        pthread_mutex_unlock(&g_win_lock);
        return 1;
    }
    if (!nkw_display || !nkw_surface) {
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }
    void *wld = nkw_display();
    void *wls = nkw_surface();
    if (!wld || !wls) {
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }
    if (!load_api() || !load_wayland_egl() || !g_api.eglGetPlatformDisplayEXT) {
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }

    // Create the window device on the Wayland EGLDisplay so all resources live on it.
    EGLDisplay dpy = g_api.eglGetPlatformDisplayEXT(EGL_PLATFORM_WAYLAND_KHR, wld, NULL);
    DeviceObj *dev = create_device_on_display(dpy, 1, allow_software_env());
    if (!dev) {
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }
    int init_w = g_win_w ? (int)g_win_w : 1;
    int init_h = g_win_h ? (int)g_win_h : 1;
    void *wl_egl = g_api.wl_egl_window_create(wls, init_w, init_h);
    if (!wl_egl) {
        obj_unref(&dev->h);
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }
    EGLSurface surf = g_api.eglCreateWindowSurface(dev->dpy, dev->cfg, (EGLNativeWindowType)wl_egl, NULL);
    if (surf == EGL_NO_SURFACE) {
        g_api.wl_egl_window_destroy(wl_egl);
        obj_unref(&dev->h);
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }

    uint32_t dev_h = handle_alloc(&dev->h);
    if (!dev_h) {
        g_api.eglDestroySurface(dev->dpy, surf);
        g_api.wl_egl_window_destroy(wl_egl);
        obj_unref(&dev->h);
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }
    uint64_t q_h = nkg_new_queue(dev_h);
    if (!q_h) {
        g_api.eglDestroySurface(dev->dpy, surf);
        g_api.wl_egl_window_destroy(wl_egl);
        nkg_free(dev_h);
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }

    g_win_dev = dev_h;
    g_win_queue = q_h;
    g_win_egl = wl_egl;
    g_win_surf = surf;
    g_win_swap_set = 0;
    pthread_mutex_unlock(&g_win_lock);
    return 1;
}

void nkg_resize(uint32_t w, uint32_t h) {
    pthread_mutex_lock(&g_win_lock);
    g_win_w = w;
    g_win_h = h;
    if (g_win_egl && w > 0 && h > 0) {
        g_api.wl_egl_window_resize(g_win_egl, (int)w, (int)h, 0, 0);
    }
    pthread_mutex_unlock(&g_win_lock);
}

uint32_t nkg_drawable(uint32_t *w, uint32_t *h) {
    if (w) *w = 0;
    if (h) *h = 0;
    pthread_mutex_lock(&g_win_lock);
    if (!g_win_dev || g_win_surf == EGL_NO_SURFACE || g_win_w == 0 || g_win_h == 0) {
        pthread_mutex_unlock(&g_win_lock);
        return 0;
    }
    if (g_win_drawable == 0 || g_win_draw_w != g_win_w || g_win_draw_h != g_win_h) {
        uint32_t old = g_win_drawable;
        uint64_t dev_h = g_win_dev;
        uint32_t nw = g_win_w, nh = g_win_h;
        g_win_drawable = 0;
        g_win_draw_w = 0;
        g_win_draw_h = 0;
        pthread_mutex_unlock(&g_win_lock);
        if (old) nkg_free(old);
        uint64_t made = nkg_new_texture(dev_h, NK_PX_COLOR, nw, nh, 0, 1);
        pthread_mutex_lock(&g_win_lock);
        if (made == 0 || g_win_dev != dev_h || g_win_w != nw || g_win_h != nh) {
            pthread_mutex_unlock(&g_win_lock);
            if (made) nkg_free(made);
            return 0;
        }
        g_win_drawable = (uint32_t)made;
        g_win_draw_w = nw;
        g_win_draw_h = nh;
    }
    uint32_t tex = g_win_drawable;
    if (w) *w = g_win_draw_w;
    if (h) *h = g_win_draw_h;
    pthread_mutex_unlock(&g_win_lock);
    return tex;
}

int nkg_present(void) {
    pthread_mutex_lock(&g_win_lock);
    uint64_t dev_h = g_win_dev;
    uint32_t tex_h = g_win_drawable;
    EGLSurface surf = g_win_surf;
    uint32_t w = g_win_draw_w, h = g_win_draw_h;
    int need_interval = !g_win_swap_set;
    pthread_mutex_unlock(&g_win_lock);

    if (!dev_h || !tex_h || surf == EGL_NO_SURFACE || w == 0 || h == 0) return 0;
    DeviceObj *dev = (DeviceObj *)handle_retain(dev_h, OBJ_DEVICE);
    TexObj *tex = (TexObj *)handle_retain(tex_h, OBJ_TEXTURE);
    if (!dev || !tex) {
        if (tex) obj_unref(&tex->h);
        if (dev) dev_user_unref(dev);
        return 0;
    }
    ThreadCtx *tc = ensure_ctx(dev);
    if (!tc) {
        obj_unref(&tex->h);
        dev_user_unref(dev);
        return 0;
    }
    GLuint prog = ensure_present_prog(dev);
    if (!prog) {
        obj_unref(&tex->h);
        dev_user_unref(dev);
        return 0;
    }
    wait_tex_sync(tc, tex);

    if (!g_api.eglMakeCurrent(dev->dpy, surf, surf, tc->ctx)) {
        obj_unref(&tex->h);
        dev_user_unref(dev);
        return 0;
    }
    if (need_interval) {
        g_api.eglSwapInterval(dev->dpy, 0);
        pthread_mutex_lock(&g_win_lock);
        g_win_swap_set = 1;
        pthread_mutex_unlock(&g_win_lock);
    }

    g_api.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_api.glViewport(0, 0, (GLsizei)w, (GLsizei)h);
    g_api.glDisable(GL_BLEND);
    g_api.glDisable(GL_SCISSOR_TEST);
    g_api.glDisable(GL_DEPTH_TEST);
    g_api.glDisable(GL_CULL_FACE);
    g_api.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    g_api.glUseProgram(prog);
    g_api.glBindVertexArray(tc->vao);
    g_api.glActiveTexture(GL_TEXTURE0);
    g_api.glBindTexture(GL_TEXTURE_2D, tex->gl_tex);
    g_api.glBindSampler(0, tc->samplers[2]); // nearest 1:1 copy
    g_api.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    EGLBoolean swapped = g_api.eglSwapBuffers(dev->dpy, surf);

    // Restore offscreen surface so detach never destroys a bound surface.
    g_api.eglMakeCurrent(dev->dpy, tc->surf, tc->surf, tc->ctx);

    obj_unref(&tex->h);
    dev_user_unref(dev);
    return swapped ? 1 : 0;
}

void nkg_detach(void) {
    pthread_mutex_lock(&g_win_lock);
    uint64_t dev_h = g_win_dev;
    uint64_t q_h = g_win_queue;
    uint32_t tex_h = g_win_drawable;
    void *wl_egl = g_win_egl;
    EGLSurface surf = g_win_surf;
    g_win_dev = 0;
    g_win_queue = 0;
    g_win_drawable = 0;
    g_win_draw_w = 0;
    g_win_draw_h = 0;
    g_win_egl = NULL;
    g_win_surf = EGL_NO_SURFACE;
    g_win_swap_set = 0;
    pthread_mutex_unlock(&g_win_lock);

    if (tex_h) nkg_free(tex_h);
    if (dev_h) {
        DeviceObj *dev = (DeviceObj *)handle_retain(dev_h, OBJ_DEVICE);
        if (dev) {
            if (surf != EGL_NO_SURFACE) g_api.eglDestroySurface(dev->dpy, surf);
            dev_user_unref(dev);
        }
    }
    if (wl_egl && g_api.wl_egl_window_destroy) g_api.wl_egl_window_destroy(wl_egl);
    if (q_h) nkg_free(q_h);
    if (dev_h) nkg_free(dev_h);
}

#endif // __linux__
