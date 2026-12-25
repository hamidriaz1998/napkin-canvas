#ifdef __linux__

#define _GNU_SOURCE

#include "linux.h"
#include "wl_dyn.h"

#include "wayland/wayland-client-protocol.h"
#include "wayland/xdg-shell-client-protocol.h"
#include "wayland/xdg-decoration-unstable-v1-client-protocol.h"
#include "wayland/viewporter-client-protocol.h"
#include "wayland/fractional-scale-v1-client-protocol.h"
#include "wayland/tablet-v2-client-protocol.h"
#include "wayland/cursor-shape-v1-client-protocol.h"
#include "wayland/pointer-gestures-unstable-v1-client-protocol.h"
#include "wayland/text-input-unstable-v3-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Weak hooks implemented by linux_gl.c when present.
extern int nkg_attach(void) __attribute__((weak));
extern void nkg_resize(uint32_t w, uint32_t h) __attribute__((weak));
extern uint32_t nkg_drawable(uint32_t *w, uint32_t *h) __attribute__((weak));
extern int nkg_present(void) __attribute__((weak));
extern void nkg_detach(void) __attribute__((weak));

// Event kinds matching pkg/mac/window.blood.
enum {
    NKW_EV_NONE = 0,
    NKW_EV_WOKEN = 1,
    NKW_EV_REDRAW = 2,
    NKW_EV_CLOSE = 3,
    NKW_EV_QUIT = 4,
    NKW_EV_RESIZED = 5,
    NKW_EV_SCALE_CHANGED = 6,
    NKW_EV_FOCUSED = 7,
    NKW_EV_OCCLUDED = 8,
    NKW_EV_THEME = 9,
    NKW_EV_POINTER_MOVED = 10,
    NKW_EV_POINTER_ENTER = 11,
    NKW_EV_POINTER_LEAVE = 12,
    NKW_EV_POINTER_BUTTON = 13,
    NKW_EV_WHEEL = 14,
    NKW_EV_PINCH = 15,
    NKW_EV_KEY = 16,
    NKW_EV_MODS = 17,
    NKW_EV_IME_PREEDIT = 18,
    NKW_EV_IME_COMMIT = 19,
    NKW_EV_OPEN_FILES = 20,
    NKW_EV_DIALOG_CLOSED = 21,
};

// Mouse buttons matching mac.MouseButton
enum {
    NKW_BTN_LEFT = 0,
    NKW_BTN_RIGHT = 1,
    NKW_BTN_MIDDLE = 2,
    NKW_BTN_BACK = 3,
    NKW_BTN_FORWARD = 4,
    NKW_BTN_OTHER = 5,
};

// TouchPhase
enum {
    NKW_PHASE_STARTED = 0,
    NKW_PHASE_MOVED = 1,
    NKW_PHASE_ENDED = 2,
    NKW_PHASE_CANCELLED = 3,
};

// ScrollSource
enum {
    NKW_SRC_WHEEL = 0,
    NKW_SRC_FINGER = 1,
    NKW_SRC_MOMENTUM = 2,
};

#define NKW_REDRAW_FALLBACK_NS 50000000ULL
#define NKW_MAX_AHEAD 64
#define NKW_MAX_DIM 16384u
#define NKW_MAX_TEXT (16u * 1024u * 1024u)
#define NKW_SHM_BUFS 3
#define NKW_QUEUE_CAP 256

typedef struct {
    int32_t kind;
    int32_t i1;
    int32_t i2;
    uint32_t u1;
    uint32_t u2;
    uint64_t token;
    double x;
    double y;
    double dx;
    double dy;
    uint32_t text_len;
    uint32_t text2_len;
    uint32_t text3_len;
} NkwEvent;

typedef struct {
    NkwEvent ev;
    char *t1;
    char *t2;
    char *t3;
} NkwQueued;

typedef struct {
    struct wl_buffer *buffer;
    uint8_t *data;
    size_t size;
    uint32_t width;
    uint32_t height;
    int busy;
    int fd;
} NkwShmBuf;

typedef struct {
    pthread_mutex_t wake_lock;
    int wake_fd;
    atomic_int woken;

    void *wl_lib;
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    struct wl_callback *frame_cb;

    int open;
    int configured;
    int initial_configure_seen;
    int gl_attached;
    int pending_drawable;
    int has_shm_argb8888;
    int fullscreen;
    int pending_fullscreen;
    int activated;
    int suspended;
    int theme; // 0=light, 1=dark
    double refresh_hz;
    pthread_t main_thread;

    // Geometry: logical points + integer/fractional scale.
    double logical_w;
    double logical_h;
    double pending_w;
    double pending_h;
    int has_pending_size;
    int32_t int_scale;
    double scale;
    uint32_t px_w;
    uint32_t px_h;

    // Redraw pacing (mirrors Mac state.blood).
    int redraw_pending;
    int redraw_due;
    uint64_t redraw_requested_ns;
    uint64_t last_frame_ns;
    uint32_t delivered_ahead;

    // Pointer state.
    double ptr_x;
    double ptr_y;
    uint64_t last_click_ms;
    uint32_t last_click_btn;
    double last_click_x;
    double last_click_y;
    uint32_t click_count;
    int axis_active;
    int axis_source; // -1 unknown, 0 wheel, 1 finger, 2 continuous
    double axis_dx;
    double axis_dy;
    int axis_discrete_x;
    int axis_discrete_y;
    int has_axis_dx;
    int has_axis_dy;

    // Double-buffered wl_shm buffers.
    NkwShmBuf shm_bufs[NKW_SHM_BUFS];

    // Event ring buffer + last-returned event texts.
    NkwQueued queue[NKW_QUEUE_CAP];
    size_t q_head;
    size_t q_len;
    char *last_t[3];
    uint32_t last_t_len[3];
} NkwState;

