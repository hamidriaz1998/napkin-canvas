#ifndef NAPKIN_LINUX_PORTAL_H
#define NAPKIN_LINUX_PORTAL_H

#ifdef __linux__

#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// ABI-frozen libdbus-1 types so we don't depend on distro-specific -I paths.
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef uint32_t dbus_bool_t;
typedef uint32_t dbus_uint32_t;

typedef struct {
    const char *name;
    const char *message;
    unsigned int dummy1 : 1;
    unsigned int dummy2 : 1;
    unsigned int dummy3 : 1;
    unsigned int dummy4 : 1;
    unsigned int dummy5 : 1;
    void *padding1;
} NkwDBusError;

typedef struct {
    void *dummy1;
    void *dummy2;
    dbus_uint32_t dummy3;
    int dummy4, dummy5, dummy6, dummy7, dummy8, dummy9, dummy10, dummy11, pad1;
    void *pad2;
    void *pad3;
} NkwDBusMessageIter;

enum {
    NKW_DBUS_BUS_SESSION = 0,
    NKW_DBUS_TYPE_BOOLEAN = 'b',
    NKW_DBUS_TYPE_UINT32 = 'u',
    NKW_DBUS_TYPE_STRING = 's',
    NKW_DBUS_TYPE_ARRAY = 'a',
    NKW_DBUS_TYPE_VARIANT = 'v',
    NKW_DBUS_TYPE_DICT_ENTRY = 'e',
    NKW_DBUS_MESSAGE_TYPE_SIGNAL = 4,
};

typedef struct {
    void *lib;
    int loaded;
    void (*error_init)(NkwDBusError *);
    void (*error_free)(NkwDBusError *);
    dbus_bool_t (*error_is_set)(const NkwDBusError *);
    DBusConnection *(*bus_get_private)(int, NkwDBusError *);
    void (*conn_set_exit_on_disconnect)(DBusConnection *, dbus_bool_t);
    void (*conn_close)(DBusConnection *);
    void (*conn_unref)(DBusConnection *);
    dbus_bool_t (*conn_read_write)(DBusConnection *, int);
    DBusMessage *(*conn_pop_message)(DBusConnection *);
    DBusMessage *(*conn_send_with_reply_and_block)(DBusConnection *, DBusMessage *, int, NkwDBusError *);
    void (*bus_add_match)(DBusConnection *, const char *, NkwDBusError *);
    const char *(*bus_get_unique_name)(DBusConnection *);
    DBusMessage *(*msg_new_method_call)(const char *, const char *, const char *, const char *);
    void (*msg_unref)(DBusMessage *);
    int (*msg_get_type)(DBusMessage *);
    dbus_bool_t (*msg_is_signal)(DBusMessage *, const char *, const char *);
    const char *(*msg_get_path)(DBusMessage *);
    dbus_bool_t (*msg_iter_init)(DBusMessage *, NkwDBusMessageIter *);
    void (*msg_iter_init_append)(DBusMessage *, NkwDBusMessageIter *);
    dbus_bool_t (*msg_iter_append_basic)(NkwDBusMessageIter *, int, const void *);
    dbus_bool_t (*msg_iter_open_container)(NkwDBusMessageIter *, int, const char *, NkwDBusMessageIter *);
    dbus_bool_t (*msg_iter_close_container)(NkwDBusMessageIter *, NkwDBusMessageIter *);
    int (*msg_iter_get_arg_type)(NkwDBusMessageIter *);
    void (*msg_iter_get_basic)(NkwDBusMessageIter *, void *);
    void (*msg_iter_recurse)(NkwDBusMessageIter *, NkwDBusMessageIter *);
    dbus_bool_t (*msg_iter_next)(NkwDBusMessageIter *);
} NkwDBus;

