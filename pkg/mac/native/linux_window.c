#ifdef __linux__

#define _GNU_SOURCE

#include "linux.h"
#include "wl_dyn.h"
#include "linux_portal.h"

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
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>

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

// mac.ModifiersState bits: Ctrl maps to META on Linux; CONTROL stays 0.
enum {
    NKW_MOD_SHIFT = 1,
    NKW_MOD_ALT = 4,
    NKW_MOD_META = 8,
};

#define NKW_REDRAW_FALLBACK_NS 50000000ULL
#define NKW_MAX_AHEAD 64
#define NKW_MAX_DIM 16384u
#define NKW_MAX_TEXT (16u * 1024u * 1024u)
#define NKW_MAX_KEYMAP (16u * 1024u * 1024u)
#define NKW_SHM_BUFS 3
#define NKW_QUEUE_CAP 256
#define NKW_MAX_OUTPUTS 16
#define NKW_PIPE_TIMEOUT_MS 1500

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
    struct wl_output *output;
    uint32_t name;
    int32_t scale;
    double refresh_hz;
    int on_surface;
} NkwOutput;

typedef struct {
    void *lib;
    int loaded;
    struct xkb_context *(*context_new)(enum xkb_context_flags);
    void (*context_unref)(struct xkb_context *);
    struct xkb_keymap *(*keymap_new_from_string)(
        struct xkb_context *, const char *, enum xkb_keymap_format, enum xkb_keymap_compile_flags);
    void (*keymap_unref)(struct xkb_keymap *);
    int (*keymap_key_repeats)(struct xkb_keymap *, xkb_keycode_t);
    int (*keymap_key_get_syms_by_level)(
        struct xkb_keymap *, xkb_keycode_t, xkb_layout_index_t, xkb_level_index_t, const xkb_keysym_t **);
    struct xkb_state *(*state_new)(struct xkb_keymap *);
    void (*state_unref)(struct xkb_state *);
    enum xkb_state_component (*state_update_mask)(
        struct xkb_state *, xkb_mod_mask_t, xkb_mod_mask_t, xkb_mod_mask_t,
        xkb_layout_index_t, xkb_layout_index_t, xkb_layout_index_t);
    xkb_keysym_t (*state_key_get_one_sym)(struct xkb_state *, xkb_keycode_t);
    int (*state_key_get_utf8)(struct xkb_state *, xkb_keycode_t, char *, size_t);
    int (*state_mod_name_is_active)(struct xkb_state *, const char *, enum xkb_state_component);
    xkb_layout_index_t (*state_key_get_layout)(struct xkb_state *, xkb_keycode_t);
    int (*keysym_to_utf8)(xkb_keysym_t, char *, size_t);
    struct xkb_compose_table *(*compose_table_new_from_locale)(
        struct xkb_context *, const char *, enum xkb_compose_compile_flags);
    void (*compose_table_unref)(struct xkb_compose_table *);
    struct xkb_compose_state *(*compose_state_new)(
        struct xkb_compose_table *, enum xkb_compose_state_flags);
    void (*compose_state_unref)(struct xkb_compose_state *);
    enum xkb_compose_feed_result (*compose_state_feed)(struct xkb_compose_state *, xkb_keysym_t);
    enum xkb_compose_status (*compose_state_get_status)(struct xkb_compose_state *);
    int (*compose_state_get_utf8)(struct xkb_compose_state *, char *, size_t);
    void (*compose_state_reset)(struct xkb_compose_state *);
} NkwXkb;

typedef struct {
    void *lib;
    int loaded;
    struct wl_cursor_theme *(*theme_load)(const char *, int, struct wl_shm *);
    void (*theme_destroy)(struct wl_cursor_theme *);
    struct wl_cursor *(*theme_get_cursor)(struct wl_cursor_theme *, const char *);
    struct wl_buffer *(*image_get_buffer)(struct wl_cursor_image *);
} NkwCursorLib;

typedef struct {
    int32_t kind;
    int32_t i1;
    uint64_t token;
    char *text;
    uint32_t text_len;
} NkwAsyncEvent;

typedef struct {
    pthread_mutex_t wake_lock;
    int wake_fd;
    atomic_int woken;

    // Async events from portal/theme threads.
    pthread_mutex_t async_lock;
    NkwAsyncEvent async_q[16];
    size_t async_head;
    size_t async_len;

    // Wayland core & optional protocols.
    void *wl_lib;
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *deco_mgr;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;
    struct wp_cursor_shape_manager_v1 *cursor_shape_mgr;
    struct zwp_pointer_gestures_v1 *gestures_mgr;
    struct zwp_text_input_manager_v3 *ti_mgr;
    struct wl_data_device_manager *data_mgr;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct wp_cursor_shape_device_v1 *cursor_shape_dev;
    struct zwp_pointer_gesture_pinch_v1 *pinch;
    struct zwp_text_input_v3 *text_input;
    struct wl_data_device *data_device;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    struct zxdg_toplevel_decoration_v1 *deco;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    struct wl_surface *cursor_surface;
    struct wl_callback *frame_cb;

    // Outputs for refresh rate & integer scale fallback.
    NkwOutput outputs[NKW_MAX_OUTPUTS];
    size_t output_count;

    // Fallback wl_cursor theme.
    NkwCursorLib cursor_lib;
    struct wl_cursor_theme *cursor_theme;
    int cursor_theme_size;
    int32_t current_cursor;

    // xkbcommon keyboard & repeat.
    NkwXkb xkb;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;
    struct xkb_compose_table *compose_table;
    struct xkb_compose_state *compose_state;
    uint32_t mods;
    int kb_focused;
    uint32_t last_serial;
    uint32_t pointer_enter_serial;
    int32_t repeat_rate;
    int32_t repeat_delay_ms;
    int repeat_active;
    uint32_t repeat_evdev;
    uint64_t repeat_next_ns;
    char repeat_chars[64];
    uint32_t repeat_chars_len;
    char repeat_ignoring[64];
    uint32_t repeat_ignoring_len;
    char repeat_unmod[64];
    uint32_t repeat_unmod_len;

    // Clipboard & drag-and-drop.
    struct wl_data_offer *sel_offer;
    int sel_has_utf8;
    int sel_has_plain;
    int sel_has_utf8_string;
    int sel_has_uri;
    int sel_has_png;
    struct wl_data_offer *dnd_offer;
    int dnd_has_uri;
    struct wl_data_source *clip_source;
    char *clip_own;
    uint32_t clip_own_len;
    char *clip_read_buf;
    uint32_t clip_read_len;

    // Text input (zwp_text_input_v3).
    int ime_allowed;
    int ime_enabled;
    int ime_has_preedit;
    double ime_x, ime_y, ime_w, ime_h;
    char *ti_preedit_pending;
    int32_t ti_sel_begin;
    int32_t ti_sel_end;
    int ti_preedit_set;
    char *ti_commit_pending;
    int ti_commit_set;

    // Window state.
    int open;
    int configured;
    int initial_configure_seen;
    int gl_attached;
    int pending_drawable;
    int fullscreen;
    int pending_fullscreen;
    int activated;
    int suspended;
    int theme; // 0=light, 1=dark
    double refresh_hz;
    pthread_t main_thread;

    // Geometry: logical points + scale.
    double logical_w;
    double logical_h;
    double pending_w;
    double pending_h;
    int has_pending_size;
    int has_frac_scale;
    uint32_t frac_scale_120;
    int32_t preferred_int_scale;
    int32_t int_scale;
    double scale;
    uint32_t px_w;
    uint32_t px_h;

    // Redraw pacing.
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
    int axis_source;
    double axis_dx;
    double axis_dy;
    int axis_discrete_x;
    int axis_discrete_y;
    int has_axis_dx;
    int has_axis_dy;
    double pinch_last_scale;

    // wl_shm buffers.
    NkwShmBuf shm_bufs[NKW_SHM_BUFS];

    // Portal / theme background threads.
    NkwDBus dbus;
    atomic_int stop_bg;
    atomic_int first_theme; // of the portal's first answer: 0 none yet, 1 light, 2 dark, 3 there will be none
    atomic_int dialog_open;
    atomic_uint_fast64_t next_token;
    int theme_thread_started;
    pthread_t theme_thread;
    int dialog_thread_started;
    pthread_t dialog_thread;

    // Signal handling.
    struct sigaction prev_sigterm;
    struct sigaction prev_sigint;
    int sig_installed;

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
    .async_lock = PTHREAD_MUTEX_INITIALIZER,
    .int_scale = 1,
    .preferred_int_scale = 0,
    .scale = 1.0,
    .refresh_hz = 60.0,
    .axis_source = -1,
    .pinch_last_scale = 1.0,
    .next_token = 1,
};

static atomic_int g_sig_quit = 0;
static atomic_int g_sig_wake_fd = -1;

// Forward declarations.
void nkw_close(void);
void nkw_request_redraw(void);
static void nkw_apply_cursor(void);
static void nkw_ime_sync(void);
static void nkw_update_scale(int emit_scale_event);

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
        if (fd >= 0) {
            g_nkw.wake_fd = fd;
            atomic_store_explicit(&g_sig_wake_fd, fd, memory_order_release);
        }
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

// -- Signals ------------------------------------------------------------------

static void nkw_on_signal(int sig) {
    (void)sig;
    atomic_store_explicit(&g_sig_quit, 1, memory_order_release);
    int fd = atomic_load_explicit(&g_sig_wake_fd, memory_order_acquire);
    if (fd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(fd, &one, sizeof(one));
        (void)r;
    }
}

static void nkw_install_signals(void) {
    if (g_nkw.sig_installed) return;
    atomic_store_explicit(&g_sig_quit, 0, memory_order_release);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = nkw_on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (sigaction(SIGTERM, NULL, &g_nkw.prev_sigterm) == 0 && g_nkw.prev_sigterm.sa_handler != SIG_IGN) {
        sigaction(SIGTERM, &sa, NULL);
    }
    if (sigaction(SIGINT, NULL, &g_nkw.prev_sigint) == 0 && g_nkw.prev_sigint.sa_handler != SIG_IGN) {
        sigaction(SIGINT, &sa, NULL);
    }
    g_nkw.sig_installed = 1;
}

static void nkw_restore_signals(void) {
    if (!g_nkw.sig_installed) return;
    if (g_nkw.prev_sigterm.sa_handler != SIG_IGN) sigaction(SIGTERM, &g_nkw.prev_sigterm, NULL);
    if (g_nkw.prev_sigint.sa_handler != SIG_IGN) sigaction(SIGINT, &g_nkw.prev_sigint, NULL);
    g_nkw.sig_installed = 0;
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
    pthread_mutex_lock(&g_nkw.async_lock);
    while (g_nkw.async_len > 0) {
        free(g_nkw.async_q[g_nkw.async_head].text);
        g_nkw.async_q[g_nkw.async_head].text = NULL;
        g_nkw.async_head = (g_nkw.async_head + 1) % 16;
        g_nkw.async_len--;
    }
    pthread_mutex_unlock(&g_nkw.async_lock);
}