static NkwState g_nkw = {
    .wake_lock = PTHREAD_MUTEX_INITIALIZER,
    .wake_fd = -1,
    .int_scale = 1,
    .scale = 1.0,
    .refresh_hz = 60.0,
    .axis_source = -1,
};

uint64_t nkw_now_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint64_t nkw_now_ms(void) {
    return nkw_now_ns() / 1000000ULL;
}

static void nkw_ensure_wake_fd(void) {
    pthread_mutex_lock(&g_nkw.wake_lock);
    if (g_nkw.wake_fd < 0) {
        int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (fd >= 0) g_nkw.wake_fd = fd;
    }
    pthread_mutex_unlock(&g_nkw.wake_lock);
}

void nkw_wake(void) {
    atomic_store_explicit(&g_nkw.woken, 1, memory_order_release);
    pthread_mutex_lock(&g_nkw.wake_lock);
    int fd = g_nkw.wake_fd;
    if (fd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(fd, &one, sizeof(one));
        (void)r;
    }
    pthread_mutex_unlock(&g_nkw.wake_lock);
}

static void nkw_drain_wake_fd(void) {
    if (g_nkw.wake_fd < 0) return;
    uint64_t v = 0;
    while (read(g_nkw.wake_fd, &v, sizeof(v)) == (ssize_t)sizeof(v)) {}
}

// -- Queue helpers ------------------------------------------------------------

static void nkw_free_queued(NkwQueued *q) {
    free(q->t1);
    free(q->t2);
    free(q->t3);
    q->t1 = q->t2 = q->t3 = NULL;
}

static void nkw_clear_queue(void) {
    while (g_nkw.q_len > 0) {
        NkwQueued *q = &g_nkw.queue[g_nkw.q_head];
        nkw_free_queued(q);
        g_nkw.q_head = (g_nkw.q_head + 1) % NKW_QUEUE_CAP;
        g_nkw.q_len--;
    }
    for (int i = 0; i < 3; i++) {
        free(g_nkw.last_t[i]);
        g_nkw.last_t[i] = NULL;
        g_nkw.last_t_len[i] = 0;
    }
}

static void nkw_push_event(NkwEvent ev, const char *t1, uint32_t l1,
                           const char *t2, uint32_t l2,
                           const char *t3, uint32_t l3) {
    // Coalesce consecutive pointer moves to keep queue bounded and snappy.
    if (ev.kind == NKW_EV_POINTER_MOVED && g_nkw.q_len > 0) {
        size_t last_idx = (g_nkw.q_head + g_nkw.q_len - 1) % NKW_QUEUE_CAP;
        if (g_nkw.queue[last_idx].ev.kind == NKW_EV_POINTER_MOVED) {
            g_nkw.queue[last_idx].ev.x = ev.x;
            g_nkw.queue[last_idx].ev.y = ev.y;
            return;
        }
    }
    if (g_nkw.q_len >= NKW_QUEUE_CAP) {
        // Drop oldest coalescable pointer move, otherwise drop oldest event.
        size_t drop = g_nkw.q_head;
        nkw_free_queued(&g_nkw.queue[drop]);
        g_nkw.q_head = (g_nkw.q_head + 1) % NKW_QUEUE_CAP;
        g_nkw.q_len--;
    }
    ev.text_len = l1;
    ev.text2_len = l2;
    ev.text3_len = l3;
    NkwQueued q;
    memset(&q, 0, sizeof(q));
    q.ev = ev;
    if (t1 && l1 > 0 && l1 <= NKW_MAX_TEXT) {
        q.t1 = malloc(l1);
        if (q.t1) memcpy(q.t1, t1, l1); else q.ev.text_len = 0;
    } else {
        q.ev.text_len = 0;
    }
    if (t2 && l2 > 0 && l2 <= NKW_MAX_TEXT) {
        q.t2 = malloc(l2);
        if (q.t2) memcpy(q.t2, t2, l2); else q.ev.text2_len = 0;
    } else {
        q.ev.text2_len = 0;
    }
    if (t3 && l3 > 0 && l3 <= NKW_MAX_TEXT) {
        q.t3 = malloc(l3);
        if (q.t3) memcpy(q.t3, t3, l3); else q.ev.text3_len = 0;
    } else {
        q.ev.text3_len = 0;
    }
    size_t tail = (g_nkw.q_head + g_nkw.q_len) % NKW_QUEUE_CAP;
    g_nkw.queue[tail] = q;
    g_nkw.q_len++;
}

static void nkw_push_simple(int32_t kind) {
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = kind;
    nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
}

static void nkw_take_wake(void) {
    if (atomic_exchange_explicit(&g_nkw.woken, 0, memory_order_acq_rel) == 0) return;
    nkw_drain_wake_fd();
    for (size_t i = 0; i < g_nkw.q_len; i++) {
        size_t idx = (g_nkw.q_head + i) % NKW_QUEUE_CAP;
        if (g_nkw.queue[idx].ev.kind == NKW_EV_WOKEN) return;
    }
    nkw_push_simple(NKW_EV_WOKEN);
}

// -- Geometry & redraw pacing -------------------------------------------------

static void nkw_recompute_metrics(int emit_scale_event) {
    double scale = g_nkw.scale > 0.0 ? g_nkw.scale : 1.0;
    double lw = g_nkw.logical_w > 1.0 ? g_nkw.logical_w : 1.0;
    double lh = g_nkw.logical_h > 1.0 ? g_nkw.logical_h : 1.0;
    uint32_t nw = (uint32_t)llround(lw * scale);
    uint32_t nh = (uint32_t)llround(lh * scale);
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    if (nw > NKW_MAX_DIM) nw = NKW_MAX_DIM;
    if (nh > NKW_MAX_DIM) nh = NKW_MAX_DIM;
    int changed = (nw != g_nkw.px_w || nh != g_nkw.px_h);
    g_nkw.px_w = nw;
    g_nkw.px_h = nh;
    if (g_nkw.gl_attached && nkg_resize && changed) {
        nkg_resize(nw, nh);
    }
    if (emit_scale_event) {
        NkwEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = NKW_EV_SCALE_CHANGED;
        ev.u1 = nw;
        ev.u2 = nh;
        ev.x = scale;
        nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
    } else if (changed) {
        NkwEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = NKW_EV_RESIZED;
        ev.u1 = nw;
        ev.u2 = nh;
        ev.x = scale;
        nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
    }
}

