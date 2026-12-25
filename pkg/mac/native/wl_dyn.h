#ifndef NAPKIN_WL_DYN_H
#define NAPKIN_WL_DYN_H

#ifdef __linux__

#include <dlfcn.h>
#include <stdarg.h>
#include <wayland-client-core.h>

static struct wl_display *(*nkw_wl_display_connect)(const char *name);
static void (*nkw_wl_display_disconnect)(struct wl_display *display);
static int (*nkw_wl_display_get_fd)(struct wl_display *display);
static int (*nkw_wl_display_dispatch_pending)(struct wl_display *display);
static int (*nkw_wl_display_prepare_read)(struct wl_display *display);
static int (*nkw_wl_display_read_events)(struct wl_display *display);
static void (*nkw_wl_display_cancel_read)(struct wl_display *display);
static int (*nkw_wl_display_flush)(struct wl_display *display);
static int (*nkw_wl_display_roundtrip)(struct wl_display *display);
static int (*nkw_wl_display_get_error)(struct wl_display *display);

static struct wl_proxy *(*nkw_wl_proxy_marshal_flags)(
    struct wl_proxy *proxy, uint32_t opcode,
    const struct wl_interface *interface, uint32_t version,
    uint32_t flags, ...);
static int (*nkw_wl_proxy_add_listener)(
    struct wl_proxy *proxy, void (**implementation)(void), void *data);
static void (*nkw_wl_proxy_destroy)(struct wl_proxy *proxy);
static void (*nkw_wl_proxy_set_user_data)(struct wl_proxy *proxy, void *user_data);
static void *(*nkw_wl_proxy_get_user_data)(struct wl_proxy *proxy);
static uint32_t (*nkw_wl_proxy_get_version)(struct wl_proxy *proxy);

#define wl_proxy_marshal_flags  nkw_wl_proxy_marshal_flags
#define wl_proxy_add_listener   nkw_wl_proxy_add_listener
#define wl_proxy_destroy        nkw_wl_proxy_destroy
#define wl_proxy_set_user_data  nkw_wl_proxy_set_user_data
#define wl_proxy_get_user_data  nkw_wl_proxy_get_user_data
#define wl_proxy_get_version    nkw_wl_proxy_get_version

static int nkw_load_wl_syms(void *lib) {
    if (!lib) return 0;
#define LOAD(fn) do { \
    *(void **)(&nkw_##fn) = dlsym(lib, #fn); \
    if (!nkw_##fn) return 0; \
} while (0)
    LOAD(wl_display_connect);
    LOAD(wl_display_disconnect);
    LOAD(wl_display_get_fd);
    LOAD(wl_display_dispatch_pending);
    LOAD(wl_display_prepare_read);
    LOAD(wl_display_read_events);
    LOAD(wl_display_cancel_read);
    LOAD(wl_display_flush);
    LOAD(wl_display_roundtrip);
    LOAD(wl_display_get_error);
    LOAD(wl_proxy_marshal_flags);
    LOAD(wl_proxy_add_listener);
    LOAD(wl_proxy_destroy);
    LOAD(wl_proxy_set_user_data);
    LOAD(wl_proxy_get_user_data);
    LOAD(wl_proxy_get_version);
#undef LOAD
    return 1;
}

#endif

#endif