static void nkw_push_event(NkwEvent ev, const char *t1, uint32_t l1,
                           const char *t2, uint32_t l2,
                           const char *t3, uint32_t l3) {
    if (ev.kind == NKW_EV_POINTER_MOVED && g_nkw.q_len > 0) {
        size_t last_idx = (g_nkw.q_head + g_nkw.q_len - 1) % NKW_QUEUE_CAP;
        if (g_nkw.queue[last_idx].ev.kind == NKW_EV_POINTER_MOVED) {
            g_nkw.queue[last_idx].ev.x = ev.x;
            g_nkw.queue[last_idx].ev.y = ev.y;
            return;
        }
    }
    if (g_nkw.q_len >= NKW_QUEUE_CAP) {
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

static void nkw_push_async(int32_t kind, int32_t i1, uint64_t token, const char *text, uint32_t len) {
    pthread_mutex_lock(&g_nkw.async_lock);
    if (g_nkw.async_len < 16) {
        NkwAsyncEvent ae;
        memset(&ae, 0, sizeof(ae));
        ae.kind = kind;
        ae.i1 = i1;
        ae.token = token;
        if (text && len > 0 && len <= NKW_MAX_TEXT) {
            ae.text = malloc(len);
            if (ae.text) {
                memcpy(ae.text, text, len);
                ae.text_len = len;
            }
        }
        size_t tail = (g_nkw.async_head + g_nkw.async_len) % 16;
        g_nkw.async_q[tail] = ae;
        g_nkw.async_len++;
    }
    pthread_mutex_unlock(&g_nkw.async_lock);
    nkw_wake();
}

static void nkw_drain_async(void) {
    for (;;) {
        NkwAsyncEvent ae;
        int have = 0;
        pthread_mutex_lock(&g_nkw.async_lock);
        if (g_nkw.async_len > 0) {
            ae = g_nkw.async_q[g_nkw.async_head];
            g_nkw.async_head = (g_nkw.async_head + 1) % 16;
            g_nkw.async_len--;
            have = 1;
        }
        pthread_mutex_unlock(&g_nkw.async_lock);
        if (!have) break;
        if (ae.kind == NKW_EV_THEME) {
            if (ae.i1 != g_nkw.theme) {
                g_nkw.theme = ae.i1;
                NkwEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.kind = NKW_EV_THEME;
                ev.i1 = ae.i1;
                nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
            }
        } else if (ae.kind == NKW_EV_DIALOG_CLOSED) {
            NkwEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.kind = NKW_EV_DIALOG_CLOSED;
            ev.token = ae.token;
            nkw_push_event(ev, ae.text, ae.text_len, NULL, 0, NULL, 0);
        }
        free(ae.text);
    }
}

static void nkw_take_wake(void) {
    if (atomic_exchange_explicit(&g_sig_quit, 0, memory_order_acq_rel)) {
        // Restore default so a second SIGTERM/SIGINT exits immediately.
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        int waiting = 0;
        for (size_t i = 0; i < g_nkw.q_len; i++) {
            size_t idx = (g_nkw.q_head + i) % NKW_QUEUE_CAP;
            if (g_nkw.queue[idx].ev.kind == NKW_EV_QUIT) { waiting = 1; break; }
        }
        if (!waiting) nkw_push_simple(NKW_EV_QUIT);
    }
    nkw_drain_async();
    if (atomic_exchange_explicit(&g_nkw.woken, 0, memory_order_acq_rel) == 0) return;
    nkw_drain_wake_fd();
    for (size_t i = 0; i < g_nkw.q_len; i++) {
        size_t idx = (g_nkw.q_head + i) % NKW_QUEUE_CAP;
        if (g_nkw.queue[idx].ev.kind == NKW_EV_WOKEN) return;
    }
    nkw_push_simple(NKW_EV_WOKEN);
}

// -- Geometry, outputs, scale & redraw pacing ---------------------------------

static void nkw_recompute_refresh_rate(void) {
    double best = 0.0;
    for (size_t i = 0; i < g_nkw.output_count; i++) {
        if (g_nkw.outputs[i].on_surface && g_nkw.outputs[i].refresh_hz > best) {
            best = g_nkw.outputs[i].refresh_hz;
        }
    }
    if (best <= 0.0) {
        for (size_t i = 0; i < g_nkw.output_count; i++) {
            if (g_nkw.outputs[i].refresh_hz > best) best = g_nkw.outputs[i].refresh_hz;
        }
    }
    g_nkw.refresh_hz = best > 1.0 ? best : 60.0;
}

static void nkw_recompute_metrics(int emit_scale_event) {
    double scale = g_nkw.scale > 0.0 ? g_nkw.scale : 1.0;
    double lw = g_nkw.logical_w > 1.0 ? g_nkw.logical_w : 1.0;
    double lh = g_nkw.logical_h > 1.0 ? g_nkw.logical_h : 1.0;
    if (g_nkw.viewport && g_nkw.has_frac_scale) {
        wp_viewport_set_destination(g_nkw.viewport, (int32_t)llround(lw), (int32_t)llround(lh));
    }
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

static void nkw_update_scale(int emit_scale_event) {
    double new_scale = 1.0;
    int32_t new_int = 1;
    if (g_nkw.has_frac_scale && g_nkw.viewport && g_nkw.frac_scale_120 > 0) {
        new_scale = (double)g_nkw.frac_scale_120 / 120.0;
        new_int = 1; // wp_viewporter handles scaling; buffer_scale must remain 1.
    } else if (g_nkw.preferred_int_scale > 0) {
        new_int = g_nkw.preferred_int_scale;
        new_scale = (double)new_int;
    } else {
        int32_t max_s = 1;
        for (size_t i = 0; i < g_nkw.output_count; i++) {
            if (g_nkw.outputs[i].on_surface && g_nkw.outputs[i].scale > max_s) {
                max_s = g_nkw.outputs[i].scale;
            }
        }
        new_int = max_s;
        new_scale = (double)new_int;
    }
    int changed = fabs(new_scale - g_nkw.scale) > 1e-4;
    g_nkw.int_scale = new_int;
    g_nkw.scale = new_scale;
    if (changed && g_nkw.initial_configure_seen) {
        nkw_recompute_metrics(emit_scale_event);
        nkw_request_redraw();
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
    (void)data; (void)time;
    if (cb == g_nkw.frame_cb) g_nkw.frame_cb = NULL;
    wl_callback_destroy(cb);
    if (g_nkw.redraw_pending) g_nkw.redraw_due = 1;
}

static const struct wl_callback_listener frame_listener = {
    .done = on_frame_done,
};

static void nkw_request_frame_cb(void) {
    if (!g_nkw.surface || g_nkw.frame_cb) return;
    g_nkw.frame_cb = wl_surface_frame(g_nkw.surface);
    if (g_nkw.frame_cb) wl_callback_add_listener(g_nkw.frame_cb, &frame_listener, NULL);
}

// -- Fractional scale & wl_surface & wl_output --------------------------------

static void on_preferred_scale(void *data, struct wp_fractional_scale_v1 *fs, uint32_t scale_120) {
    (void)data; (void)fs;
    if (scale_120 == 0) return;
    g_nkw.has_frac_scale = 1;
    g_nkw.frac_scale_120 = scale_120;
    nkw_update_scale(1);
}

static const struct wp_fractional_scale_v1_listener frac_scale_listener = {
    .preferred_scale = on_preferred_scale,
};

static void on_surface_enter(void *data, struct wl_surface *surface, struct wl_output *output) {
    (void)data; (void)surface;
    for (size_t i = 0; i < g_nkw.output_count; i++) {
        if (g_nkw.outputs[i].output == output) g_nkw.outputs[i].on_surface = 1;
    }
    nkw_recompute_refresh_rate();
    nkw_update_scale(1);
}

static void on_surface_leave(void *data, struct wl_surface *surface, struct wl_output *output) {
    (void)data; (void)surface;
    for (size_t i = 0; i < g_nkw.output_count; i++) {
        if (g_nkw.outputs[i].output == output) g_nkw.outputs[i].on_surface = 0;
    }
    nkw_recompute_refresh_rate();
    nkw_update_scale(1);
}

static void on_surface_preferred_buffer_scale(void *data, struct wl_surface *surface, int32_t factor) {
    (void)data; (void)surface;
    if (factor > 0) {
        g_nkw.preferred_int_scale = factor;
        if (!g_nkw.has_frac_scale) nkw_update_scale(1);
    }
}

static void on_surface_preferred_buffer_transform(void *data, struct wl_surface *surface, uint32_t transform) {
    (void)data; (void)surface; (void)transform;
}

static const struct wl_surface_listener surface_listener = {
    .enter = on_surface_enter,
    .leave = on_surface_leave,
    .preferred_buffer_scale = on_surface_preferred_buffer_scale,
    .preferred_buffer_transform = on_surface_preferred_buffer_transform,
};

static void on_output_geometry(void *data, struct wl_output *output, int32_t x, int32_t y,
                               int32_t pw, int32_t ph, int32_t subpixel,
                               const char *make, const char *model, int32_t transform) {
    (void)data; (void)output; (void)x; (void)y; (void)pw; (void)ph;
    (void)subpixel; (void)make; (void)model; (void)transform;
}

static void on_output_mode(void *data, struct wl_output *output, uint32_t flags,
                           int32_t width, int32_t height, int32_t refresh_mhz) {
    (void)output; (void)width; (void)height;
    NkwOutput *o = (NkwOutput *)data;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && refresh_mhz > 0) {
        o->refresh_hz = (double)refresh_mhz / 1000.0;
        nkw_recompute_refresh_rate();
    }
}

static void on_output_done(void *data, struct wl_output *output) {
    (void)data; (void)output;
    nkw_recompute_refresh_rate();
    if (!g_nkw.has_frac_scale) nkw_update_scale(1);
}

static void on_output_scale(void *data, struct wl_output *output, int32_t factor) {
    (void)output;
    NkwOutput *o = (NkwOutput *)data;
    if (factor > 0) o->scale = factor;
}

static void on_output_name(void *data, struct wl_output *output, const char *name) {
    (void)data; (void)output; (void)name;
}

static void on_output_description(void *data, struct wl_output *output, const char *desc) {
    (void)data; (void)output; (void)desc;
}

static const struct wl_output_listener output_listener = {
    .geometry = on_output_geometry,
    .mode = on_output_mode,
    .done = on_output_done,
    .scale = on_output_scale,
    .name = on_output_name,
    .description = on_output_description,
};

// -- wl_shm buffers -----------------------------------------------------------

static void nkw_free_shm_buf(NkwShmBuf *b) {
    if (b->buffer) { wl_buffer_destroy(b->buffer); b->buffer = NULL; }
    if (b->data && b->data != MAP_FAILED && b->size > 0) munmap(b->data, b->size);
    b->data = NULL;
    b->size = 0;
    if (b->fd >= 0) { close(b->fd); b->fd = -1; }
    b->width = 0;
    b->height = 0;
    b->busy = 0;
}

static void nkw_free_all_shm_bufs(void) {
    for (int i = 0; i < NKW_SHM_BUFS; i++) nkw_free_shm_buf(&g_nkw.shm_bufs[i]);
}

static void on_buffer_release(void *data, struct wl_buffer *buffer) {
    (void)buffer;
    ((NkwShmBuf *)data)->busy = 0;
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
    if (ftruncate(fd, (off_t)size) != 0) { close(fd); return 0; }
    uint8_t *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return 0; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_nkw.shm, fd, (int32_t)size);
    if (!pool) { munmap(data, size); close(fd); return 0; }
    struct wl_buffer *buf = wl_shm_pool_create_buffer(
        pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!buf) { munmap(data, size); close(fd); return 0; }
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
            return nkw_alloc_shm_buf(b, w, h) ? b : NULL;
        }
    }
    return NULL;
}

// -- Cursors (wp_cursor_shape_v1 + wl_cursor fallback) ------------------------

static int nkw_load_cursor_lib(void) {
    NkwCursorLib *c = &g_nkw.cursor_lib;
    if (c->loaded) return c->lib != NULL;
    c->loaded = 1;
    c->lib = dlopen("libwayland-cursor.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!c->lib) c->lib = dlopen("libwayland-cursor.so", RTLD_LAZY | RTLD_LOCAL);
    if (!c->lib) return 0;
#define CLOAD(f, s) do { \
    *(void **)(&c->f) = dlsym(c->lib, s); \
    if (!c->f) { dlclose(c->lib); c->lib = NULL; return 0; } \
} while (0)
    CLOAD(theme_load, "wl_cursor_theme_load");
    CLOAD(theme_destroy, "wl_cursor_theme_destroy");
    CLOAD(theme_get_cursor, "wl_cursor_theme_get_cursor");
    CLOAD(image_get_buffer, "wl_cursor_image_get_buffer");
#undef CLOAD
    return 1;
}

static uint32_t nkw_shape_of(int32_t icon) {
    switch (icon) {
        case 1: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER;
        case 2: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRAB;
        case 3: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING;
        case 4: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR;
        case 5: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT;
        case 6: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_MOVE;
        case 7: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE;
        case 8: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE;
        case 9: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE;
        case 10: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE;
        default: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
    }
}

static const char *nkw_cursor_name(int32_t icon) {
    switch (icon) {
        case 1: return "pointer";
        case 2: return "grab";
        case 3: return "grabbing";
        case 4: return "crosshair";
        case 5: return "text";
        case 6: return "move";
        case 7: return "nwse-resize";
        case 8: return "nesw-resize";
        case 9: return "ns-resize";
        case 10: return "ew-resize";
        default: return "left_ptr";
    }
}