void nkw_request_redraw(void) {
    if (!g_nkw.open || g_nkw.redraw_pending) return;
    uint64_t now = nkw_now_ns();
    double hz = g_nkw.refresh_hz > 1.0 ? g_nkw.refresh_hz : 60.0;
    uint64_t frame_ns = (uint64_t)(1e9 / hz);
    g_nkw.redraw_pending = 1;
    g_nkw.redraw_requested_ns = now;
    if (!g_nkw.frame_cb || now - g_nkw.last_frame_ns > frame_ns * 3 / 2) {
        g_nkw.redraw_due = 1;
    }
}

static void on_frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)data;
    (void)time;
    if (cb == g_nkw.frame_cb) g_nkw.frame_cb = NULL;
    wl_callback_destroy(cb);
    if (g_nkw.redraw_pending) {
        g_nkw.redraw_due = 1;
    }
}

static const struct wl_callback_listener frame_listener = {
    .done = on_frame_done,
};

static void nkw_request_frame_cb(void) {
    if (!g_nkw.surface || g_nkw.frame_cb) return;
    g_nkw.frame_cb = wl_surface_frame(g_nkw.surface);
    if (g_nkw.frame_cb) {
        wl_callback_add_listener(g_nkw.frame_cb, &frame_listener, NULL);
    }
}

// -- wl_shm buffers -----------------------------------------------------------

static void nkw_free_shm_buf(NkwShmBuf *b) {
    if (b->buffer) {
        wl_buffer_destroy(b->buffer);
        b->buffer = NULL;
    }
    if (b->data && b->data != MAP_FAILED && b->size > 0) {
        munmap(b->data, b->size);
    }
    b->data = NULL;
    b->size = 0;
    if (b->fd >= 0) {
        close(b->fd);
        b->fd = -1;
    }
    b->width = 0;
    b->height = 0;
    b->busy = 0;
}

static void nkw_free_all_shm_bufs(void) {
    for (int i = 0; i < NKW_SHM_BUFS; i++) nkw_free_shm_buf(&g_nkw.shm_bufs[i]);
}

static void on_buffer_release(void *data, struct wl_buffer *buffer) {
    (void)buffer;
    NkwShmBuf *b = (NkwShmBuf *)data;
    b->busy = 0;
}

static const struct wl_buffer_listener buffer_listener = {
    .release = on_buffer_release,
};

static int nkw_alloc_shm_buf(NkwShmBuf *b, uint32_t w, uint32_t h) {
    nkw_free_shm_buf(b);
    if (!g_nkw.shm || w == 0 || h == 0 || w > NKW_MAX_DIM || h > NKW_MAX_DIM) return 0;
    size_t stride = (size_t)w * 4u;
    size_t size = stride * (size_t)h;
    int fd = memfd_create("napkin-shm", MFD_CLOEXEC);
    if (fd < 0) return 0;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return 0;
    }
    uint8_t *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return 0;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_nkw.shm, fd, (int32_t)size);
    if (!pool) {
        munmap(data, size);
        close(fd);
        return 0;
    }
    // Napkin Canvas renders premultiplied BGRA8 (matches WL_SHM_FORMAT_ARGB8888 on little-endian).
    struct wl_buffer *buf = wl_shm_pool_create_buffer(
        pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!buf) {
        munmap(data, size);
        close(fd);
        return 0;
    }
    wl_buffer_add_listener(buf, &buffer_listener, b);
    b->buffer = buf;
    b->data = data;
    b->size = size;
    b->width = w;
    b->height = h;
    b->busy = 0;
    b->fd = fd;
    return 1;
}

static NkwShmBuf *nkw_acquire_shm_buf(uint32_t w, uint32_t h) {
    for (int i = 0; i < NKW_SHM_BUFS; i++) {
        NkwShmBuf *b = &g_nkw.shm_bufs[i];
        if (!b->busy) {
            if (b->buffer && b->width == w && b->height == h) return b;
            if (nkw_alloc_shm_buf(b, w, h)) return b;
            return NULL;
        }
    }
    return NULL;
}

// -- Pointer helpers ----------------------------------------------------------

uint32_t nkw_test_click_count(uint64_t last_ms, uint32_t last_btn, double last_x, double last_y,
                              uint32_t last_count, uint64_t now_ms, uint32_t btn, double x, double y) {
    double dx = x - last_x;
    double dy = y - last_y;
    if (btn == last_btn && now_ms >= last_ms && (now_ms - last_ms) <= 400 && (dx * dx + dy * dy) <= 25.0) {
        return last_count + 1;
    }
    return 1;
}

static int32_t map_evdev_button(uint32_t btn, uint32_t *other) {
    *other = 0;
    switch (btn) {
        case BTN_LEFT:    return NKW_BTN_LEFT;
        case BTN_RIGHT:   return NKW_BTN_RIGHT;
        case BTN_MIDDLE:  return NKW_BTN_MIDDLE;
        case BTN_SIDE:    return NKW_BTN_BACK;
        case BTN_EXTRA:   return NKW_BTN_FORWARD;
        default:
            *other = btn;
            return NKW_BTN_OTHER;
    }
}