static int nkw_dbus_load(NkwDBus *d) {
    if (d->loaded) return d->lib != NULL;
    d->loaded = 1;
    d->lib = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_LOCAL);
    if (!d->lib) d->lib = dlopen("libdbus-1.so", RTLD_LAZY | RTLD_LOCAL);
    if (!d->lib) return 0;
#define DLOAD(field, sym) do { \
    *(void **)(&d->field) = dlsym(d->lib, sym); \
    if (!d->field) { dlclose(d->lib); d->lib = NULL; return 0; } \
} while (0)
    DLOAD(error_init, "dbus_error_init");
    DLOAD(error_free, "dbus_error_free");
    DLOAD(error_is_set, "dbus_error_is_set");
    DLOAD(bus_get_private, "dbus_bus_get_private");
    DLOAD(conn_set_exit_on_disconnect, "dbus_connection_set_exit_on_disconnect");
    DLOAD(conn_close, "dbus_connection_close");
    DLOAD(conn_unref, "dbus_connection_unref");
    DLOAD(conn_read_write, "dbus_connection_read_write");
    DLOAD(conn_pop_message, "dbus_connection_pop_message");
    DLOAD(conn_send_with_reply_and_block, "dbus_connection_send_with_reply_and_block");
    DLOAD(bus_add_match, "dbus_bus_add_match");
    DLOAD(bus_get_unique_name, "dbus_bus_get_unique_name");
    DLOAD(msg_new_method_call, "dbus_message_new_method_call");
    DLOAD(msg_unref, "dbus_message_unref");
    DLOAD(msg_get_type, "dbus_message_get_type");
    DLOAD(msg_is_signal, "dbus_message_is_signal");
    DLOAD(msg_get_path, "dbus_message_get_path");
    DLOAD(msg_iter_init, "dbus_message_iter_init");
    DLOAD(msg_iter_init_append, "dbus_message_iter_init_append");
    DLOAD(msg_iter_append_basic, "dbus_message_iter_append_basic");
    DLOAD(msg_iter_open_container, "dbus_message_iter_open_container");
    DLOAD(msg_iter_close_container, "dbus_message_iter_close_container");
    DLOAD(msg_iter_get_arg_type, "dbus_message_iter_get_arg_type");
    DLOAD(msg_iter_get_basic, "dbus_message_iter_get_basic");
    DLOAD(msg_iter_recurse, "dbus_message_iter_recurse");
    DLOAD(msg_iter_next, "dbus_message_iter_next");
#undef DLOAD
    return 1;
}