static void nkw_apply_cursor(void) {
    if (!g_nkw.pointer || g_nkw.pointer_enter_serial == 0) return;
    if (g_nkw.cursor_shape_dev) {
        wp_cursor_shape_device_v1_set_shape(
            g_nkw.cursor_shape_dev, g_nkw.pointer_enter_serial, nkw_shape_of(g_nkw.current_cursor));
        if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
        return;
    }
    if (!g_nkw.shm || !g_nkw.compositor || !nkw_load_cursor_lib()) return;
    int size = (int)llround(24.0 * (g_nkw.scale > 0.0 ? g_nkw.scale : 1.0));
    if (size < 16) size = 16;
    if (!g_nkw.cursor_theme || g_nkw.cursor_theme_size != size) {
        if (g_nkw.cursor_theme) g_nkw.cursor_lib.theme_destroy(g_nkw.cursor_theme);
        g_nkw.cursor_theme = g_nkw.cursor_lib.theme_load(NULL, size, g_nkw.shm);
        g_nkw.cursor_theme_size = size;
    }
    if (!g_nkw.cursor_theme) return;
    struct wl_cursor *cur = g_nkw.cursor_lib.theme_get_cursor(g_nkw.cursor_theme, nkw_cursor_name(g_nkw.current_cursor));
    if (!cur) cur = g_nkw.cursor_lib.theme_get_cursor(g_nkw.cursor_theme, "left_ptr");
    if (!cur || cur->image_count == 0) return;
    struct wl_cursor_image *img = cur->images[0];
    struct wl_buffer *buf = g_nkw.cursor_lib.image_get_buffer(img);
    if (!buf) return;
    if (!g_nkw.cursor_surface) g_nkw.cursor_surface = wl_compositor_create_surface(g_nkw.compositor);
    if (!g_nkw.cursor_surface) return;
    wl_surface_attach(g_nkw.cursor_surface, buf, 0, 0);
    wl_surface_damage_buffer(g_nkw.cursor_surface, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(g_nkw.cursor_surface);
    wl_pointer_set_cursor(g_nkw.pointer, g_nkw.pointer_enter_serial, g_nkw.cursor_surface,
                          (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
}

// -- Pointer & pinch gestures -------------------------------------------------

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
        default:          *other = btn; return NKW_BTN_OTHER;
    }
}

static void on_pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                             struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)pointer;
    if (surface != g_nkw.surface) return;
    g_nkw.pointer_enter_serial = serial;
    g_nkw.last_serial = serial;
    g_nkw.ptr_x = wl_fixed_to_double(sx);
    g_nkw.ptr_y = wl_fixed_to_double(sy);
    nkw_apply_cursor();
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
    g_nkw.pointer_enter_serial = 0;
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
    (void)data; (void)pointer; (void)time;
    int pressed = (state == WL_POINTER_BUTTON_STATE_PRESSED);
    // wlroots/Sway require a press serial for wl_data_device_set_selection.
    if (pressed) g_nkw.last_serial = serial;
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
    ev.i1 = pressed ? 0 : 1;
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
    } else if (source == WL_POINTER_AXIS_SOURCE_FINGER || source == WL_POINTER_AXIS_SOURCE_CONTINUOUS) {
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
        ev.u1 = 1;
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
            ev.u1 = 0;
            ev.dx = g_nkw.axis_discrete_x ? -(double)g_nkw.axis_discrete_x : -g_nkw.axis_dx / 15.0;
            ev.dy = g_nkw.axis_discrete_y ? -(double)g_nkw.axis_discrete_y : -g_nkw.axis_dy / 15.0;
        } else {
            ev.u1 = 1;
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

static void on_pinch_begin(void *data, struct zwp_pointer_gesture_pinch_v1 *pinch,
                           uint32_t serial, uint32_t time, struct wl_surface *surface, uint32_t fingers) {
    (void)data; (void)pinch; (void)serial; (void)time; (void)surface; (void)fingers;
    g_nkw.pinch_last_scale = 1.0;
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = NKW_EV_PINCH;
    ev.i1 = NKW_PHASE_STARTED;
    ev.x = 0.0;
    ev.dx = g_nkw.ptr_x;
    ev.dy = g_nkw.ptr_y;
    nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
}

static void on_pinch_update(void *data, struct zwp_pointer_gesture_pinch_v1 *pinch,
                            uint32_t time, wl_fixed_t dx, wl_fixed_t dy,
                            wl_fixed_t scale, wl_fixed_t rotation) {
    (void)data; (void)pinch; (void)time; (void)dx; (void)dy; (void)rotation;
    double s = wl_fixed_to_double(scale);
    if (s <= 0.001) return;
    double prev = g_nkw.pinch_last_scale > 0.001 ? g_nkw.pinch_last_scale : 1.0;
    double delta = (s / prev) - 1.0;
    g_nkw.pinch_last_scale = s;
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = NKW_EV_PINCH;
    ev.i1 = NKW_PHASE_MOVED;
    ev.x = delta;
    ev.dx = g_nkw.ptr_x;
    ev.dy = g_nkw.ptr_y;
    nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
}

static void on_pinch_end(void *data, struct zwp_pointer_gesture_pinch_v1 *pinch,
                         uint32_t serial, uint32_t time, int32_t cancelled) {
    (void)data; (void)pinch; (void)serial; (void)time;
    g_nkw.pinch_last_scale = 1.0;
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = NKW_EV_PINCH;
    ev.i1 = cancelled ? NKW_PHASE_CANCELLED : NKW_PHASE_ENDED;
    ev.x = 0.0;
    ev.dx = g_nkw.ptr_x;
    ev.dy = g_nkw.ptr_y;
    nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
}

static const struct zwp_pointer_gesture_pinch_v1_listener pinch_listener = {
    .begin = on_pinch_begin,
    .update = on_pinch_update,
    .end = on_pinch_end,
};

// -- Keyboard (xkbcommon + compose + client-side repeat) ----------------------

static int nkw_load_xkb(void) {
    NkwXkb *x = &g_nkw.xkb;
    if (x->loaded) return x->lib != NULL;
    x->loaded = 1;
    x->lib = dlopen("libxkbcommon.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!x->lib) x->lib = dlopen("libxkbcommon.so", RTLD_LAZY | RTLD_LOCAL);
    if (!x->lib) return 0;
#define XLOAD(f, s) do { \
    *(void **)(&x->f) = dlsym(x->lib, s); \
    if (!x->f) { dlclose(x->lib); x->lib = NULL; return 0; } \
} while (0)
    XLOAD(context_new, "xkb_context_new");
    XLOAD(context_unref, "xkb_context_unref");
    XLOAD(keymap_new_from_string, "xkb_keymap_new_from_string");
    XLOAD(keymap_unref, "xkb_keymap_unref");
    XLOAD(keymap_key_repeats, "xkb_keymap_key_repeats");
    XLOAD(keymap_key_get_syms_by_level, "xkb_keymap_key_get_syms_by_level");
    XLOAD(state_new, "xkb_state_new");
    XLOAD(state_unref, "xkb_state_unref");
    XLOAD(state_update_mask, "xkb_state_update_mask");
    XLOAD(state_key_get_one_sym, "xkb_state_key_get_one_sym");
    XLOAD(state_key_get_utf8, "xkb_state_key_get_utf8");
    XLOAD(state_mod_name_is_active, "xkb_state_mod_name_is_active");
    XLOAD(state_key_get_layout, "xkb_state_key_get_layout");
    XLOAD(keysym_to_utf8, "xkb_keysym_to_utf8");
    // Compose functions are optional in very old libxkbcommon.
    *(void **)(&x->compose_table_new_from_locale) = dlsym(x->lib, "xkb_compose_table_new_from_locale");
    *(void **)(&x->compose_table_unref) = dlsym(x->lib, "xkb_compose_table_unref");
    *(void **)(&x->compose_state_new) = dlsym(x->lib, "xkb_compose_state_new");
    *(void **)(&x->compose_state_unref) = dlsym(x->lib, "xkb_compose_state_unref");
    *(void **)(&x->compose_state_feed) = dlsym(x->lib, "xkb_compose_state_feed");
    *(void **)(&x->compose_state_get_status) = dlsym(x->lib, "xkb_compose_state_get_status");
    *(void **)(&x->compose_state_get_utf8) = dlsym(x->lib, "xkb_compose_state_get_utf8");
    *(void **)(&x->compose_state_reset) = dlsym(x->lib, "xkb_compose_state_reset");
#undef XLOAD
    return 1;
}

static uint32_t nkw_dead_accent(xkb_keysym_t sym, char *out, size_t cap) {
    if (cap < 8) return 0;
    const char *s = NULL;
    switch (sym) {
        case 0xfe50: s = "`"; break;
        case 0xfe51: s = "\xc2\xb4"; break; // ´
        case 0xfe52: s = "^"; break;
        case 0xfe53: s = "~"; break;
        case 0xfe54: s = "\xc2\xaf"; break; // ¯
        case 0xfe55: s = "\xcb\x98"; break; // ˘
        case 0xfe56: s = "\xcb\x99"; break; // ˙
        case 0xfe57: s = "\xc2\xa8"; break; // ¨
        case 0xfe58: s = "\xcb\x9a"; break; // ˚
        case 0xfe59: s = "\xcb\x9d"; break; // ˝
        case 0xfe5a: s = "\xcb\x87"; break; // ˇ
        case 0xfe5b: s = "\xc2\xb8"; break; // ¸
        case 0xfe5c: s = "\xcb\x9b"; break; // ˛
        default: return 0;
    }
    size_t n = strlen(s);
    if (n >= cap) return 0;
    memcpy(out, s, n);
    out[n] = '\0';
    return (uint32_t)n;
}

static uint32_t nkw_xkb_mods(void) {
    if (!g_nkw.xkb_state) return 0;
    NkwXkb *x = &g_nkw.xkb;
    uint32_t m = 0;
    if (x->state_mod_name_is_active(g_nkw.xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0)
        m |= NKW_MOD_SHIFT;
    if (x->state_mod_name_is_active(g_nkw.xkb_state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0)
        m |= NKW_MOD_ALT;
    // Ctrl maps to meta so app shortcuts work; control stays false; Super is ignored.
    if (x->state_mod_name_is_active(g_nkw.xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0)
        m |= NKW_MOD_META;
    return m;
}

static uint32_t nkw_level_utf8(xkb_keycode_t kc, xkb_level_index_t level, char *buf, size_t cap) {
    if (!g_nkw.xkb_keymap || !g_nkw.xkb_state || cap == 0) return 0;
    buf[0] = '\0';
    xkb_layout_index_t layout = g_nkw.xkb.state_key_get_layout(g_nkw.xkb_state, kc);
    const xkb_keysym_t *syms = NULL;
    int n = g_nkw.xkb.keymap_key_get_syms_by_level(g_nkw.xkb_keymap, kc, layout, level, &syms);
    if (n <= 0 || !syms) return 0;
    if (syms[0] >= 0xfe50 && syms[0] <= 0xfe9f) return nkw_dead_accent(syms[0], buf, cap);
    int len = g_nkw.xkb.keysym_to_utf8(syms[0], buf, cap);
    return len > 0 ? (uint32_t)(len - (buf[len - 1] == '\0' ? 1 : 0)) : 0;
}

static uint64_t nkw_keysyms(uint32_t evdev) {
    if (!g_nkw.xkb_state || !g_nkw.xkb_keymap) return 0;
    xkb_keycode_t kc = evdev + 8;
    const xkb_keysym_t *syms = NULL;
    xkb_layout_index_t layout = g_nkw.xkb.state_key_get_layout(g_nkw.xkb_state, kc);
    int n = g_nkw.xkb.keymap_key_get_syms_by_level(g_nkw.xkb_keymap, kc, layout, 0, &syms);
    uint64_t base = n > 0 && syms ? syms[0] : 0;
    return base << 32 | g_nkw.xkb.state_key_get_one_sym(g_nkw.xkb_state, kc);
}

static void nkw_emit_key(uint32_t evdev, int pressed, int repeat,
                         const char *chars, uint32_t cl,
                         const char *ignoring, uint32_t il,
                         const char *unmod, uint32_t ul) {
    NkwEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = NKW_EV_KEY;
    ev.i1 = repeat ? 1 : 0;
    ev.i2 = (int32_t)evdev;
    ev.u1 = g_nkw.mods;
    ev.u2 = pressed ? 1u : 0u;
    ev.token = nkw_keysyms(evdev);
    nkw_push_event(ev, chars, cl, ignoring, il, unmod, ul);
}

static void nkw_on_kb_keymap(void *data, struct wl_keyboard *kb, uint32_t format, int32_t fd, uint32_t size) {
    (void)data; (void)kb;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0 || size > NKW_MAX_KEYMAP) {
        if (fd >= 0) close(fd);
        return;
    }
    if (!nkw_load_xkb()) { close(fd); return; }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;

    if (!g_nkw.xkb_ctx) g_nkw.xkb_ctx = g_nkw.xkb.context_new(XKB_CONTEXT_NO_FLAGS);
    if (!g_nkw.xkb_ctx) { munmap(map, size); return; }

    struct xkb_keymap *km = g_nkw.xkb.keymap_new_from_string(
        g_nkw.xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (!km) return;

    struct xkb_state *st = g_nkw.xkb.state_new(km);
    if (!st) { g_nkw.xkb.keymap_unref(km); return; }

    if (g_nkw.xkb_state) g_nkw.xkb.state_unref(g_nkw.xkb_state);
    if (g_nkw.xkb_keymap) g_nkw.xkb.keymap_unref(g_nkw.xkb_keymap);
    g_nkw.xkb_keymap = km;
    g_nkw.xkb_state = st;

    if (!g_nkw.compose_state && g_nkw.xkb.compose_table_new_from_locale && g_nkw.xkb.compose_state_new) {
        const char *locale = getenv("LC_ALL");
        if (!locale || !*locale) locale = getenv("LC_CTYPE");
        if (!locale || !*locale) locale = getenv("LANG");
        if (!locale || !*locale) locale = "C";
        if (g_nkw.compose_table) g_nkw.xkb.compose_table_unref(g_nkw.compose_table);
        g_nkw.compose_table = g_nkw.xkb.compose_table_new_from_locale(
            g_nkw.xkb_ctx, locale, XKB_COMPOSE_COMPILE_NO_FLAGS);
        if (g_nkw.compose_table) {
            g_nkw.compose_state = g_nkw.xkb.compose_state_new(
                g_nkw.compose_table, XKB_COMPOSE_STATE_NO_FLAGS);
        }
    }
}

static void nkw_on_kb_enter(void *data, struct wl_keyboard *kb, uint32_t serial,
                            struct wl_surface *surface, struct wl_array *keys) {
    (void)data; (void)kb; (void)keys;
    if (surface != g_nkw.surface) return;
    g_nkw.last_serial = serial;
    g_nkw.kb_focused = 1;
    nkw_ime_sync();
}

static void nkw_on_kb_leave(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *surface) {
    (void)data; (void)kb; (void)serial; (void)surface;
    g_nkw.kb_focused = 0;
    g_nkw.repeat_active = 0;
    if (g_nkw.compose_state && g_nkw.xkb.compose_state_reset) g_nkw.xkb.compose_state_reset(g_nkw.compose_state);
    if (g_nkw.mods != 0) {
        g_nkw.mods = 0;
        NkwEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = NKW_EV_MODS;
        nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
    }
    nkw_ime_sync();
}

static void nkw_on_kb_key(void *data, struct wl_keyboard *kb, uint32_t serial,
                          uint32_t time, uint32_t evdev, uint32_t state) {
    (void)data; (void)kb; (void)time;
    int pressed = (state == WL_KEYBOARD_KEY_STATE_PRESSED);
    if (pressed) g_nkw.last_serial = serial;
    if (!pressed) {
        if (g_nkw.repeat_active && g_nkw.repeat_evdev == evdev) g_nkw.repeat_active = 0;
    }

    char chars[64] = {0};
    char ignoring[64] = {0};
    char unmod[64] = {0};
    uint32_t cl = 0, il = 0, ul = 0;

    if (g_nkw.xkb_state && g_nkw.xkb_keymap) {
        xkb_keycode_t kc = evdev + 8;
        xkb_keysym_t sym = g_nkw.xkb.state_key_get_one_sym(g_nkw.xkb_state, kc);
        int is_dead = (sym >= 0xfe50 && sym <= 0xfe9f);
        xkb_level_index_t shift_level = (g_nkw.mods & NKW_MOD_SHIFT) ? 1 : 0;

        ul = nkw_level_utf8(kc, 0, unmod, sizeof(unmod));
        if (!is_dead) {
            il = nkw_level_utf8(kc, shift_level, ignoring, sizeof(ignoring));
        }

        int handled_compose = 0;
        if (pressed && g_nkw.compose_state && g_nkw.xkb.compose_state_feed &&
            g_nkw.xkb.compose_state_get_status && g_nkw.xkb.compose_state_get_utf8) {
            g_nkw.xkb.compose_state_feed(g_nkw.compose_state, sym);
            enum xkb_compose_status cs = g_nkw.xkb.compose_state_get_status(g_nkw.compose_state);
            if (cs == XKB_COMPOSE_COMPOSING) {
                handled_compose = 1;
                cl = 0;
                il = 0;
                if (ul == 0) ul = nkw_dead_accent(sym, unmod, sizeof(unmod));
            } else if (cs == XKB_COMPOSE_COMPOSED) {
                handled_compose = 1;
                int n = g_nkw.xkb.compose_state_get_utf8(g_nkw.compose_state, chars, sizeof(chars));
                if (n > 0) {
                    cl = (uint32_t)n;
                    memcpy(ignoring, chars, cl);
                    il = cl;
                }
                g_nkw.xkb.compose_state_reset(g_nkw.compose_state);
            } else if (cs == XKB_COMPOSE_CANCELLED) {
                handled_compose = 1;
                g_nkw.xkb.compose_state_reset(g_nkw.compose_state);
            }
        }
        if (!handled_compose && !is_dead) {
            int n = g_nkw.xkb.state_key_get_utf8(g_nkw.xkb_state, kc, chars, sizeof(chars));
            if (n > 0) cl = (uint32_t)n;
        }
        if (pressed && g_nkw.repeat_rate > 0 && g_nkw.xkb.keymap_key_repeats(g_nkw.xkb_keymap, kc)) {
            g_nkw.repeat_active = 1;
            g_nkw.repeat_evdev = evdev;
            g_nkw.repeat_next_ns = nkw_now_ns() + (uint64_t)g_nkw.repeat_delay_ms * 1000000ULL;
            g_nkw.repeat_chars_len = cl;
            memcpy(g_nkw.repeat_chars, chars, cl);
            g_nkw.repeat_ignoring_len = il;
            memcpy(g_nkw.repeat_ignoring, ignoring, il);
            g_nkw.repeat_unmod_len = ul;
            memcpy(g_nkw.repeat_unmod, unmod, ul);
        }
    }

    nkw_emit_key(evdev, pressed, 0, chars, cl, ignoring, il, unmod, ul);
}

static void nkw_on_kb_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial,
                                uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    (void)data; (void)kb; (void)serial;
    if (!g_nkw.xkb_state) return;
    g_nkw.xkb.state_update_mask(g_nkw.xkb_state, depressed, latched, locked, 0, 0, group);
    uint32_t nm = nkw_xkb_mods();
    if (nm != g_nkw.mods) {
        g_nkw.mods = nm;
        NkwEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = NKW_EV_MODS;
        ev.u1 = nm;
        nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
    }
}

static void nkw_on_kb_repeat_info(void *data, struct wl_keyboard *kb, int32_t rate, int32_t delay) {
    (void)data; (void)kb;
    g_nkw.repeat_rate = rate > 0 ? rate : 0;
    g_nkw.repeat_delay_ms = delay > 0 ? delay : 0;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = nkw_on_kb_keymap,
    .enter = nkw_on_kb_enter,
    .leave = nkw_on_kb_leave,
    .key = nkw_on_kb_key,
    .modifiers = nkw_on_kb_modifiers,
    .repeat_info = nkw_on_kb_repeat_info,
};

// -- Text input (zwp_text_input_v3) -------------------------------------------

static void nkw_ime_sync(void) {
    if (!g_nkw.text_input) return;
    int want = g_nkw.ime_allowed && g_nkw.kb_focused;
    if (want && !g_nkw.ime_enabled) {
        zwp_text_input_v3_enable(g_nkw.text_input);
        zwp_text_input_v3_set_cursor_rectangle(
            g_nkw.text_input,
            (int32_t)llround(g_nkw.ime_x),
            (int32_t)llround(g_nkw.ime_y),
            (int32_t)llround(g_nkw.ime_w > 1.0 ? g_nkw.ime_w : 1.0),
            (int32_t)llround(g_nkw.ime_h > 1.0 ? g_nkw.ime_h : 1.0));
        zwp_text_input_v3_commit(g_nkw.text_input);
        g_nkw.ime_enabled = 1;
    } else if (!want && g_nkw.ime_enabled) {
        zwp_text_input_v3_disable(g_nkw.text_input);
        zwp_text_input_v3_commit(g_nkw.text_input);
        g_nkw.ime_enabled = 0;
        if (g_nkw.ime_has_preedit) {
            g_nkw.ime_has_preedit = 0;
            NkwEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.kind = NKW_EV_IME_PREEDIT;
            ev.i1 = -1;
            ev.i2 = -1;
            nkw_push_event(ev, NULL, 0, NULL, 0, NULL, 0);
        }
    }
    if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
}

static void on_ti_enter(void *data, struct zwp_text_input_v3 *ti, struct wl_surface *surface) {
    (void)data; (void)ti; (void)surface;
    nkw_ime_sync();
}

static void on_ti_leave(void *data, struct zwp_text_input_v3 *ti, struct wl_surface *surface) {
    (void)data; (void)ti; (void)surface;
    g_nkw.ime_enabled = 0;
}

static void on_ti_preedit(void *data, struct zwp_text_input_v3 *ti, const char *text,
                          int32_t cursor_begin, int32_t cursor_end) {
    (void)data; (void)ti;
    free(g_nkw.ti_preedit_pending);
    g_nkw.ti_preedit_pending = text ? strdup(text) : NULL;
    g_nkw.ti_sel_begin = cursor_begin;
    g_nkw.ti_sel_end = cursor_end;
    g_nkw.ti_preedit_set = 1;
}

static void on_ti_commit_string(void *data, struct zwp_text_input_v3 *ti, const char *text) {
    (void)data; (void)ti;
    free(g_nkw.ti_commit_pending);
    g_nkw.ti_commit_pending = text ? strdup(text) : NULL;
    g_nkw.ti_commit_set = 1;
}

static void on_ti_delete_surrounding(void *data, struct zwp_text_input_v3 *ti,
                                     uint32_t before_length, uint32_t after_length) {
    (void)data; (void)ti; (void)before_length; (void)after_length;
}

static void on_ti_done(void *data, struct zwp_text_input_v3 *ti, uint32_t serial) {
    (void)data; (void)ti; (void)serial;
    if (g_nkw.ti_commit_set) {
        if (g_nkw.ti_commit_pending && g_nkw.ti_commit_pending[0] != '\0') {
            NkwEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.kind = NKW_EV_IME_COMMIT;
            uint32_t len = (uint32_t)strlen(g_nkw.ti_commit_pending);
            nkw_push_event(ev, g_nkw.ti_commit_pending, len, NULL, 0, NULL, 0);
        }
        free(g_nkw.ti_commit_pending);
        g_nkw.ti_commit_pending = NULL;
        g_nkw.ti_commit_set = 0;
    }
    if (g_nkw.ti_preedit_set) {
        const char *p = g_nkw.ti_preedit_pending ? g_nkw.ti_preedit_pending : "";
        uint32_t len = (uint32_t)strlen(p);
        g_nkw.ime_has_preedit = (len > 0);
        NkwEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = NKW_EV_IME_PREEDIT;
        ev.i1 = g_nkw.ti_sel_begin;
        ev.i2 = g_nkw.ti_sel_end;
        nkw_push_event(ev, p, len, NULL, 0, NULL, 0);
        free(g_nkw.ti_preedit_pending);
        g_nkw.ti_preedit_pending = NULL;
        g_nkw.ti_preedit_set = 0;
    }
}

static const struct zwp_text_input_v3_listener text_input_listener = {
    .enter = on_ti_enter,
    .leave = on_ti_leave,
    .preedit_string = on_ti_preedit,
    .commit_string = on_ti_commit_string,
    .delete_surrounding_text = on_ti_delete_surrounding,
    .done = on_ti_done,
};

// -- Clipboard & drag-and-drop (wl_data_device) -------------------------------

typedef struct {
    int has_utf8;
    int has_plain;
    int has_utf8_string;
    int has_uri;
    int has_png;
} NkwOfferData;

static void nkw_offer_destroy(struct wl_data_offer *offer) {
    if (!offer) return;
    NkwOfferData *od = (NkwOfferData *)wl_proxy_get_user_data((struct wl_proxy *)offer);
    free(od);
    wl_data_offer_destroy(offer);
}

static void on_offer_offer(void *data, struct wl_data_offer *offer, const char *mime) {
    (void)offer;
    NkwOfferData *od = (NkwOfferData *)data;
    if (!od || !mime) return;
    if (strcmp(mime, "text/plain;charset=utf-8") == 0) od->has_utf8 = 1;
    else if (strcmp(mime, "text/plain") == 0) od->has_plain = 1;
    else if (strcmp(mime, "UTF8_STRING") == 0) od->has_utf8_string = 1;
    else if (strcmp(mime, "text/uri-list") == 0) od->has_uri = 1;
    else if (strcmp(mime, "image/png") == 0) od->has_png = 1;
}

static void on_offer_source_actions(void *data, struct wl_data_offer *offer, uint32_t actions) {
    (void)data; (void)offer; (void)actions;
}

static void on_offer_action(void *data, struct wl_data_offer *offer, uint32_t dnd_action) {
    (void)data; (void)offer; (void)dnd_action;
}

static const struct wl_data_offer_listener offer_listener = {
    .offer = on_offer_offer,
    .source_actions = on_offer_source_actions,
    .action = on_offer_action,
};

// Reads at most `most` bytes. A result of that length may be cut short.
static char *nkw_read_offer(struct wl_data_offer *offer, const char *mime, uint32_t most, uint32_t *out_len) {
    *out_len = 0;
    if (!offer || !mime || !g_nkw.display) return NULL;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0) return NULL;
    wl_data_offer_receive(offer, mime, fds[1]);
    close(fds[1]);
    nkw_wl_display_flush(g_nkw.display);

    size_t cap = 4096;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) { close(fds[0]); return NULL; }

    uint64_t deadline = nkw_now_ns() + (uint64_t)NKW_PIPE_TIMEOUT_MS * 1000000ULL;
    for (;;) {
        uint64_t now = nkw_now_ns();
        if (now >= deadline) break;
        int ms = (int)((deadline - now + 999999ULL) / 1000000ULL);
        struct pollfd pfd = { .fd = fds[0], .events = POLLIN, .revents = 0 };
        int rc = poll(&pfd, 1, ms);
        if (rc <= 0) {
            if (rc < 0 && errno == EINTR) continue;
            break;
        }
        if (pfd.revents & (POLLIN | POLLHUP)) {
            if (len >= most) break;
            if (len + 4096 > cap && cap < most) {
                size_t ncap = cap * 2;
                if (ncap > most) ncap = most;
                char *nb = realloc(buf, ncap);
                if (!nb) break;
                buf = nb;
                cap = ncap;
            }
            ssize_t r = read(fds[0], buf + len, (cap < most ? cap : most) - len);
            if (r > 0) {
                len += (size_t)r;
                continue;
            }
            if (r == 0) break;
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
    }
    close(fds[0]);
    *out_len = (uint32_t)len;
    return buf;
}

static void on_data_offer(void *data, struct wl_data_device *dev, struct wl_data_offer *offer) {
    (void)data; (void)dev;
    if (!offer) return;
    NkwOfferData *od = calloc(1, sizeof(*od));
    wl_data_offer_add_listener(offer, &offer_listener, od);
}

static void on_data_enter(void *data, struct wl_data_device *dev, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y,
                          struct wl_data_offer *offer) {
    (void)data; (void)dev; (void)surface; (void)x; (void)y;
    if (g_nkw.dnd_offer && g_nkw.dnd_offer != g_nkw.sel_offer) nkw_offer_destroy(g_nkw.dnd_offer);
    g_nkw.dnd_offer = offer;
    g_nkw.dnd_has_uri = 0;
    if (offer) {
        NkwOfferData *od = (NkwOfferData *)wl_proxy_get_user_data((struct wl_proxy *)offer);
        if (od) g_nkw.dnd_has_uri = od->has_uri;
    }
    if (g_nkw.dnd_offer && g_nkw.dnd_has_uri) {
        wl_data_offer_accept(g_nkw.dnd_offer, serial, "text/uri-list");
        // Without an action the compositor takes the drop back.
        if (wl_proxy_get_version((struct wl_proxy *)g_nkw.dnd_offer) >= 3) {
            wl_data_offer_set_actions(g_nkw.dnd_offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
                                      WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        }
    } else if (g_nkw.dnd_offer) {
        wl_data_offer_accept(g_nkw.dnd_offer, serial, NULL);
    }
}

static void on_data_leave(void *data, struct wl_data_device *dev) {
    (void)data; (void)dev;
    if (g_nkw.dnd_offer && g_nkw.dnd_offer != g_nkw.sel_offer) {
        nkw_offer_destroy(g_nkw.dnd_offer);
    }
    g_nkw.dnd_offer = NULL;
    g_nkw.dnd_has_uri = 0;
}

static void on_data_motion(void *data, struct wl_data_device *dev, uint32_t time,
                           wl_fixed_t x, wl_fixed_t y) {
    (void)data; (void)dev; (void)time; (void)x; (void)y;
}

static void on_data_drop(void *data, struct wl_data_device *dev) {
    (void)data; (void)dev;
    if (!g_nkw.dnd_offer) return;
    if (g_nkw.dnd_has_uri) {
        uint32_t raw_len = 0;
        char *raw = nkw_read_offer(g_nkw.dnd_offer, "text/uri-list", NKW_MAX_TEXT, &raw_len);
        if (raw && raw_len > 0) {
            uint32_t cap = raw_len + 16;
            uint8_t *paths = malloc(cap);
            if (paths) {
                uint32_t plen = nkw_parse_uri_list((const uint8_t *)raw, raw_len, paths, cap);
                if (plen > 0) {
                    NkwEvent ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.kind = NKW_EV_OPEN_FILES;
                    nkw_push_event(ev, (const char *)paths, plen, NULL, 0, NULL, 0);
                }
                free(paths);
            }
        }
        free(raw);
    }
    if (wl_proxy_get_version((struct wl_proxy *)g_nkw.dnd_offer) >= 3) {
        wl_data_offer_finish(g_nkw.dnd_offer);
    }
    nkw_offer_destroy(g_nkw.dnd_offer);
    g_nkw.dnd_offer = NULL;
    g_nkw.dnd_has_uri = 0;
}

static void on_data_selection(void *data, struct wl_data_device *dev, struct wl_data_offer *offer) {
    (void)data; (void)dev;
    if (g_nkw.sel_offer && g_nkw.sel_offer != offer) nkw_offer_destroy(g_nkw.sel_offer);
    g_nkw.sel_offer = offer;
    g_nkw.sel_has_utf8 = 0;
    g_nkw.sel_has_plain = 0;
    g_nkw.sel_has_utf8_string = 0;
    g_nkw.sel_has_uri = 0;
    g_nkw.sel_has_png = 0;
    if (offer) {
        NkwOfferData *od = (NkwOfferData *)wl_proxy_get_user_data((struct wl_proxy *)offer);
        if (od) {
            g_nkw.sel_has_utf8 = od->has_utf8;
            g_nkw.sel_has_plain = od->has_plain;
            g_nkw.sel_has_utf8_string = od->has_utf8_string;
            g_nkw.sel_has_uri = od->has_uri;
            g_nkw.sel_has_png = od->has_png;
        }
    }
}

static const struct wl_data_device_listener data_device_listener = {
    .data_offer = on_data_offer,
    .enter = on_data_enter,
    .leave = on_data_leave,
    .motion = on_data_motion,
    .drop = on_data_drop,
    .selection = on_data_selection,
};

static void on_source_target(void *data, struct wl_data_source *src, const char *mime) {
    (void)data; (void)src; (void)mime;
}

static void on_source_send(void *data, struct wl_data_source *src, const char *mime, int32_t fd) {
    (void)data; (void)src; (void)mime;
    if (g_nkw.clip_own && g_nkw.clip_own_len > 0) {
        size_t off = 0;
        uint64_t deadline = nkw_now_ns() + 500000000ULL;
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        while (off < g_nkw.clip_own_len) {
            ssize_t w = write(fd, g_nkw.clip_own + off, g_nkw.clip_own_len - off);
            if (w > 0) {
                off += (size_t)w;
                continue;
            }
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                uint64_t now = nkw_now_ns();
                if (now >= deadline) break;
                struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
                if (poll(&pfd, 1, 50) <= 0) break;
                continue;
            }
            break;
        }
    }
    close(fd);
}

static void on_source_cancelled(void *data, struct wl_data_source *src) {
    (void)data;
    if (src == g_nkw.clip_source) {
        wl_data_source_destroy(g_nkw.clip_source);
        g_nkw.clip_source = NULL;
    } else {
        wl_data_source_destroy(src);
    }
}

static const struct wl_data_source_listener data_source_listener = {
    .target = on_source_target,
    .send = on_source_send,
    .cancelled = on_source_cancelled,
};

// -- Seat / shm / wm_base / xdg_shell -----------------------------------------

static void on_seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_nkw.pointer) {
        g_nkw.pointer = wl_seat_get_pointer(seat);
        if (g_nkw.pointer) {
            wl_pointer_add_listener(g_nkw.pointer, &pointer_listener, NULL);
            if (g_nkw.cursor_shape_mgr && !g_nkw.cursor_shape_dev) {
                g_nkw.cursor_shape_dev = wp_cursor_shape_manager_v1_get_pointer(
                    g_nkw.cursor_shape_mgr, g_nkw.pointer);
            }
            if (g_nkw.gestures_mgr && !g_nkw.pinch) {
                g_nkw.pinch = zwp_pointer_gestures_v1_get_pinch_gesture(
                    g_nkw.gestures_mgr, g_nkw.pointer);
                if (g_nkw.pinch) zwp_pointer_gesture_pinch_v1_add_listener(g_nkw.pinch, &pinch_listener, NULL);
            }
        }
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && g_nkw.pointer) {
        if (g_nkw.pinch) { zwp_pointer_gesture_pinch_v1_destroy(g_nkw.pinch); g_nkw.pinch = NULL; }
        if (g_nkw.cursor_shape_dev) { wp_cursor_shape_device_v1_destroy(g_nkw.cursor_shape_dev); g_nkw.cursor_shape_dev = NULL; }
        wl_pointer_destroy(g_nkw.pointer);
        g_nkw.pointer = NULL;
    }

    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g_nkw.keyboard) {
        g_nkw.keyboard = wl_seat_get_keyboard(seat);
        if (g_nkw.keyboard) wl_keyboard_add_listener(g_nkw.keyboard, &keyboard_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && g_nkw.keyboard) {
        wl_keyboard_destroy(g_nkw.keyboard);
        g_nkw.keyboard = NULL;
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
    (void)data; (void)shm; (void)format;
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

static void on_deco_configure(void *data, struct zxdg_toplevel_decoration_v1 *deco, uint32_t mode) {
    (void)data; (void)deco; (void)mode;
}

static const struct zxdg_toplevel_decoration_v1_listener deco_listener = {
    .configure = on_deco_configure,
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
        uint32_t v = version < 6 ? version : 6;
        g_nkw.wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, v);
        if (g_nkw.wm_base) xdg_wm_base_add_listener(g_nkw.wm_base, &wm_base_listener, NULL);
    } else if (strcmp(interface, wl_seat_interface.name) == 0 && !g_nkw.seat) {
        uint32_t v = version < 7 ? version : 7;
        g_nkw.seat = wl_registry_bind(reg, name, &wl_seat_interface, v);
        if (g_nkw.seat) wl_seat_add_listener(g_nkw.seat, &seat_listener, NULL);
    } else if (strcmp(interface, zxdg_decoration_manager_v1_interface.name) == 0 && !g_nkw.deco_mgr) {
        g_nkw.deco_mgr = wl_registry_bind(reg, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (strcmp(interface, wp_viewporter_interface.name) == 0 && !g_nkw.viewporter) {
        g_nkw.viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0 && !g_nkw.frac_mgr) {
        g_nkw.frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    } else if (strcmp(interface, wp_cursor_shape_manager_v1_interface.name) == 0 && !g_nkw.cursor_shape_mgr) {
        g_nkw.cursor_shape_mgr = wl_registry_bind(reg, name, &wp_cursor_shape_manager_v1_interface, 1);
    } else if (strcmp(interface, zwp_pointer_gestures_v1_interface.name) == 0 && !g_nkw.gestures_mgr) {
        uint32_t v = version < 3 ? version : 3;
        g_nkw.gestures_mgr = wl_registry_bind(reg, name, &zwp_pointer_gestures_v1_interface, v);
    } else if (strcmp(interface, zwp_text_input_manager_v3_interface.name) == 0 && !g_nkw.ti_mgr) {
        g_nkw.ti_mgr = wl_registry_bind(reg, name, &zwp_text_input_manager_v3_interface, 1);
    } else if (strcmp(interface, wl_data_device_manager_interface.name) == 0 && !g_nkw.data_mgr) {
        uint32_t v = version < 3 ? version : 3;
        g_nkw.data_mgr = wl_registry_bind(reg, name, &wl_data_device_manager_interface, v);
    } else if (strcmp(interface, wl_output_interface.name) == 0 && g_nkw.output_count < NKW_MAX_OUTPUTS) {
        uint32_t v = version < 4 ? version : 4;
        NkwOutput *o = &g_nkw.outputs[g_nkw.output_count];
        memset(o, 0, sizeof(*o));
        o->name = name;
        o->scale = 1;
        o->refresh_hz = 60.0;
        o->output = wl_registry_bind(reg, name, &wl_output_interface, v);
        if (o->output) {
            wl_output_add_listener(o->output, &output_listener, o);
            g_nkw.output_count++;
        }
    }
}

static void on_registry_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg;
    for (size_t i = 0; i < g_nkw.output_count; i++) {
        if (g_nkw.outputs[i].name == name) {
            if (g_nkw.outputs[i].output) wl_output_destroy(g_nkw.outputs[i].output);
            g_nkw.outputs[i] = g_nkw.outputs[g_nkw.output_count - 1];
            g_nkw.output_count--;
            nkw_recompute_refresh_rate();
            break;
        }
    }
}

static const struct wl_registry_listener registry_listener = {
    .global = on_registry_global,
    .global_remove = on_registry_remove,
};

// -- Portal theme monitor & file dialogs (background threads, never block UI) -

static void nkw_first_theme(int what) {
    int none = 0;
    atomic_compare_exchange_strong(&g_nkw.first_theme, &none, what);
}

static void nkw_watch_theme(void);

static void *nkw_theme_thread(void *arg) {
    (void)arg;
    nkw_watch_theme();
    nkw_first_theme(3);
    return NULL;
}

static void nkw_watch_theme(void) {
    NkwDBus *d = &g_nkw.dbus;
    if (!nkw_dbus_load(d)) return;
    NkwDBusError err;
    memset(&err, 0, sizeof(err));
    d->error_init(&err);
    DBusConnection *conn = d->bus_get_private(NKW_DBUS_BUS_SESSION, &err);
    if (!conn || d->error_is_set(&err)) {
        d->error_free(&err);
        if (conn) { d->conn_close(conn); d->conn_unref(conn); }
        return;
    }
    d->conn_set_exit_on_disconnect(conn, 0);

    // Initial color-scheme read.
    DBusMessage *call = d->msg_new_method_call(
        "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Settings",
        "Read");
    if (call) {
        const char *ns = "org.freedesktop.appearance";
        const char *key = "color-scheme";
        NkwDBusMessageIter it;
        d->msg_iter_init_append(call, &it);
        d->msg_iter_append_basic(&it, NKW_DBUS_TYPE_STRING, &ns);
        d->msg_iter_append_basic(&it, NKW_DBUS_TYPE_STRING, &key);
        DBusMessage *reply = d->conn_send_with_reply_and_block(conn, call, 1500, &err);
        d->msg_unref(call);
        if (reply && !d->error_is_set(&err)) {
            NkwDBusMessageIter rit;
            uint32_t scheme = 0;
            if (d->msg_iter_init(reply, &rit) && nkw_iter_read_u32_variant(d, &rit, &scheme)) {
                nkw_first_theme(scheme == 1 ? 2 : 1);
                nkw_push_async(NKW_EV_THEME, scheme == 1 ? 1 : 0, 0, NULL, 0);
            }
        }
        if (reply) d->msg_unref(reply);
        d->error_free(&err);
    }
    nkw_first_theme(3);

    d->bus_add_match(conn,
        "type='signal',interface='org.freedesktop.portal.Settings',member='SettingChanged'", &err);
    d->error_free(&err);

    while (!atomic_load_explicit(&g_nkw.stop_bg, memory_order_acquire)) {
        if (!d->conn_read_write(conn, 250)) break;
        DBusMessage *msg;
        while ((msg = d->conn_pop_message(conn)) != NULL) {
            if (d->msg_is_signal(msg, "org.freedesktop.portal.Settings", "SettingChanged")) {
                NkwDBusMessageIter it;
                if (d->msg_iter_init(msg, &it) && d->msg_iter_get_arg_type(&it) == NKW_DBUS_TYPE_STRING) {
                    const char *ns = NULL;
                    d->msg_iter_get_basic(&it, &ns);
                    if (ns && strcmp(ns, "org.freedesktop.appearance") == 0 && d->msg_iter_next(&it) &&
                        d->msg_iter_get_arg_type(&it) == NKW_DBUS_TYPE_STRING) {
                        const char *key = NULL;
                        d->msg_iter_get_basic(&it, &key);
                        if (key && strcmp(key, "color-scheme") == 0 && d->msg_iter_next(&it)) {
                            uint32_t scheme = 0;
                            if (nkw_iter_read_u32_variant(d, &it, &scheme)) {
                                nkw_push_async(NKW_EV_THEME, scheme == 1 ? 1 : 0, 0, NULL, 0);
                            }
                        }
                    }
                }
            }
            d->msg_unref(msg);
        }
    }
    d->conn_close(conn);
    d->conn_unref(conn);
}

typedef struct {
    uint64_t token;
    int is_save;
    char *title;
    char *start_dir;
    char *name;
} NkwDialogArgs;

static void *nkw_dialog_thread(void *arg) {
    NkwDialogArgs *args = (NkwDialogArgs *)arg;
    char *chosen = NULL;
    uint32_t chosen_len = 0;
    NkwDBus *d = &g_nkw.dbus;

    if (nkw_dbus_load(d)) {
        NkwDBusError err;
        memset(&err, 0, sizeof(err));
        d->error_init(&err);
        DBusConnection *conn = d->bus_get_private(NKW_DBUS_BUS_SESSION, &err);
        if (conn && !d->error_is_set(&err)) {
            d->conn_set_exit_on_disconnect(conn, 0);
            const char *unique = d->bus_get_unique_name(conn);
            char sender[128] = {0};
            if (unique) {
                const char *src = unique[0] == ':' ? unique + 1 : unique;
                size_t si = 0;
                for (; src[si] && si + 1 < sizeof(sender); si++) {
                    sender[si] = src[si] == '.' ? '_' : src[si];
                }
            }
            char handle_tok[64];
            snprintf(handle_tok, sizeof(handle_tok), "napkin_%llu", (unsigned long long)args->token);
            char req_path[256];
            snprintf(req_path, sizeof(req_path), "/org/freedesktop/portal/desktop/request/%s/%s",
                     sender, handle_tok);

            char match[384];
            snprintf(match, sizeof(match),
                     "type='signal',interface='org.freedesktop.portal.Request',member='Response',path='%s'",
                     req_path);
            d->bus_add_match(conn, match, &err);
            d->error_free(&err);

            const char *method = args->is_save ? "SaveFile" : "OpenFile";
            DBusMessage *call = d->msg_new_method_call(
                "org.freedesktop.portal.Desktop",
                "/org/freedesktop/portal/desktop",
                "org.freedesktop.portal.FileChooser",
                method);
            if (call) {
                const char *parent = "";
                const char *title = args->title ? args->title : (args->is_save ? "Save" : "Open folder");
                NkwDBusMessageIter it, dict;
                d->msg_iter_init_append(call, &it);
                d->msg_iter_append_basic(&it, NKW_DBUS_TYPE_STRING, &parent);
                d->msg_iter_append_basic(&it, NKW_DBUS_TYPE_STRING, &title);
                d->msg_iter_open_container(&it, NKW_DBUS_TYPE_ARRAY, "{sv}", &dict);
                nkw_dict_add_string(d, &dict, "handle_token", handle_tok);
                nkw_dict_add_bool(d, &dict, "modal", 1);
                if (!args->is_save) nkw_dict_add_bool(d, &dict, "directory", 1);
                if (args->start_dir && args->start_dir[0] != '\0') {
                    nkw_dict_add_bytes(d, &dict, "current_folder", args->start_dir);
                }
                if (args->is_save && args->name && args->name[0] != '\0') {
                    nkw_dict_add_string(d, &dict, "current_name", args->name);
                }
                d->msg_iter_close_container(&it, &dict);

                DBusMessage *reply = d->conn_send_with_reply_and_block(conn, call, 5000, &err);
                d->msg_unref(call);
                int ok = 0;
                if (reply && !d->error_is_set(&err)) {
                    NkwDBusMessageIter rit;
                    if (d->msg_iter_init(reply, &rit) && d->msg_iter_get_arg_type(&rit) == 'o') {
                        const char *actual_path = NULL;
                        d->msg_iter_get_basic(&rit, &actual_path);
                        if (actual_path && strcmp(actual_path, req_path) != 0) {
                            snprintf(req_path, sizeof(req_path), "%s", actual_path);
                            snprintf(match, sizeof(match),
                                     "type='signal',interface='org.freedesktop.portal.Request',member='Response',path='%s'",
                                     req_path);
                            d->bus_add_match(conn, match, &err);
                            d->error_free(&err);
                        }
                        ok = 1;
                    }
                }
                if (reply) d->msg_unref(reply);
                d->error_free(&err);

                while (ok && !atomic_load_explicit(&g_nkw.stop_bg, memory_order_acquire)) {
                    if (!d->conn_read_write(conn, 250)) break;
                    DBusMessage *msg;
                    int done = 0;
                    while ((msg = d->conn_pop_message(conn)) != NULL) {
                        if (d->msg_is_signal(msg, "org.freedesktop.portal.Request", "Response")) {
                            const char *mp = d->msg_get_path(msg);
                            if (mp && strcmp(mp, req_path) == 0) {
                                NkwDBusMessageIter sit;
                                uint32_t code = 1;
                                if (d->msg_iter_init(msg, &sit) &&
                                    d->msg_iter_get_arg_type(&sit) == NKW_DBUS_TYPE_UINT32) {
                                    d->msg_iter_get_basic(&sit, &code);
                                    if (code == 0 && d->msg_iter_next(&sit) &&
                                        d->msg_iter_get_arg_type(&sit) == NKW_DBUS_TYPE_ARRAY) {
                                        NkwDBusMessageIter res_dict;
                                        d->msg_iter_recurse(&sit, &res_dict);
                                        while (d->msg_iter_get_arg_type(&res_dict) == NKW_DBUS_TYPE_DICT_ENTRY) {
                                            NkwDBusMessageIter entry;
                                            d->msg_iter_recurse(&res_dict, &entry);
                                            const char *k = NULL;
                                            if (d->msg_iter_get_arg_type(&entry) == NKW_DBUS_TYPE_STRING) {
                                                d->msg_iter_get_basic(&entry, &k);
                                                if (k && strcmp(k, "uris") == 0 && d->msg_iter_next(&entry) &&
                                                    d->msg_iter_get_arg_type(&entry) == NKW_DBUS_TYPE_VARIANT) {
                                                    NkwDBusMessageIter var, arr;
                                                    d->msg_iter_recurse(&entry, &var);
                                                    if (d->msg_iter_get_arg_type(&var) == NKW_DBUS_TYPE_ARRAY) {
                                                        d->msg_iter_recurse(&var, &arr);
                                                        if (d->msg_iter_get_arg_type(&arr) == NKW_DBUS_TYPE_STRING) {
                                                            const char *uri = NULL;
                                                            d->msg_iter_get_basic(&arr, &uri);
                                                            if (uri) {
                                                                size_t ul = strlen(uri);
                                                                uint8_t *dec = malloc(ul + 1);
                                                                if (dec) {
                                                                    uint32_t dl = nkw_decode_file_uri(
                                                                        (const uint8_t *)uri, (uint32_t)ul, dec, (uint32_t)ul);
                                                                    if (dl > 0) {
                                                                        chosen = (char *)dec;
                                                                        chosen_len = dl;
                                                                    } else {
                                                                        free(dec);
                                                                    }
                                                                }
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                            d->msg_iter_next(&res_dict);
                                        }
                                    }
                                }
                                done = 1;
                            }
                        }
                        d->msg_unref(msg);
                        if (done) break;
                    }
                    if (done) break;
                }
            }
        }
        d->error_free(&err);
        if (conn) { d->conn_close(conn); d->conn_unref(conn); }
    }

    atomic_store_explicit(&g_nkw.dialog_open, 0, memory_order_release);
    nkw_push_async(NKW_EV_DIALOG_CLOSED, 0, args->token, chosen, chosen_len);
    free(chosen);
    free(args->title);
    free(args->start_dir);
    free(args->name);
    free(args);
    return NULL;
}

static char *nkw_dup_slice(const uint8_t *p, uint32_t len) {
    char *s = malloc(len + 1);
    if (!s) return NULL;
    if (p && len > 0) memcpy(s, p, len);
    s[len] = '\0';
    return s;
}

static uint64_t nkw_start_dialog(int is_save, const uint8_t *title, uint32_t tl,
                                 const uint8_t *start_dir, uint32_t sl,
                                 const uint8_t *name, uint32_t nl) {
    if (!g_nkw.open) return 0;
    int expected = 0;
    if (!atomic_compare_exchange_strong(&g_nkw.dialog_open, &expected, 1)) return 0;
    if (g_nkw.dialog_thread_started) {
        pthread_join(g_nkw.dialog_thread, NULL);
        g_nkw.dialog_thread_started = 0;
    }
    NkwDialogArgs *args = calloc(1, sizeof(*args));
    if (!args) { atomic_store(&g_nkw.dialog_open, 0); return 0; }
    args->token = atomic_fetch_add(&g_nkw.next_token, 1);
    args->is_save = is_save;
    args->title = nkw_dup_slice(title, tl);
    args->start_dir = nkw_dup_slice(start_dir, sl);
    args->name = nkw_dup_slice(name, nl);
    if (pthread_create(&g_nkw.dialog_thread, NULL, nkw_dialog_thread, args) != 0) {
        free(args->title);
        free(args->start_dir);
        free(args->name);
        free(args);
        atomic_store(&g_nkw.dialog_open, 0);
        return 0;
    }
    g_nkw.dialog_thread_started = 1;
    return args->token;
}

// -- linux.h exports for linux_gl.c -------------------------------------------

void *nkw_display(void) { return g_nkw.display; }
void *nkw_surface(void) { return g_nkw.surface; }
void *nkw_symbol(const char *name) {
    if (!g_nkw.wl_lib || !name) return NULL;
    return dlsym(g_nkw.wl_lib, name);
}

// -- Public window API for pkg/mac --------------------------------------------

int32_t nkw_open(const uint8_t *title, uint32_t title_len, double w, double h,
                 double min_w, double min_h, int32_t resizable, int32_t activate) {
    (void)activate;
    if (g_nkw.open) return 3;
    nkw_ensure_wake_fd();
    if (!g_nkw.wl_lib) {
        g_nkw.wl_lib = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!g_nkw.wl_lib) g_nkw.wl_lib = dlopen("libwayland-client.so", RTLD_LAZY | RTLD_LOCAL);
        if (!g_nkw.wl_lib || !nkw_load_wl_syms(g_nkw.wl_lib)) {
            if (g_nkw.wl_lib) { dlclose(g_nkw.wl_lib); g_nkw.wl_lib = NULL; }
            return 1;
        }
    }
    g_nkw.display = nkw_wl_display_connect(NULL);
    if (!g_nkw.display) return 1;

    g_nkw.main_thread = pthread_self();
    g_nkw.logical_w = w > 1.0 ? w : 800.0;
    g_nkw.logical_h = h > 1.0 ? h : 600.0;
    g_nkw.scale = 1.0;
    g_nkw.int_scale = 1;
    g_nkw.preferred_int_scale = 0;
    g_nkw.has_frac_scale = 0;
    g_nkw.frac_scale_120 = 0;
    g_nkw.px_w = (uint32_t)llround(g_nkw.logical_w);
    g_nkw.px_h = (uint32_t)llround(g_nkw.logical_h);
    g_nkw.configured = 0;
    g_nkw.initial_configure_seen = 0;
    g_nkw.gl_attached = 0;
    g_nkw.pending_drawable = 0;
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
    g_nkw.mods = 0;
    g_nkw.kb_focused = 0;
    g_nkw.repeat_active = 0;
    g_nkw.repeat_rate = 0;
    g_nkw.repeat_delay_ms = 0;
    g_nkw.current_cursor = 0;
    g_nkw.pointer_enter_serial = 0;
    g_nkw.last_serial = 0;
    g_nkw.axis_active = 0;
    g_nkw.axis_source = -1;
    g_nkw.axis_dx = 0.0;
    g_nkw.axis_dy = 0.0;
    g_nkw.axis_discrete_x = 0;
    g_nkw.axis_discrete_y = 0;
    g_nkw.has_axis_dx = 0;
    g_nkw.has_axis_dy = 0;
    g_nkw.pinch_last_scale = 1.0;
    g_nkw.last_click_ms = 0;
    g_nkw.last_click_btn = 0;
    g_nkw.click_count = 0;
    g_nkw.ime_allowed = 0;
    g_nkw.ime_enabled = 0;
    g_nkw.ime_has_preedit = 0;
    g_nkw.ti_preedit_set = 0;
    g_nkw.ti_commit_set = 0;
    atomic_store_explicit(&g_nkw.stop_bg, 0, memory_order_release);
    atomic_store(&g_nkw.first_theme, 0);
    atomic_store_explicit(&g_nkw.dialog_open, 0, memory_order_release);
    for (int i = 0; i < NKW_SHM_BUFS; i++) g_nkw.shm_bufs[i].fd = -1;

    g_nkw.registry = wl_display_get_registry(g_nkw.display);
    if (!g_nkw.registry) { nkw_close(); return 1; }
    wl_registry_add_listener(g_nkw.registry, &registry_listener, NULL);
    nkw_wl_display_roundtrip(g_nkw.display);
    nkw_wl_display_roundtrip(g_nkw.display);

    if (!g_nkw.compositor || !g_nkw.wm_base || !g_nkw.shm) { nkw_close(); return 1; }

    g_nkw.surface = wl_compositor_create_surface(g_nkw.compositor);
    wl_surface_add_listener(g_nkw.surface, &surface_listener, NULL);

    if (g_nkw.viewporter) {
        g_nkw.viewport = wp_viewporter_get_viewport(g_nkw.viewporter, g_nkw.surface);
    }
    if (g_nkw.frac_mgr && g_nkw.viewport) {
        g_nkw.frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(g_nkw.frac_mgr, g_nkw.surface);
        if (g_nkw.frac_scale) {
            wp_fractional_scale_v1_add_listener(g_nkw.frac_scale, &frac_scale_listener, NULL);
        }
    }
    if (g_nkw.seat && g_nkw.data_mgr) {
        g_nkw.data_device = wl_data_device_manager_get_data_device(g_nkw.data_mgr, g_nkw.seat);
        if (g_nkw.data_device) wl_data_device_add_listener(g_nkw.data_device, &data_device_listener, NULL);
    }
    if (g_nkw.pointer && g_nkw.cursor_shape_mgr && !g_nkw.cursor_shape_dev) {
        g_nkw.cursor_shape_dev = wp_cursor_shape_manager_v1_get_pointer(g_nkw.cursor_shape_mgr, g_nkw.pointer);
    }
    if (g_nkw.pointer && g_nkw.gestures_mgr && !g_nkw.pinch) {
        g_nkw.pinch = zwp_pointer_gestures_v1_get_pinch_gesture(g_nkw.gestures_mgr, g_nkw.pointer);
        if (g_nkw.pinch) zwp_pointer_gesture_pinch_v1_add_listener(g_nkw.pinch, &pinch_listener, NULL);
    }
    if (g_nkw.seat && g_nkw.ti_mgr) {
        g_nkw.text_input = zwp_text_input_manager_v3_get_text_input(g_nkw.ti_mgr, g_nkw.seat);
        if (g_nkw.text_input) zwp_text_input_v3_add_listener(g_nkw.text_input, &text_input_listener, NULL);
    }

    g_nkw.xdg_surface = xdg_wm_base_get_xdg_surface(g_nkw.wm_base, g_nkw.surface);
    xdg_surface_add_listener(g_nkw.xdg_surface, &xdg_surface_listener, NULL);
    g_nkw.xdg_toplevel = xdg_surface_get_toplevel(g_nkw.xdg_surface);
    xdg_toplevel_add_listener(g_nkw.xdg_toplevel, &toplevel_listener, NULL);

    if (g_nkw.deco_mgr) {
        g_nkw.deco = zxdg_decoration_manager_v1_get_toplevel_decoration(g_nkw.deco_mgr, g_nkw.xdg_toplevel);
        if (g_nkw.deco) {
            zxdg_toplevel_decoration_v1_add_listener(g_nkw.deco, &deco_listener, NULL);
            zxdg_toplevel_decoration_v1_set_mode(g_nkw.deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
        }
    }

    xdg_toplevel_set_app_id(g_nkw.xdg_toplevel, "napkin-canvas");
    if (title && title_len > 0) {
        char *c_title = nkw_dup_slice(title, title_len);
        if (c_title) { xdg_toplevel_set_title(g_nkw.xdg_toplevel, c_title); free(c_title); }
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
    nkw_install_signals();
    if (pthread_create(&g_nkw.theme_thread, NULL, nkw_theme_thread, NULL) == 0) {
        g_nkw.theme_thread_started = 1;
    }
    nkw_request_redraw();
    return 0;
}

void nkw_close(void) {
    atomic_store_explicit(&g_nkw.stop_bg, 1, memory_order_release);
    nkw_restore_signals();
    if (g_nkw.theme_thread_started) {
        pthread_join(g_nkw.theme_thread, NULL);
        g_nkw.theme_thread_started = 0;
    }
    if (g_nkw.dialog_thread_started) {
        pthread_join(g_nkw.dialog_thread, NULL);
        g_nkw.dialog_thread_started = 0;
    }
    if (g_nkw.gl_attached) {
        if (nkg_detach) nkg_detach();
        g_nkw.gl_attached = 0;
    }
    nkw_free_all_shm_bufs();
    if (g_nkw.cursor_surface) { wl_surface_destroy(g_nkw.cursor_surface); g_nkw.cursor_surface = NULL; }
    if (g_nkw.cursor_theme) { g_nkw.cursor_lib.theme_destroy(g_nkw.cursor_theme); g_nkw.cursor_theme = NULL; }
    if (g_nkw.frame_cb) { wl_callback_destroy(g_nkw.frame_cb); g_nkw.frame_cb = NULL; }
    if (g_nkw.deco) { zxdg_toplevel_decoration_v1_destroy(g_nkw.deco); g_nkw.deco = NULL; }
    if (g_nkw.frac_scale) { wp_fractional_scale_v1_destroy(g_nkw.frac_scale); g_nkw.frac_scale = NULL; }
    if (g_nkw.viewport) { wp_viewport_destroy(g_nkw.viewport); g_nkw.viewport = NULL; }
    if (g_nkw.xdg_toplevel) { xdg_toplevel_destroy(g_nkw.xdg_toplevel); g_nkw.xdg_toplevel = NULL; }
    if (g_nkw.xdg_surface) { xdg_surface_destroy(g_nkw.xdg_surface); g_nkw.xdg_surface = NULL; }
    if (g_nkw.surface) { wl_surface_destroy(g_nkw.surface); g_nkw.surface = NULL; }
    if (g_nkw.text_input) { zwp_text_input_v3_destroy(g_nkw.text_input); g_nkw.text_input = NULL; }
    if (g_nkw.pinch) { zwp_pointer_gesture_pinch_v1_destroy(g_nkw.pinch); g_nkw.pinch = NULL; }
    if (g_nkw.cursor_shape_dev) { wp_cursor_shape_device_v1_destroy(g_nkw.cursor_shape_dev); g_nkw.cursor_shape_dev = NULL; }
    if (g_nkw.clip_source) { wl_data_source_destroy(g_nkw.clip_source); g_nkw.clip_source = NULL; }
    if (g_nkw.dnd_offer) {
        if (g_nkw.dnd_offer != g_nkw.sel_offer) nkw_offer_destroy(g_nkw.dnd_offer);
        g_nkw.dnd_offer = NULL;
    }
    if (g_nkw.sel_offer) { nkw_offer_destroy(g_nkw.sel_offer); g_nkw.sel_offer = NULL; }
    if (g_nkw.data_device) { wl_data_device_destroy(g_nkw.data_device); g_nkw.data_device = NULL; }
    if (g_nkw.keyboard) { wl_keyboard_destroy(g_nkw.keyboard); g_nkw.keyboard = NULL; }
    if (g_nkw.pointer) { wl_pointer_destroy(g_nkw.pointer); g_nkw.pointer = NULL; }
    if (g_nkw.seat) { wl_seat_destroy(g_nkw.seat); g_nkw.seat = NULL; }
    if (g_nkw.ti_mgr) { zwp_text_input_manager_v3_destroy(g_nkw.ti_mgr); g_nkw.ti_mgr = NULL; }
    if (g_nkw.gestures_mgr) { zwp_pointer_gestures_v1_destroy(g_nkw.gestures_mgr); g_nkw.gestures_mgr = NULL; }
    if (g_nkw.cursor_shape_mgr) { wp_cursor_shape_manager_v1_destroy(g_nkw.cursor_shape_mgr); g_nkw.cursor_shape_mgr = NULL; }
    if (g_nkw.frac_mgr) { wp_fractional_scale_manager_v1_destroy(g_nkw.frac_mgr); g_nkw.frac_mgr = NULL; }
    if (g_nkw.viewporter) { wp_viewporter_destroy(g_nkw.viewporter); g_nkw.viewporter = NULL; }
    if (g_nkw.deco_mgr) { zxdg_decoration_manager_v1_destroy(g_nkw.deco_mgr); g_nkw.deco_mgr = NULL; }
    if (g_nkw.data_mgr) { wl_data_device_manager_destroy(g_nkw.data_mgr); g_nkw.data_mgr = NULL; }
    for (size_t i = 0; i < g_nkw.output_count; i++) {
        if (g_nkw.outputs[i].output) wl_output_destroy(g_nkw.outputs[i].output);
    }
    g_nkw.output_count = 0;
    if (g_nkw.wm_base) { xdg_wm_base_destroy(g_nkw.wm_base); g_nkw.wm_base = NULL; }
    if (g_nkw.shm) { wl_shm_destroy(g_nkw.shm); g_nkw.shm = NULL; }
    if (g_nkw.compositor) { wl_compositor_destroy(g_nkw.compositor); g_nkw.compositor = NULL; }
    if (g_nkw.registry) { wl_registry_destroy(g_nkw.registry); g_nkw.registry = NULL; }
    if (g_nkw.display) {
        nkw_wl_display_flush(g_nkw.display);
        nkw_wl_display_disconnect(g_nkw.display);
        g_nkw.display = NULL;
    }
    if (g_nkw.compose_state && g_nkw.xkb.compose_state_unref) {
        g_nkw.xkb.compose_state_unref(g_nkw.compose_state);
        g_nkw.compose_state = NULL;
    }
    if (g_nkw.compose_table && g_nkw.xkb.compose_table_unref) {
        g_nkw.xkb.compose_table_unref(g_nkw.compose_table);
        g_nkw.compose_table = NULL;
    }
    if (g_nkw.xkb_state && g_nkw.xkb.state_unref) { g_nkw.xkb.state_unref(g_nkw.xkb_state); g_nkw.xkb_state = NULL; }
    if (g_nkw.xkb_keymap && g_nkw.xkb.keymap_unref) { g_nkw.xkb.keymap_unref(g_nkw.xkb_keymap); g_nkw.xkb_keymap = NULL; }
    if (g_nkw.xkb_ctx && g_nkw.xkb.context_unref) { g_nkw.xkb.context_unref(g_nkw.xkb_ctx); g_nkw.xkb_ctx = NULL; }
    free(g_nkw.clip_own); g_nkw.clip_own = NULL; g_nkw.clip_own_len = 0;
    free(g_nkw.clip_read_buf); g_nkw.clip_read_buf = NULL; g_nkw.clip_read_len = 0;
    free(g_nkw.ti_preedit_pending); g_nkw.ti_preedit_pending = NULL;
    free(g_nkw.ti_commit_pending); g_nkw.ti_commit_pending = NULL;
    g_nkw.open = 0;
    g_nkw.configured = 0;
    g_nkw.initial_configure_seen = 0;
    g_nkw.pending_drawable = 0;
    g_nkw.redraw_pending = 0;
    g_nkw.redraw_due = 0;
    g_nkw.repeat_active = 0;
    nkw_clear_queue();
}

int32_t nkw_is_open(void) { return g_nkw.open; }
uint64_t nkw_window_id(void) { return g_nkw.open ? 1 : 0; }

void nkw_metrics(uint32_t *w, uint32_t *h, double *scale) {
    if (w) *w = g_nkw.open ? g_nkw.px_w : 0;
    if (h) *h = g_nkw.open ? g_nkw.px_h : 0;
    if (scale) *scale = g_nkw.open ? g_nkw.scale : 1.0;
}

void nkw_set_title(const uint8_t *title, uint32_t len) {
    if (!g_nkw.xdg_toplevel) return;
    char *s = nkw_dup_slice(title, len);
    if (!s) return;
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

int32_t nkw_is_fullscreen(void) { return g_nkw.fullscreen; }
void nkw_focus(void) {}
double nkw_refresh_rate(void) { return g_nkw.refresh_hz; }
// Asked as soon as the window is open, for its first frame: the portal gets a moment to answer.
int32_t nkw_system_theme(void) {
    uint64_t until = nkw_now_ns() + 300000000ULL;
    int first;
    while (g_nkw.theme_thread_started && !(first = atomic_load(&g_nkw.first_theme)) && nkw_now_ns() < until) {
        struct timespec nap = { 0, 2000000 };
        nanosleep(&nap, NULL);
    }
    first = atomic_load(&g_nkw.first_theme);
    if (g_nkw.theme == 0 && first == 2) g_nkw.theme = 1;
    return g_nkw.theme;
}

void nkw_set_cursor(int32_t icon) {
    if (icon == g_nkw.current_cursor) return;
    g_nkw.current_cursor = icon;
    nkw_apply_cursor();
}

int32_t nkw_has_gl(void) { return g_nkw.gl_attached; }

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
        wl_surface_set_buffer_scale(g_nkw.surface, g_nkw.int_scale);
        nkg_present();
        if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
    }
}

void nkw_discard_drawable(void) { g_nkw.pending_drawable = 0; }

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

// -- Clipboard, IME, dialogs --------------------------------------------------

int32_t nkw_set_clipboard(const uint8_t *utf8, uint32_t len) {
    if (!g_nkw.open || !g_nkw.data_mgr || !g_nkw.data_device || len > NKW_MAX_TEXT) return 0;
    char *copy = malloc(len + 1);
    if (!copy) return 0;
    if (utf8 && len > 0) memcpy(copy, utf8, len);
    copy[len] = '\0';
    free(g_nkw.clip_own);
    g_nkw.clip_own = copy;
    g_nkw.clip_own_len = len;

    if (g_nkw.clip_source) {
        wl_data_source_destroy(g_nkw.clip_source);
        g_nkw.clip_source = NULL;
    }
    struct wl_data_source *src = wl_data_device_manager_create_data_source(g_nkw.data_mgr);
    if (!src) return 0;
    wl_data_source_add_listener(src, &data_source_listener, NULL);
    wl_data_source_offer(src, "text/plain;charset=utf-8");
    wl_data_source_offer(src, "text/plain");
    wl_data_source_offer(src, "UTF8_STRING");
    wl_data_device_set_selection(g_nkw.data_device, src, g_nkw.last_serial);
    g_nkw.clip_source = src;
    if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
    return 1;
}

int32_t nkw_clipboard_begin(void) {
    free(g_nkw.clip_read_buf);
    g_nkw.clip_read_buf = NULL;
    g_nkw.clip_read_len = 0;
    if (!g_nkw.open) return -1;
    // Avoid deadlocking when we own the selection.
    if (g_nkw.clip_source && g_nkw.clip_own) {
        char *copy = malloc(g_nkw.clip_own_len + 1);
        if (!copy) return -1;
        if (g_nkw.clip_own_len > 0) memcpy(copy, g_nkw.clip_own, g_nkw.clip_own_len);
        copy[g_nkw.clip_own_len] = '\0';
        g_nkw.clip_read_buf = copy;
        g_nkw.clip_read_len = g_nkw.clip_own_len;
        return (int32_t)g_nkw.clip_read_len;
    }
    const char *mime = NULL;
    if (g_nkw.sel_has_utf8) mime = "text/plain;charset=utf-8";
    else if (g_nkw.sel_has_utf8_string) mime = "UTF8_STRING";
    else if (g_nkw.sel_has_plain) mime = "text/plain";
    if (!g_nkw.sel_offer || !mime) return -1;
    uint32_t len = 0;
    char *buf = nkw_read_offer(g_nkw.sel_offer, mime, NKW_MAX_TEXT, &len);
    if (!buf) return -1;
    g_nkw.clip_read_buf = buf;
    g_nkw.clip_read_len = len;
    return (int32_t)len;
}

// Copied files as paths with a zero byte after each, for nkw_clipboard_take. Returns their length.
int32_t nkw_clipboard_files(void) {
    free(g_nkw.clip_read_buf);
    g_nkw.clip_read_buf = NULL;
    g_nkw.clip_read_len = 0;
    if (!g_nkw.open || !g_nkw.sel_offer || !g_nkw.sel_has_uri) return 0;
    uint32_t len = 0;
    char *raw = nkw_read_offer(g_nkw.sel_offer, "text/uri-list", NKW_MAX_TEXT, &len);
    if (!raw) return 0;
    char *paths = malloc((size_t)len + 16);
    if (paths) {
        g_nkw.clip_read_len = nkw_parse_uri_list((const uint8_t *)raw, len, (uint8_t *)paths, len + 16);
        g_nkw.clip_read_buf = paths;
    }
    free(raw);
    return (int32_t)g_nkw.clip_read_len;
}

// The copied PNG file, for nkw_clipboard_take. Returns its length, 0 for none, -1 above `most`.
int32_t nkw_clipboard_png(uint32_t most) {
    free(g_nkw.clip_read_buf);
    g_nkw.clip_read_buf = NULL;
    g_nkw.clip_read_len = 0;
    if (!g_nkw.open || !g_nkw.sel_offer || !g_nkw.sel_has_png || most >= INT32_MAX) return 0;
    uint32_t len = 0;
    char *buf = nkw_read_offer(g_nkw.sel_offer, "image/png", most + 1, &len);
    if (!buf) return 0;
    if (len > most) {
        free(buf);
        return -1;
    }
    g_nkw.clip_read_buf = buf;
    g_nkw.clip_read_len = len;
    return (int32_t)len;
}

uint32_t nkw_local_time(uint8_t *buf, uint32_t cap) {
    time_t now = time(NULL);
    struct tm t;
    if (!localtime_r(&now, &t)) return 0;
    return (uint32_t)strftime((char *)buf, cap, "%Y-%m-%d-%H%M%S", &t);
}

uint32_t nkw_clipboard_take(uint8_t *buf, uint32_t cap) {
    uint32_t n = 0;
    if (g_nkw.clip_read_buf && buf && cap > 0) {
        n = g_nkw.clip_read_len < cap ? g_nkw.clip_read_len : cap;
        memcpy(buf, g_nkw.clip_read_buf, n);
    }
    free(g_nkw.clip_read_buf);
    g_nkw.clip_read_buf = NULL;
    g_nkw.clip_read_len = 0;
    return n;
}

void nkw_set_ime_allowed(int32_t allowed) {
    g_nkw.ime_allowed = allowed ? 1 : 0;
    nkw_ime_sync();
}

void nkw_set_ime_cursor_area(double x, double y, double w, double h) {
    g_nkw.ime_x = x;
    g_nkw.ime_y = y;
    g_nkw.ime_w = w;
    g_nkw.ime_h = h;
    if (g_nkw.text_input && g_nkw.ime_enabled) {
        zwp_text_input_v3_set_cursor_rectangle(
            g_nkw.text_input,
            (int32_t)llround(x), (int32_t)llround(y),
            (int32_t)llround(w > 1.0 ? w : 1.0),
            (int32_t)llround(h > 1.0 ? h : 1.0));
        zwp_text_input_v3_commit(g_nkw.text_input);
        if (g_nkw.display) nkw_wl_display_flush(g_nkw.display);
    }
}

uint64_t nkw_pick_folder(const uint8_t *t, uint32_t tl, const uint8_t *s, uint32_t sl) {
    return nkw_start_dialog(0, t, tl, s, sl, NULL, 0);
}

uint64_t nkw_save_file(const uint8_t *t, uint32_t tl, const uint8_t *s, uint32_t sl,
                       const uint8_t *n, uint32_t nl) {
    return nkw_start_dialog(1, t, tl, s, sl, n, nl);
}

// -- Event loop ---------------------------------------------------------------

static void nkw_tick_repeat(uint64_t now) {
    if (!g_nkw.repeat_active || g_nkw.repeat_rate <= 0 || !g_nkw.kb_focused) return;
    if (now < g_nkw.repeat_next_ns) return;
    uint64_t interval = 1000000000ULL / (uint64_t)g_nkw.repeat_rate;
    g_nkw.repeat_next_ns = now + interval;
    nkw_emit_key(g_nkw.repeat_evdev, 1, 1,
                 g_nkw.repeat_chars, g_nkw.repeat_chars_len,
                 g_nkw.repeat_ignoring, g_nkw.repeat_ignoring_len,
                 g_nkw.repeat_unmod, g_nkw.repeat_unmod_len);
}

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
        nkw_tick_repeat(now);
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
        if (g_nkw.repeat_active && g_nkw.repeat_rate > 0 && g_nkw.kb_focused) {
            if (g_nkw.repeat_next_ns < wait_until) wait_until = g_nkw.repeat_next_ns;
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

#endif