static void on_pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)pointer; (void)serial;
    if (surface != g_nkw.surface) return;
    g_nkw.ptr_x = wl_fixed_to_double(sx);
    g_nkw.ptr_y = wl_fixed_to_double(sy);
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = NKW_EV_POINTER_ENTER;
    ev.x = g_nkw.ptr_x;
    ev.y = g_nkw.ptr_y;
    nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
}

static void on_pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface) {
    (void)data; (void)pointer; (void)serial; (void)surface;
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = NKW_EV_POINTER_LEAVE;
    ev.x = g_nkw.ptr_x;
    ev.y = g_nkw.ptr_y;
    nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
}

static void on_pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time,
                              wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)pointer; (void)time;
    g_nkw.ptr_x = wl_fixed_to_double(sx);
    g_nkw.ptr_y = wl_fixed_to_double(sy);
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = NKW_EV_POINTER_MOVED;
    ev.x = g_nkw.ptr_x;
    ev.y = g_nkw.ptr_y;
    nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
}

static void on_pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial,
                              uint32_t time, uint32_t button, uint32_t state) {
    (void)data; (void)pointer; (void)serial; (void)time;
    int pressed = (state == WL_POINTER_BUTTON_STATE_PRESSED);
    uint32_t other = 0;
    int32_t mb = map_evdev_button(button, &other);
    uint32_t clicks = 1;
    if (pressed) {
        uint64_t now = nkw_now_ms();
        clicks = nkw_test_click_count(g_nkw.last_click_ms, g_nkw.last_click_btn,
                                      g_nkw.last_click_x, g_nkw.last_click_y,
                                      g_nkw.click_count, now, button, g_nkw.ptr_x, g_nkw.ptr_y);
        g_nkw.last_click_ms = now;
        g_nkw.last_click_btn = button;
        g_nkw.last_click_x = g_nkw.ptr_x;
        g_nkw.last_click_y = g_nkw.ptr_y;
        g_nkw.click_count = clicks;
    } else {
        clicks = g_nkw.click_count > 0 ? g_nkw.click_count : 1;
    }
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = NKW_EV_POINTER_BUTTON;
    ev.i1 = pressed ? 0 : 1; // ElementState: 0=Pressed, 1=Released
    ev.i2 = mb;
    ev.u1 = other;
    ev.u2 = clicks;
    ev.x = g_nkw.ptr_x;
    ev.y = g_nkw.ptr_y;
    nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
}

static void on_pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time,
                            uint32_t axis, wl_fixed_t value) {
    (void)data; (void)pointer; (void)time;
    double v = wl_fixed_to_double(value);
    if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL) {
        g_nkw.axis_dx += v;
        g_nkw.has_axis_dx = 1;
    } else if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        g_nkw.axis_dy += v;
        g_nkw.has_axis_dy = 1;
    }
}

static void on_pointer_axis_source(void *data, struct wl_pointer *pointer, uint32_t source) {
    (void)data; (void)pointer;
    if (source == WL_POINTER_AXIS_SOURCE_WHEEL || source == WL_POINTER_AXIS_SOURCE_WHEEL_TILT) {
        g_nkw.axis_source = NKW_SRC_WHEEL;
    } else if (source == WL_POINTER_AXIS_SOURCE_FINGER) {
        g_nkw.axis_source = NKW_SRC_FINGER;
    } else if (source == WL_POINTER_AXIS_SOURCE_CONTINUOUS) {
        g_nkw.axis_source = NKW_SRC_FINGER;
    }
}

static void on_pointer_axis_stop(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis) {
    (void)data; (void)pointer; (void)time; (void)axis;
    if (g_nkw.axis_active) {
        NkwEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = NKW_EV_WHEEL;
        ev.i1 = NKW_PHASE_ENDED;
        ev.i2 = g_nkw.axis_source >= 0 ? g_nkw.axis_source : NKW_SRC_FINGER;
        ev.u1 = 1; // PointDelta(0, 0)
        ev.x = g_nkw.ptr_x;
        ev.y = g_nkw.ptr_y;
        nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
        g_nkw.axis_active = 0;
    }
}

static void on_pointer_axis_discrete(void *data, struct wl_pointer *pointer, uint32_t axis, int32_t discrete) {
    (void)data; (void)pointer;
    if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL) g_nkw.axis_discrete_x += discrete;
    else if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) g_nkw.axis_discrete_y += discrete;
}

static void on_pointer_frame(void *data, struct wl_pointer *pointer) {
    (void)data; (void)pointer;
    if (g_nkw.has_axis_dx || g_nkw.has_axis_dy || g_nkw.axis_discrete_x || g_nkw.axis_discrete_y) {
        int is_wheel = (g_nkw.axis_source == NKW_SRC_WHEEL) ||
                       (g_nkw.axis_source < 0 && (g_nkw.axis_discrete_x || g_nkw.axis_discrete_y));
        NkwEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = NKW_EV_WHEEL;
        ev.i1 = g_nkw.axis_active ? NKW_PHASE_MOVED : NKW_PHASE_STARTED;
        ev.i2 = is_wheel ? NKW_SRC_WHEEL : NKW_SRC_FINGER;
        if (is_wheel) {
            ev.u1 = 0; // LineDelta
            // Negate so positive values move content right and down (matches mac.event.blood).
            ev.dx = g_nkw.axis_discrete_x ? -(double)g_nkw.axis_discrete_x : -g_nkw.axis_dx / 15.0;
            ev.dy = g_nkw.axis_discrete_y ? -(double)g_nkw.axis_discrete_y : -g_nkw.axis_dy / 15.0;
        } else {
            ev.u1 = 1; // PointDelta
            ev.dx = -g_nkw.axis_dx;
            ev.dy = -g_nkw.axis_dy;
            g_nkw.axis_active = 1;
        }
        ev.x = g_nkw.ptr_x;
        ev.y = g_nkw.ptr_y;
        nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
        g_nkw.axis_dx = 0.0;
        g_nkw.axis_dy = 0.0;
        g_nkw.axis_discrete_x = 0;
        g_nkw.axis_discrete_y = 0;
        g_nkw.has_axis_dx = 0;
        g_nkw.has_axis_dy = 0;
        if (is_wheel) g_nkw.axis_source = -1;
    }
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = on_pointer_enter,
    .leave = on_pointer_leave,
    .motion = on_pointer_motion,
    .button = on_pointer_button,
    .axis = on_pointer_axis,
    .frame = on_pointer_frame,
    .axis_source = on_pointer_axis_source,
    .axis_stop = on_pointer_axis_stop,
    .axis_discrete = on_pointer_axis_discrete,
};