static int nkw_hex_val(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decodes one file:// URI (no trailing CR/LF) into a local path. Returns length, or 0 if invalid.
static uint32_t nkw_decode_file_uri(const uint8_t *src, uint32_t len, uint8_t *dst, uint32_t cap) {
    if (!src || len < 7 || !dst || cap == 0) return 0;
    if (memcmp(src, "file://", 7) != 0) return 0;
    uint32_t i = 7;
    // Allow file:///path or file://localhost/path; reject remote hosts.
    if (i < len && src[i] != '/') {
        if (len - i >= 10 && memcmp(src + i, "localhost/", 10) == 0) {
            i += 9;
        } else {
            return 0;
        }
    }
    if (i >= len || src[i] != '/') return 0;
    uint32_t out = 0;
    while (i < len && out < cap) {
        if (src[i] == '%' && i + 2 < len) {
            int hi = nkw_hex_val(src[i + 1]);
            int lo = nkw_hex_val(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                uint8_t b = (uint8_t)((hi << 4) | lo);
                if (b == 0) return 0; // reject embedded NUL
                dst[out++] = b;
                i += 3;
                continue;
            }
        }
        if (src[i] == 0) return 0;
        dst[out++] = src[i++];
    }
    if (i < len) return 0; // truncated
    return out;
}

// Parses text/uri-list into NUL-separated local paths. Exported for unit tests.
uint32_t nkw_parse_uri_list(const uint8_t *src, uint32_t src_len, uint8_t *dst, uint32_t dst_cap) {
    if (!src || src_len == 0 || !dst || dst_cap == 0) return 0;
    uint32_t out = 0;
    uint32_t i = 0;
    while (i < src_len) {
        uint32_t start = i;
        while (i < src_len && src[i] != '\n' && src[i] != '\r') i++;
        uint32_t end = i;
        while (i < src_len && (src[i] == '\n' || src[i] == '\r')) i++;
        if (end <= start) continue;
        if (src[start] == '#') continue;
        if (out + 1 >= dst_cap) break;
        uint32_t n = nkw_decode_file_uri(src + start, end - start, dst + out, dst_cap - out - 1);
        if (n > 0) {
            out += n;
            dst[out++] = 0;
        }
    }
    return out;
}

static void nkw_dict_add_string(NkwDBus *d, NkwDBusMessageIter *dict,
                                const char *key, const char *val) {
    NkwDBusMessageIter entry, var;
    d->msg_iter_open_container(dict, NKW_DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    d->msg_iter_append_basic(&entry, NKW_DBUS_TYPE_STRING, &key);
    d->msg_iter_open_container(&entry, NKW_DBUS_TYPE_VARIANT, "s", &var);
    d->msg_iter_append_basic(&var, NKW_DBUS_TYPE_STRING, &val);
    d->msg_iter_close_container(&entry, &var);
    d->msg_iter_close_container(dict, &entry);
}

static void nkw_dict_add_bool(NkwDBus *d, NkwDBusMessageIter *dict,
                              const char *key, dbus_bool_t val) {
    NkwDBusMessageIter entry, var;
    d->msg_iter_open_container(dict, NKW_DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    d->msg_iter_append_basic(&entry, NKW_DBUS_TYPE_STRING, &key);
    d->msg_iter_open_container(&entry, NKW_DBUS_TYPE_VARIANT, "b", &var);
    d->msg_iter_append_basic(&var, NKW_DBUS_TYPE_BOOLEAN, &val);
    d->msg_iter_close_container(&entry, &var);
    d->msg_iter_close_container(dict, &entry);
}

static void nkw_dict_add_bytes(NkwDBus *d, NkwDBusMessageIter *dict,
                               const char *key, const char *val) {
    // Portal current_folder / current_file use type 'ay' (NUL-terminated byte array).
    NkwDBusMessageIter entry, var, arr;
    d->msg_iter_open_container(dict, NKW_DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    d->msg_iter_append_basic(&entry, NKW_DBUS_TYPE_STRING, &key);
    d->msg_iter_open_container(&entry, NKW_DBUS_TYPE_VARIANT, "ay", &var);
    d->msg_iter_open_container(&var, NKW_DBUS_TYPE_ARRAY, "y", &arr);
    size_t len = strlen(val) + 1;
    for (size_t i = 0; i < len; i++) {
        uint8_t b = (uint8_t)val[i];
        d->msg_iter_append_basic(&arr, 'y', &b);
    }
    d->msg_iter_close_container(&var, &arr);
    d->msg_iter_close_container(&entry, &var);
    d->msg_iter_close_container(dict, &entry);
}

// Extracts uint32 from a possibly-nested DBus variant.
static int nkw_iter_read_u32_variant(NkwDBus *d, NkwDBusMessageIter *it, uint32_t *out) {
    int depth = 0;
    NkwDBusMessageIter cur = *it;
    while (d->msg_iter_get_arg_type(&cur) == NKW_DBUS_TYPE_VARIANT && depth < 4) {
        NkwDBusMessageIter sub;
        d->msg_iter_recurse(&cur, &sub);
        cur = sub;
        depth++;
    }
    if (d->msg_iter_get_arg_type(&cur) == NKW_DBUS_TYPE_UINT32) {
        d->msg_iter_get_basic(&cur, out);
        return 1;
    }
    return 0;
}

#endif

#endif