// -- Seat / shm / wm_base / xdg_shell -----------------------------------------

static void on_seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_nkw.pointer) {
        g_nkw.pointer = wl_seat_get_pointer(seat);
        if (g_nkw.pointer) wl_pointer_add_listener(g_nkw.pointer, &pointer_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && g_nkw.pointer) {
        wl_pointer_destroy(g_nkw.pointer);
        g_nkw.pointer = NULL;
    }
}

static void on_seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = on_seat_capabilities,
    .name = on_seat_name,
};

static void on_shm_format(void *data, struct wl_shm *shm, uint32_t format) {
    (void)data; (void)shm;
    if (format == WL_SHM_FORMAT_ARGB8888) g_nkw.has_shm_argb8888 = 1;
}

static const struct wl_shm_listener shm_listener = {
    .format = on_shm_format,
};

static void on_wm_ping(void *data, struct xdg_wm_base *wm, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = on_wm_ping,
};

static void on_xdg_surface_configure(void *data, struct xdg_surface *xs, uint32_t serial) {
    (void)data;
    xdg_surface_ack_configure(xs, serial);
    if (g_nkw.has_pending_size) {
        g_nkw.logical_w = g_nkw.pending_w;
        g_nkw.logical_h = g_nkw.pending_h;
        g_nkw.has_pending_size = 0;
    }
    int first = !g_nkw.initial_configure_seen;
    g_nkw.initial_configure_seen = 1;
    g_nkw.configured = 1;
    g_nkw.fullscreen = g_nkw.pending_fullscreen;
    nkw_recompute_metrics(0);
    if (first && !g_nkw.gl_attached && nkg_attach && g_nkw.surface) {
        if (nkg_attach()) {
            g_nkw.gl_attached = 1;
            if (nkg_resize) nkg_resize(g_nkw.px_w, g_nkw.px_h);
        }
    }
    nkw_request_redraw();
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = on_xdg_surface_configure,
};

static void on_toplevel_configure(void *data, struct xdg_toplevel *tl,
                                  int32_t width, int32_t height, struct wl_array *states) {
    (void)data; (void)tl;
    if (width > 0 && height > 0) {
        g_nkw.pending_w = (double)width;
        g_nkw.pending_h = (double)height;
        g_nkw.has_pending_size = 1;
    }
    int new_act = 0;
    int new_fs = 0;
    int new_susp = 0;
    uint32_t *st;
    wl_array_for_each(st, states) {
        if (*st == XDG_TOPLEVEL_STATE_ACTIVATED) new_act = 1;
        else if (*st == XDG_TOPLEVEL_STATE_FULLSCREEN) new_fs = 1;
        else if (*st == XDG_TOPLEVEL_STATE_SUSPENDED) new_susp = 1;
    }
    g_nkw.pending_fullscreen = new_fs;
    if (g_nkw.initial_configure_seen) {
        if (new_act != g_nkw.activated) {
            g_nkw.activated = new_act;
            NkwEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.kind = NKW_EV_FOCUSED;
            ev.i1 = new_act;
            nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
        }
        if (new_susp != g_nkw.suspended) {
            g_nkw.suspended = new_susp;
            NkwEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.kind = NKW_EV_OCCLUDED;
            ev.i1 = new_susp;
            nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
            if (!new_susp) nkw_request_redraw();
        }
    } else {
        g_nkw.activated = new_act;
        g_nkw.suspended = new_susp;
    }
}

static void on_toplevel_close(void *data, struct xdg_toplevel *tl) {
    (void)data; (void)tl;
    nkw_push_simple(NKW_EV_CLOSE);
}

static void on_toplevel_configure_bounds(void *data, struct xdg_toplevel *tl, int32_t w, int32_t h) {
    (void)data; (void)tl; (void)w; (void)h;
}

static void on_toplevel_wm_capabilities(void *data, struct xdg_toplevel *tl, struct wl_array *caps) {
    (void)data; (void)tl; (void)caps;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = on_toplevel_configure,
    .close = on_toplevel_close,
    .configure_bounds = on_toplevel_configure_bounds,
    .wm_capabilities = on_toplevel_wm_capabilities,
};

static void on_registry_global(void *data, struct wl_registry *reg, uint32_t name,
                               const char *interface, uint32_t version) {
    (void)data;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        uint32_t v = version < 6 ? version : 6;
        g_nkw.compositor = wl_registry_bind(reg, name, &wl_compositor_interface, v);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        g_nkw.shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
        if (g_nkw.shm) wl_shm_add_listener(g_nkw.shm, &shm_listener, NULL);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        uint32_t v = version < 5 ? version : 5;
        g_nkw.wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, v);
        if (g_nkw.wm_base) xdg_wm_base_add_listener(g_nkw.wm_base, &wm_base_listener, NULL);
    } else if (strcmp(interface, wl_seat_interface.name) == 0 && !g_nkw.seat) {
        uint32_t v = version < 7 ? version : 7;
        g_nkw.seat = wl_registry_bind(reg, name, &wl_seat_interface, v);
        if (g_nkw.seat) wl_seat_add_listener(g_nkw.seat, &seat_listener, NULL);
    }
}

static void on_registry_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = on_registry_global,
    .global_remove = on_registry_remove,
};

// -- linux.h exports for linux_gl.c -------------------------------------------

void *nkw_display(void) {
    return g_nkw.display;
}

void *nkw_surface(void) {
    return g_nkw.surface;
}

void *nkw_symbol(const char *name) {
    if (!g_nkw.wl_lib || !name) return NULL;
    return dlsym(g_nkw.wl_lib, name);
}

// -- Public window API for pkg/mac --------------------------------------------

void nkw_close(void);

int32_t nkw_open(const uint8_t *title, uint32_t title_len, double w, double h,
                 double min_w, double min_h, int32_t resizable, int32_t activate) {
    (void)activate;
    if (g_nkw.open) return 3; // AlreadyOpen
    nkw_ensure_wake_fd();
    if (!g_nkw.wl_lib) {
        g_nkw.wl_lib = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!g_nkw.wl_lib) g_nkw.wl_lib = dlopen("libwayland-client.so", RTLD_LAZY | RTLD_LOCAL);
        if (!g_nkw.wl_lib || !nkw_load_wl_syms(g_nkw.wl_lib)) {
            if (g_nkw.wl_lib) {
                dlclose(g_nkw.wl_lib);
                g_nkw.wl_lib = NULL;
            }
            return 1; // Unsupported
        }
    }
    g_nkw.display = nkw_wl_display_connect(NULL);
    if (!g_nkw.display) return 1; // Unsupported

    g_nkw.main_thread = pthread_self();
    g_nkw.logical_w = w > 1.0 ? w : 800.0;
    g_nkw.logical_h = h > 1.0 ? h : 600.0;
    g_nkw.scale = 1.0;
    g_nkw.int_scale = 1;
    g_nkw.px_w = (uint32_t)llround(g_nkw.logical_w);
    g_nkw.px_h = (uint32_t)llround(g_nkw.logical_h);
    g_nkw.configured = 0;
    g_nkw.initial_configure_seen = 0;
    g_nkw.gl_attached = 0;
    g_nkw.pending_drawable = 0;
    g_nkw.has_shm_argb8888 = 0;
    g_nkw.fullscreen = 0;
    g_nkw.pending_fullscreen = 0;
    g_nkw.activated = 0;
    g_nkw.suspended = 0;
    g_nkw.has_pending_size = 0;
    g_nkw.redraw_pending = 0;
    g_nkw.redraw_due = 0;
    g_nkw.redraw_requested_ns = 0;
    g_nkw.last_frame_ns = 0;
    g_nkw.delivered_ahead = 0;
    g_nkw.axis_active = 0;
    g_nkw.axis_source = -1;
    g_nkw.axis_dx = 0.0;
    g_nkw.axis_dy = 0.0;
    g_nkw.axis_discrete_x = 0;
    g_nkw.axis_discrete_y = 0;
    g_nkw.has_axis_dx = 0;
    g_nkw.has_axis_dy = 0;
    for (int i = 0; i < NKW_SHM_BUFS; i++) g_nkw.shm_bufs[i].fd = -1;

    g_nkw.registry = wl_display_get_registry(g_nkw.display);
    if (!g_nkw.registry) {
        nkw_close();
        return 1;
    }
    wl_registry_add_listener(g_nkw.registry, &registry_listener, NULL);
    nkw_wl_display_roundtrip(g_nkw.display);
    nkw_wl_display_roundtrip(g_nkw.display);

    if (!g_nkw.compositor || !g_nkw.wm_base || !g_nkw.shm) {
        nkw_close();
        return 1;
    }

    g_nkw.surface = wl_compositor_create_surface(g_nkw.compositor);
    g_nkw.xdg_surface = xdg_wm_base_get_xdg_surface(g_nkw.wm_base, g_nkw.surface);
    xdg_surface_add_listener(g_nkw.xdg_surface, &xdg_surface_listener, NULL);
    g_nkw.xdg_toplevel = xdg_surface_get_toplevel(g_nkw.xdg_surface);
    xdg_toplevel_add_listener(g_nkw.xdg_toplevel, &toplevel_listener, NULL);

    xdg_toplevel_set_app_id(g_nkw.xdg_toplevel, "napkin-canvas");
    if (title && title_len > 0) {
        char *c_title = malloc(title_len + 1);
        if (c_title) {
            memcpy(c_title, title, title_len);
            c_title[title_len] = '\0';
            xdg_toplevel_set_title(g_nkw.xdg_toplevel, c_title);
            free(c_title);
        }
    }
    if (min_w > 0.0 || min_h > 0.0) {
        xdg_toplevel_set_min_size(g_nkw.xdg_toplevel, (int32_t)llround(min_w), (int32_t)llround(min_h));
    }
    if (!resizable) {
        int32_t rw = (int32_t)llround(g_nkw.logical_w);
        int32_t rh = (int32_t)llround(g_nkw.logical_h);
        xdg_toplevel_set_min_size(g_nkw.xdg_toplevel, rw, rh);
        xdg_toplevel_set_max_size(g_nkw.xdg_toplevel, rw, rh);
    }

    wl_surface_commit(g_nkw.surface);
    nkw_wl_display_roundtrip(g_nkw.display);

    g_nkw.open = 1;
    nkw_request_redraw();
    return 0;
}

void nkw_close(void) {
    if (g_nkw.gl_attached) {
        if (nkg_detach) nkg_detach();
        g_nkw.gl_attached = 0;
    }
    nkw_free_all_shm_bufs();
    if (g_nkw.frame_cb) {
        wl_callback_destroy(g_nkw.frame_cb);
        g_nkw.frame_cb = NULL;
    }
    if (g_nkw.xdg_toplevel) {
        xdg_toplevel_destroy(g_nkw.xdg_toplevel);
        g_nkw.xdg_toplevel = NULL;
    }
    if (g_nkw.xdg_surface) {
        xdg_surface_destroy(g_nkw.xdg_surface);
        g_nkw.xdg_surface = NULL;
    }
    if (g_nkw.surface) {
        wl_surface_destroy(g_nkw.surface);
        g_nkw.surface = NULL;
    }
    if (g_nkw.pointer) {
        wl_pointer_destroy(g_nkw.pointer);
        g_nkw.pointer = NULL;
    }
    if (g_nkw.seat) {
        wl_seat_destroy(g_nkw.seat);
        g_nkw.seat = NULL;
    }
    if (g_nkw.wm_base) {
        xdg_wm_base_destroy(g_nkw.wm_base);
        g_nkw.wm_base = NULL;
    }
    if (g_nkw.shm) {
        wl_shm_destroy(g_nkw.shm);
        g_nkw.shm = NULL;
    }
    if (g_nkw.compositor) {
        wl_compositor_destroy(g_nkw.compositor);
        g_nkw.compositor = NULL;
    }
    if (g_nkw.registry) {
        wl_registry_destroy(g_nkw.registry);
        g_nkw.registry = NULL;
    }
    if (g_nkw.display) {
        nkw_wl_display_flush(g_nkw.display);
        nkw_wl_display_disconnect(g_nkw.display);
        g_nkw.display = NULL;
    }
    g_nkw.open = 0;
    g_nkw.configured = 0;
    g_nkw.initial_configure_seen = 0;
    g_nkw.pending_drawable = 0;
    g_nkw.redraw_pending = 0;
    g_nkw.redraw_due = 0;
    nkw_clear_queue();
}

int32_t nkw_is_open(void) {
    return g_nkw.open;
}

uint64_t nkw_window_id(void) {
    return g_nkw.open ? 1 : 0;
}

void nkw_metrics(uint32_t *w, uint32_t *h, double *scale) {
    if (w) *w = g_nkw.open ? g_nkw.px_w : 0;
    if (h) *h = g_nkw.open ? g_nkw.px_h : 0;
    if (scale) *scale = g_nkw.open ? g_nkw.scale : 1.0;
}

void nkw_set_title(const uint8_t *title, uint32_t len) {
    if (!g_nkw.xdg_toplevel) return;
    char *s = malloc(len + 1);
    if (!s) return;
    if (len > 0 && title) memcpy(s, title, len);
    s[len] = '\0';
    xdg_toplevel_set_title(g_nkw.xdg_toplevel, s);
    free(s);
    if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
}

void nkw_set_fullscreen(int32_t on) {
    if (!g_nkw.xdg_toplevel) return;
    if (on) xdg_toplevel_set_fullscreen(g_nkw.xdg_toplevel, NULL);
    else xdg_toplevel_unset_fullscreen(g_nkw.xdg_toplevel);
    if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
}

int32_t nkw_is_fullscreen(void) {
    return g_nkw.fullscreen;
}

void nkw_focus(void) {
    // Wayland doesn't allow arbitrary self-focus without an activation token.
}

double nkw_refresh_rate(void) {
    return g_nkw.refresh_hz;
}

int32_t nkw_system_theme(void) {
    return g_nkw.theme;
}

void nkw_set_cursor(int32_t icon) {
    (void)icon;
}

int32_t nkw_has_gl(void) {
    return g_nkw.gl_attached;
}

int32_t nkw_next_drawable(uint64_t *texture, uint32_t *w, uint32_t *h) {
    if (!g_nkw.open || !g_nkw.configured) return 0;
    if (g_nkw.gl_attached && nkg_drawable) {
        uint32_t dw = 0, dh = 0;
        uint32_t tex = nkg_drawable(&dw, &dh);
        if (tex == 0 || dw == 0 || dh == 0) return 0;
        if (texture) *texture = (uint64_t)tex;
        if (w) *w = dw;
        if (h) *h = dh;
        g_nkw.pending_drawable = 1;
        return 1;
    }
    if (g_nkw.px_w == 0 || g_nkw.px_h == 0) return 0;
    if (texture) *texture = 0;
    if (w) *w = g_nkw.px_w;
    if (h) *h = g_nkw.px_h;
    g_nkw.pending_drawable = 1;
    return 1;
}

void nkw_present_gl(void) {
    if (!g_nkw.open || !g_nkw.pending_drawable) return;
    g_nkw.pending_drawable = 0;
    if (g_nkw.gl_attached && nkg_present) {
        nkw_request_frame_cb();
        nkg_present();
        if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
    }
}

void nkw_discard_drawable(void) {
    g_nkw.pending_drawable = 0;
}

int32_t nkw_present_pixels(uint32_t w, uint32_t h, const uint8_t *bgra, uint64_t len) {
    if (!g_nkw.open || !g_nkw.surface || !g_nkw.shm || !bgra) return 0;
    if (w == 0 || h == 0 || w > NKW_MAX_DIM || h > NKW_MAX_DIM) return 0;
    uint64_t need = (uint64_t)w * (uint64_t)h * 4ULL;
    if (len < need) return 0;
    NkwShmBuf *b = nkw_acquire_shm_buf(w, h);
    if (!b) return 0;
    memcpy(b->data, bgra, (size_t)need);
    nkw_request_frame_cb();
    wl_surface_set_buffer_scale(g_nkw.surface, g_nkw.int_scale);
    wl_surface_attach(g_nkw.surface, b->buffer, 0, 0);
    wl_surface_damage_buffer(g_nkw.surface, 0, 0, (int32_t)w, (int32_t)h);
    wl_surface_commit(g_nkw.surface);
    b->busy = 1;
    g_nkw.pending_drawable = 0;
    if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
    return 1;
}

// -- Event loop ---------------------------------------------------------------

static int nkw_take_next(uint64_t now, NkwEvent *out) {
    if (g_nkw.redraw_pending && !g_nkw.redraw_due &&
        now - g_nkw.redraw_requested_ns >= NKW_REDRAW_FALLBACK_NS) {
        g_nkw.redraw_due = 1;
    }
    if (g_nkw.q_len > 0 && !(g_nkw.redraw_due && g_nkw.delivered_ahead >= NKW_MAX_AHEAD)) {
        if (g_nkw.redraw_due) g_nkw.delivered_ahead++;
        NkwQueued q = g_nkw.queue[g_nkw.q_head];
        g_nkw.q_head = (g_nkw.q_head + 1) % NKW_QUEUE_CAP;
        g_nkw.q_len--;
        for (int i = 0; i < 3; i++) {
            free(g_nkw.last_t[i]);
            g_nkw.last_t[i] = NULL;
            g_nkw.last_t_len[i] = 0;
        }
        g_nkw.last_t[0] = q.t1; g_nkw.last_t_len[0] = q.ev.text_len;
        g_nkw.last_t[1] = q.t2; g_nkw.last_t_len[1] = q.ev.text2_len;
        g_nkw.last_t[2] = q.t3; g_nkw.last_t_len[2] = q.ev.text3_len;
        *out = q.ev;
        return 1;
    }
    if (g_nkw.redraw_due) {
        g_nkw.redraw_pending = 0;
        g_nkw.redraw_due = 0;
        g_nkw.delivered_ahead = 0;
        g_nkw.last_frame_ns = now;
        memset(out, 0, sizeof(*out));
        out->kind = NKW_EV_REDRAW;
        return 1;
    }
    return 0;
}

int32_t nkw_poll_event(uint64_t timeout_ns, NkwEvent *ev) {
    if (!g_nkw.open || !g_nkw.display || !ev) return 0;
    uint64_t start = nkw_now_ns();
    uint64_t deadline = (timeout_ns > UINT64_MAX - start) ? UINT64_MAX : start + timeout_ns;

    for (;;) {
        nkw_wl_display_dispatch_pending(g_nkw.display);
        nkw_take_wake();
        uint64_t now = nkw_now_ns();
        if (nkw_take_next(now, ev)) return 1;
        if (nkw_wl_display_get_error(g_nkw.display) != 0) {
            nkw_push_simple(NKW_EV_CLOSE);
            if (nkw_take_next(now, ev)) return 1;
            return 0;
        }
        if (now >= deadline) return 0;

        uint64_t wait_until = deadline;
        if (g_nkw.redraw_pending && !g_nkw.redraw_due) {
            uint64_t fb = g_nkw.redraw_requested_ns + NKW_REDRAW_FALLBACK_NS;
            if (fb < wait_until) wait_until = fb;
        }
        int timeout_ms = -1;
        if (wait_until != UINT64_MAX) {
            uint64_t rem = (wait_until > now) ? (wait_until - now) : 0;
            uint64_t ms = (rem + 999999ULL) / 1000000ULL;
            if (ms > (uint64_t)INT32_MAX) ms = (uint64_t)INT32_MAX;
            timeout_ms = (int)ms;
        }

        while (nkw_wl_display_prepare_read(g_nkw.display) != 0) {
            nkw_wl_display_dispatch_pending(g_nkw.display);
            nkw_take_wake();
            if (nkw_take_next(nkw_now_ns(), ev)) return 1;
        }
        if (nkw_wl_display_flush(g_nkw.display) < 0 && errno != EAGAIN) {
            nkw_wl_display_cancel_read(g_nkw.display);
            nkw_push_simple(NKW_EV_CLOSE);
            if (nkw_take_next(nkw_now_ns(), ev)) return 1;
            return 0;
        }

        struct pollfd fds[2];
        fds[0].fd = nkw_wl_display_get_fd(g_nkw.display);
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        nfds_t nfds = 1;
        if (g_nkw.wake_fd >= 0) {
            fds[1].fd = g_nkw.wake_fd;
            fds[1].events = POLLIN;
            fds[1].revents = 0;
            nfds = 2;
        }
        int rc = poll(fds, nfds, timeout_ms);
        if (rc > 0 && (fds[0].revents & POLLIN)) {
            nkw_wl_display_read_events(g_nkw.display);
        } else {
            nkw_wl_display_cancel_read(g_nkw.display);
        }
        if (rc > 0 && nfds == 2 && (fds[1].revents & POLLIN)) {
            nkw_drain_wake_fd();
        }
    }
}

uint32_t nkw_event_text(int32_t which, uint8_t *buf, uint32_t cap) {
    if (which < 0 || which >= 3 || !buf || cap == 0) return 0;
    char *src = g_nkw.last_t[which];
    uint32_t len = g_nkw.last_t_len[which];
    if (!src || len == 0) return 0;
    uint32_t n = len < cap ? len : cap;
    memcpy(buf, src, n);
    return n;
}

// Stubs for later milestones.
int32_t nkw_set_clipboard(const uint8_t *utf8, uint32_t len) { (void)utf8; (void)len; return 0; }
int32_t nkw_clipboard_begin(void) { return -1; }
uint32_t nkw_clipboard_take(uint8_t *buf, uint32_t cap) { (void)buf; (void)cap; return 0; }
void nkw_set_ime_allowed(int32_t allowed) { (void)allowed; }
void nkw_set_ime_cursor_area(double x, double y, double w, double h) { (void)x; (void)y; (void)w; (void)h; }
uint64_t nkw_pick_folder(const uint8_t *t, uint32_t tl, const uint8_t *s, uint32_t sl) {
    (void)t; (void)tl; (void)s; (void)sl; return 0;
}
uint64_t nkw_save_file(const uint8_t *t, uint32_t tl, const uint8_t *s, uint32_t sl,
                       const uint8_t *n, uint32_t nl) {
    (void)t; (void)tl; (void)s; (void)sl; (void)n; (void)nl; return 0;
}

#endif
