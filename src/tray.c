/* tray.c — org.kde.StatusNotifierWatcher implementation. */

#include "tray.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dbus/dbus.h>

#include "icon.h"
#include "render.h"

#define MAX_ITEMS 32

/* Upper bounds for blocking D-Bus calls so a dead peer can never stall the
 * UI loop for long. Property/metadata reads are tiny; the one-time watcher
 * enumeration gets a slightly larger budget. */
#define TRAY_PROP_TIMEOUT_MS 300
#define TRAY_PROBE_TIMEOUT_MS 500
#define TRAY_ENUM_TIMEOUT_MS 800

/* Lazy ListNames rescan cadence and metadata retry spacing. */
#define TRAY_SCAN_INTERVAL_MS 5000
#define TRAY_META_RETRY_MS 3000
/* Unresolved items are retried at most this many times, then dropped so a
 * phantom "?" box never lingers forever. */
#define TRAY_MAX_RESOLVE_ATTEMPTS 5

typedef struct {
    char service[160];
    char path[256];          /* registered/given object path */
    bool path_form;          /* registered at a custom (non-default) path */
    bool resolved;           /* metadata + activation path confirmed */
    int resolve_attempts;    /* failed resolve_item() rounds so far */
    char icon_theme_path[256]; /* IconThemePath property, for file fallback */
    char icon_name[160];
    char title[128];
    cairo_surface_t *icon;
    int icon_size;
    bool icon_owned; /* icon came from decode_icon_pixmap(): we own it */
    /* IconPixmap wire data (ARGB big-endian), decoded on demand. */
    unsigned char *pixbuf;
    size_t pixbuf_len;
    int pixbuf_w;
    int pixbuf_h;
    bool meta_pending;      /* metadata fetch timed out; retry later */
    long long meta_retry_at; /* monotonic ms deadline for the retry */
} TrayItem;

static struct {
    DBusConnection *conn;
    bool active;
    bool observer; /* true when another process owns the watcher name */
    bool in_filter; /* true while dispatching inside tray_filter() */
    TrayItem items[MAX_ITEMS];
    int count;
    void (*cb)(void *ud);
    void *cb_ud;
    long long next_scan_at; /* monotonic ms deadline for ListNames scan */
} T;

static long long now_ms(void) {
    return render_now_ms();
}

/* Debug logging: only when MANGOWM_PANEL_DEBUG is set in the environment. */
static void tray_dbg(const char *fmt, ...) {
    if (!getenv("MANGOWM_PANEL_DEBUG")) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[tray] ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static void tray_changed(void) {
    if (T.cb) T.cb(T.cb_ud);
}

/* One entry per service name: a service may register several object paths,
 * but the tray shows a single icon per service. */
static int find_item_by_service(const char *service) {
    for (int i = 0; i < T.count; i++)
        if (!strcmp(T.items[i].service, service)) return i;
    return -1;
}

/* Resolved-only views: unresolved items are never drawn or clicked, so the
 * public API indexes a compact resolved list. */
static int resolved_count(void) {
    int n = 0;
    for (int i = 0; i < T.count; i++)
        if (T.items[i].resolved) n++;
    return n;
}

static int resolved_index(int n) {
    if (n < 0) return -1;
    int seen = 0;
    for (int i = 0; i < T.count; i++) {
        if (!T.items[i].resolved) continue;
        if (seen == n) return i;
        seen++;
    }
    return -1;
}

static char *get_string_prop(const char *service, const char *path,
                             const char *iface, const char *prop,
                             int timeout_ms) {
    if (!T.conn) return NULL;
    DBusMessage *msg = dbus_message_new_method_call(service, path,
            "org.freedesktop.DBus.Properties", "Get");
    if (!msg) return NULL;
    const char *iface_arg = iface;
    const char *prop_arg = prop;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface_arg,
                             DBUS_TYPE_STRING, &prop_arg, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            timeout_ms, &err);
    dbus_message_unref(msg);
    if (!reply) { dbus_error_free(&err); return NULL; }
    DBusMessageIter it, var;
    char *out = NULL;
    if (dbus_message_iter_init(reply, &it) &&
        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &var);
        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRING) {
            const char *s = NULL;
            dbus_message_iter_get_basic(&var, &s);
            if (s) out = strdup(s);
        }
    }
    dbus_message_unref(reply);
    return out;
}

/* Liveness probe: does Properties.Get("Id") on this candidate path return a
 * successful reply? Used to pick the object path an item actually lives at. */
static bool probe_id(const char *service, const char *path) {
    char *id = get_string_prop(service, path, "org.kde.StatusNotifierItem",
                               "Id", TRAY_PROBE_TIMEOUT_MS);
    if (!id) return false;
    free(id);
    return true;
}

/* Fetch the IconPixmap property (variant of array of (iiay): width, height,
 * ARGB big-endian bytes). Returns a malloc'd copy of the first pixmap's
 * pixel data, or NULL. */
static unsigned char *get_icon_pixmap(const char *service, const char *path,
                                      size_t *out_len, int *out_w, int *out_h) {
    if (!T.conn || !out_len || !out_w || !out_h) return NULL;
    *out_len = 0;
    *out_w = 0;
    *out_h = 0;
    DBusMessage *msg = dbus_message_new_method_call(service, path,
            "org.freedesktop.DBus.Properties", "Get");
    if (!msg) return NULL;
    const char *iface_arg = "org.kde.StatusNotifierItem";
    const char *prop_arg = "IconPixmap";
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface_arg,
                             DBUS_TYPE_STRING, &prop_arg, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_PROP_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) { dbus_error_free(&err); return NULL; }

    unsigned char *data = NULL;
    DBusMessageIter it, var, arr, ent, dat;
    if (dbus_message_iter_init(reply, &it) &&
        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &var);
        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&var, &arr);
            while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT) {
                dbus_message_iter_recurse(&arr, &ent);
                int w = 0, h = 0;
                dbus_int32_t v32 = 0;
                if (dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_INT32) {
                    dbus_message_iter_get_basic(&ent, &v32);
                    w = v32;
                }
                dbus_message_iter_next(&ent);
                if (dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_INT32) {
                    dbus_message_iter_get_basic(&ent, &v32);
                    h = v32;
                }
                dbus_message_iter_next(&ent);
                if (dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_ARRAY) {
                    dbus_message_iter_recurse(&ent, &dat);
                    if (dbus_message_iter_get_arg_type(&dat) == DBUS_TYPE_BYTE) {
                        void *buf = NULL;
                        int n = 0;
                        dbus_message_iter_get_fixed_array(&dat, &buf, &n);
                        long len = (long)n;
                        if (w > 0 && h > 0 && len > 0 && buf) {
                            size_t need = (size_t)len;
                            unsigned char *copy = malloc(need);
                            if (copy) {
                                memcpy(copy, buf, need);
                                data = copy;
                                *out_len = need;
                                *out_w = w;
                                *out_h = h;
                                break;
                            }
                        }
                    }
                }
                dbus_message_iter_next(&arr);
            }
        }
    }
    dbus_message_unref(reply);
    return data;
}

/* Decode cached IconPixmap wire data into a cairo surface. Wire format is
 * ARGB big-endian bytes; cairo wants native ARGB32 (same byte-swap pattern
 * as notify.c convert_icon_data). Caller owns the returned surface. */
static cairo_surface_t *decode_icon_pixmap(const TrayItem *it) {
    if (!it->pixbuf || it->pixbuf_w <= 0 || it->pixbuf_h <= 0) return NULL;
    size_t need = (size_t)it->pixbuf_w * (size_t)it->pixbuf_h * 4;
    if (it->pixbuf_len < need) return NULL;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
            it->pixbuf_w, it->pixbuf_h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        return NULL;
    }
    unsigned char *dst = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);
    const unsigned char *src = it->pixbuf;
    for (int y = 0; y < it->pixbuf_h; y++) {
        for (int x = 0; x < it->pixbuf_w; x++) {
            /* wire format: ARGB big-endian bytes */
            unsigned char a = src[((size_t)y * it->pixbuf_w + x) * 4 + 0];
            unsigned char r = src[((size_t)y * it->pixbuf_w + x) * 4 + 1];
            unsigned char g = src[((size_t)y * it->pixbuf_w + x) * 4 + 2];
            unsigned char b = src[((size_t)y * it->pixbuf_w + x) * 4 + 3];
            uint32_t *p = (uint32_t *)(dst + (size_t)y * stride + (size_t)x * 4);
            *p = ((uint32_t)a << 24) | ((uint32_t)r << 16) |
                 ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
    cairo_surface_mark_dirty(s);
    return s;
}

static void item_invalidate_icon(TrayItem *it) {
    if (it->icon_owned && it->icon) cairo_surface_destroy(it->icon);
    it->icon = NULL;
    it->icon_owned = false;
    it->icon_size = 0;
}

static void item_free_pixbuf(TrayItem *it) {
    if (it->pixbuf) {
        free(it->pixbuf);
        it->pixbuf = NULL;
    }
    it->pixbuf_len = 0;
    it->pixbuf_w = 0;
    it->pixbuf_h = 0;
}

static void item_free(TrayItem *it) {
    item_invalidate_icon(it);
    item_free_pixbuf(it);
}

/* Fetch Id/Title/IconName/IconThemePath/IconPixmap for one item using the
 * item's currently-selected object path (it->path). Returns true when at
 * least one metadata field could be read. The Id probe doubles as a
 * liveness/timeout check performed by the caller (resolve_item). */
static bool fetch_item_meta(TrayItem *it) {
    bool got_any = false;

    char *title = get_string_prop(it->service, it->path,
                                  "org.kde.StatusNotifierItem", "Title",
                                  TRAY_PROP_TIMEOUT_MS);
    if (title) {
        snprintf(it->title, sizeof(it->title), "%s", title);
        free(title);
        got_any = true;
    }
    char *name = get_string_prop(it->service, it->path,
                                 "org.kde.StatusNotifierItem", "IconName",
                                 TRAY_PROP_TIMEOUT_MS);
    if (name) {
        snprintf(it->icon_name, sizeof(it->icon_name), "%s", name);
        free(name);
        got_any = true;
    }
    /* IconThemePath lets us load <dir>/<IconName>.{png,svg} from disk when
     * the themed lookup fails (see tray_item_icon below). */
    char *theme = get_string_prop(it->service, it->path,
                                  "org.kde.StatusNotifierItem", "IconThemePath",
                                  TRAY_PROP_TIMEOUT_MS);
    if (theme) {
        snprintf(it->icon_theme_path, sizeof(it->icon_theme_path), "%s", theme);
        free(theme);
        got_any = true;
    }
    size_t plen = 0;
    int pw = 0, ph = 0;
    unsigned char *pix = get_icon_pixmap(it->service, it->path, &plen, &pw, &ph);
    if (pix) {
        item_free_pixbuf(it);
        it->pixbuf = pix;
        it->pixbuf_len = plen;
        it->pixbuf_w = pw;
        it->pixbuf_h = ph;
        item_invalidate_icon(it);
        got_any = true;
    }
    return got_any;
}

/* Resolve an item's object path and fetch its metadata. Candidate paths are
 * tried in order: the registered/given path first, then the standard
 * "/StatusNotifierItem". The first candidate whose Properties.Get("Id")
 * succeeds wins; it->path is updated and it->resolved set. Returns true on
 * success. On failure the item is marked meta-pending and retried later from
 * tray_dispatch (never blocking inside a D-Bus filter callback). */
static bool resolve_item(TrayItem *it) {
    if (T.in_filter) {
        /* Defer: add_item() may run inside the D-Bus filter, where a blocking
         * send_with_reply_and_block() would deadlock. Retry from dispatch. */
        it->meta_pending = true;
        it->meta_retry_at = 0;
        return false;
    }

    const char *cands[2];
    int nc = 0;
    cands[nc++] = it->path;
    if (strcmp(it->path, "/StatusNotifierItem") != 0)
        cands[nc++] = "/StatusNotifierItem";

    for (int i = 0; i < nc; i++) {
        if (probe_id(it->service, cands[i])) {
            /* cands[0] may already point at it->path: copying a buffer into
             * itself with snprintf() is undefined and can clear it. */
            if (strcmp(it->path, cands[i]) != 0)
                snprintf(it->path, sizeof(it->path), "%s", cands[i]);
            it->resolved = true;
            it->resolve_attempts = 0;
            it->meta_pending = false;
            it->meta_retry_at = 0;
            fetch_item_meta(it);
            tray_dbg("resolved %s%s", it->service, it->path);
            return true;
        }
    }

    it->resolved = false;
    it->resolve_attempts++;
    it->meta_pending = true;
    it->meta_retry_at = now_ms() + TRAY_META_RETRY_MS;
    tray_dbg("resolution failed (attempt %d) %s%s", it->resolve_attempts,
             it->service, it->path);
    return false;
}

static void emit_item_signal(const char *member, const char *service) {
    if (!T.conn) return;
    DBusMessage *sig = dbus_message_new_signal("/StatusNotifierWatcher",
            "org.kde.StatusNotifierWatcher", member);
    if (!sig) return;
    dbus_message_append_args(sig, DBUS_TYPE_STRING, &service, DBUS_TYPE_INVALID);
    dbus_connection_send(T.conn, sig, NULL);
    dbus_message_unref(sig);
}

/* Subscribe to per-item signals of one tray service so that
 * NewIcon/NewTitle/NewStatus/NewToolTip from that item reach us. */
static void add_item_match_rule(const char *service) {
    if (!T.conn || !service || !service[0]) return;
    DBusError derr;
    dbus_error_init(&derr);
    char rule[320];
    snprintf(rule, sizeof(rule),
             "type='signal',sender='%s',"
             "interface='org.kde.StatusNotifierItem',"
             "path='/StatusNotifierItem'", service);
    dbus_bus_add_match(T.conn, rule, &derr);
    dbus_connection_flush(T.conn);
    dbus_error_free(&derr);
}

static void add_item(const char *service, const char *path) {
    if (T.count >= MAX_ITEMS) return;
    if (find_item_by_service(service) >= 0) return;
    TrayItem *it = &T.items[T.count++];
    memset(it, 0, sizeof(*it));
    if (!path || !path[0]) path = "/StatusNotifierItem";
    snprintf(it->service, sizeof(it->service), "%s", service);
    snprintf(it->path, sizeof(it->path), "%s", path);
    it->path_form = (strcmp(path, "/StatusNotifierItem") != 0);
    it->resolved = false;
    it->resolve_attempts = 0;
    /* Metadata is fetched lazily from tray_dispatch(): add_item() may run
     * inside the D-Bus filter (i.e. while dispatching a message), where a
     * blocking send_with_reply_and_block() would deadlock/time out. */
    it->meta_pending = true;
    it->meta_retry_at = 0;
    if (T.observer) {
        /* We are not the watcher: never emit watcher signals, just watch
         * the item's own signals instead. */
        add_item_match_rule(service);
    } else {
        emit_item_signal("StatusNotifierItemRegistered", service);
    }
    tray_dbg("item added %s%s", service, path);
    tray_changed();
    /* Resolve now when safe (tray_init/scan paths); resolve_item() defers
     * itself when called from inside the D-Bus filter. */
    resolve_item(it);
}

static void remove_item_at(int idx) {
    if (idx < 0 || idx >= T.count) return;
    tray_dbg("item removed %s%s", T.items[idx].service, T.items[idx].path);
    item_free(&T.items[idx]);
    if (idx < T.count - 1)
        memmove(&T.items[idx], &T.items[idx + 1],
                sizeof(T.items[0]) * (size_t)(T.count - idx - 1));
    T.count--;
    tray_changed();
}

static void reply_empty(DBusMessage *msg) {
    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (reply) {
        dbus_connection_send(T.conn, reply, NULL);
        dbus_message_unref(reply);
    }
}

static DBusHandlerResult tray_filter_inner(DBusConnection *conn, DBusMessage *msg,
                                           void *ud) {
    (void)conn;
    (void)ud;

    /* Signals from items: NewIcon / NewTitle / NewStatus / NewToolTip /
     * StatusNotifierItem unregister */
    if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_SIGNAL) {
        const char *member = dbus_message_get_member(msg);
        const char *sender = dbus_message_get_sender(msg);
        if (member && sender && (!strcmp(member, "NewIcon") ||
                                 !strcmp(member, "NewTitle") ||
                                 !strcmp(member, "NewStatus") ||
                                 !strcmp(member, "NewToolTip"))) {
            for (int i = 0; i < T.count; i++) {
                if (!strcmp(T.items[i].service, sender)) {
                    if (!strcmp(member, "NewIcon")) {
                        T.items[i].icon_name[0] = '\0';
                        item_invalidate_icon(&T.items[i]);
                        item_free_pixbuf(&T.items[i]);
                    }
                    T.items[i].meta_pending = true;
                    T.items[i].meta_retry_at = 0;
                    tray_changed();
                }
            }
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        /* Observer mode: the real watcher announces item registration.
         * dbus_message_get_sender() returns the *unique* name (:1.x), so the
         * watcher is recognised by interface + path (the match rule already
         * limits delivery to the well-known watcher). */
        if (T.observer && member &&
            !strcmp(dbus_message_get_interface(msg), "org.kde.StatusNotifierWatcher") &&
            !strcmp(dbus_message_get_path(msg), "/StatusNotifierWatcher")) {
            if (!strcmp(member, "StatusNotifierItemRegistered")) {
                const char *arg = NULL;
                dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &arg,
                                      DBUS_TYPE_INVALID);
                if (arg && arg[0] && arg[0] != '/') {
                    add_item(arg, "/StatusNotifierItem");
                    tray_changed();
                }
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            if (!strcmp(member, "StatusNotifierItemUnregistered")) {
                const char *arg = NULL;
                dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &arg,
                                      DBUS_TYPE_INVALID);
                if (arg && arg[0]) {
                    for (int i = 0; i < T.count; i++) {
                        if (!strcmp(T.items[i].service, arg)) {
                            remove_item_at(i);
                            break;
                        }
                    }
                }
                return DBUS_HANDLER_RESULT_HANDLED;
            }
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.kde.StatusNotifierWatcher",
                                    "RegisterStatusNotifierItem")) {
        const char *arg = NULL;
        dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &arg,
                              DBUS_TYPE_INVALID);
        const char *sender = dbus_message_get_sender(msg);
        char service[160];
        const char *path = "/StatusNotifierItem";
        if (arg && arg[0] == '/') {
            snprintf(service, sizeof(service), "%s", sender ? sender : "");
            path = arg;
        } else if (arg && arg[0]) {
            snprintf(service, sizeof(service), "%s", arg);
        } else {
            snprintf(service, sizeof(service), "%s", sender ? sender : "");
        }
        add_item(service, path);
        reply_empty(msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.kde.StatusNotifierWatcher",
                                    "RegisterStatusNotifierHost")) {
        reply_empty(msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.DBus.Properties",
                                    "Get")) {
        const char *iface = NULL, *prop = NULL;
        dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface,
                              DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID);
        DBusMessage *reply = dbus_message_new_method_return(msg);
        DBusMessageIter it, var, arr;
        dbus_message_iter_init_append(reply, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &var);
        if (prop && !strcmp(prop, "RegisteredStatusNotifierItems")) {
            dbus_message_iter_abandon_container(&it, &var);
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "as", &var);
            dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "s", &arr);
            for (int i = 0; i < T.count; i++) {
                const char *s = T.items[i].service;
                dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &s);
            }
            dbus_message_iter_close_container(&var, &arr);
        } else if (prop && !strcmp(prop, "IsStatusNotifierHostRegistered")) {
            dbus_message_iter_abandon_container(&it, &var);
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &var);
            dbus_bool_t v = 1;
            dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &v);
        } else if (prop && !strcmp(prop, "ProtocolVersion")) {
            dbus_message_iter_abandon_container(&it, &var);
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "i", &var);
            dbus_int32_t v = 0;
            dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &v);
        } else {
            const char *empty = "";
            dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &empty);
        }
        dbus_message_iter_close_container(&it, &var);
        dbus_connection_send(T.conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

/* Wrapper that tracks whether we are inside a D-Bus filter callback, so
 * resolve_item() can defer blocking metadata fetches instead of deadlocking. */
static DBusHandlerResult tray_filter(DBusConnection *conn, DBusMessage *msg,
                                     void *ud) {
    T.in_filter = true;
    DBusHandlerResult r = tray_filter_inner(conn, msg, ud);
    T.in_filter = false;
    return r;
}

/* List the service names the session bus currently exposes that look like
 * StatusNotifierItem registrations. Returns a malloc'd array of names
 * (*out, caller frees each and the array) and sets *out_n. */
static char **list_sni_services(int *out_n) {
    *out_n = 0;
    if (!T.conn) return NULL;
    DBusMessage *msg = dbus_message_new_method_call(
            "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "ListNames");
    if (!msg) return NULL;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_ENUM_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) { dbus_error_free(&err); return NULL; }

    char **names = NULL;
    int n = 0, cap = 0;
    DBusMessageIter it, arr;
    if (dbus_message_iter_init(reply, &it)) {
        /* ListNames returns "as"; some proxies wrap it in a variant. */
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
            DBusMessageIter var;
            dbus_message_iter_recurse(&it, &var);
            it = var;
        }
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&it, &arr);
            while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING) {
                const char *name = NULL;
                dbus_message_iter_get_basic(&arr, &name);
                dbus_message_iter_next(&arr);
                if (!name) continue;
                if (strncmp(name, "org.kde.StatusNotifierItem-",
                            sizeof("org.kde.StatusNotifierItem-") - 1) != 0)
                    continue;
                if (n == cap) {
                    cap = cap ? cap * 2 : 8;
                    char **tmp = realloc(names, (size_t)cap * sizeof(char *));
                    if (!tmp) break;
                    names = tmp;
                }
                names[n] = strdup(name);
                if (!names[n]) break;
                n++;
            }
        }
    }
    dbus_message_unref(reply);
    *out_n = n;
    return names;
}

/* Find the first org.kde.StatusNotifierItem-* service name that we do not
 * already track. Returns a malloc'd name or NULL. Used to map a registered
 * object path back to the bus name that owns it. */
static char *find_untracked_sni_service(void) {
    int n = 0;
    char **names = list_sni_services(&n);
    char *found = NULL;
    for (int i = 0; i < n; i++) {
        if (find_item_by_service(names[i]) < 0) {
            found = strdup(names[i]);
            break;
        }
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    return found;
}

/* Fetch metadata for items whose first fetch timed out. Bounded: retries are
 * spaced TRAY_META_RETRY_MS apart, so a dead service is never polled in a
 * tight loop. After TRAY_MAX_RESOLVE_ATTEMPTS failed rounds the item is
 * dropped so no phantom "?" box lingers. */
static void retry_pending_meta(void) {
    long long now = now_ms();
    for (int i = 0; i < T.count; ) {
        TrayItem *it = &T.items[i];
        if (now < it->meta_retry_at) { i++; continue; }
        if (it->resolved) {
            /* Resolved but metadata invalidated (e.g. NewIcon): re-fetch.
             * On failure back off so a dead service is not polled in a
             * tight loop on every dispatch. */
            if (it->meta_pending) {
                if (fetch_item_meta(it)) {
                    it->meta_pending = false;
                    it->meta_retry_at = 0;
                } else {
                    it->meta_retry_at = now + TRAY_META_RETRY_MS;
                }
            }
            i++;
            continue;
        }
        if (it->resolve_attempts >= TRAY_MAX_RESOLVE_ATTEMPTS) {
            remove_item_at(i);
            continue; /* index shifted; do not advance */
        }
        resolve_item(it);
        i++;
    }
}

static void observer_init(void) {
    T.observer = true;

    DBusError derr;
    dbus_error_init(&derr);
    dbus_bus_add_match(T.conn,
        "type='signal',sender='org.kde.StatusNotifierWatcher',"
        "interface='org.kde.StatusNotifierWatcher',"
        "path='/StatusNotifierWatcher'", &derr);
    dbus_connection_flush(T.conn);
    dbus_error_free(&derr);

    const char *iface = "org.kde.StatusNotifierWatcher";
    const char *prop = "RegisteredStatusNotifierItems";
    DBusMessage *msg = dbus_message_new_method_call(
            "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
            "org.freedesktop.DBus.Properties", "Get");
    if (!msg) {
        tray_dbg("observer: watcher did not answer; scanning bus\n");
        return;
    }
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface,
                             DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_ENUM_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) {
        dbus_error_free(&err);
        tray_dbg("observer: watcher did not answer; scanning bus\n");
        return;
    }

    DBusMessageIter it, var, arr;
    if (dbus_message_iter_init(reply, &it) &&
        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &var);
        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&var, &arr);
            while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING) {
                const char *entry = NULL;
                dbus_message_iter_get_basic(&arr, &entry);
                dbus_message_iter_next(&arr);
                if (!entry) continue;
                if (entry[0] == '/') {
                    /* Path-form registration: the SNI object lives on the
                     * caller's unique bus name at a custom path. Map it back
                     * to a StatusNotifierItem-* service name via ListNames. */
                    char *svc = find_untracked_sni_service();
                    if (svc) {
                        add_item(svc, entry);
                        free(svc);
                    } else {
                        tray_dbg("observer: no service for path item %s\n",
                                 entry);
                    }
                    continue;
                }
                add_item(entry, "/StatusNotifierItem");
            }
        }
    }
    dbus_message_unref(reply);
}

/* Scan the session bus for org.kde.StatusNotifierItem-* service names and
 * add any we do not track yet. This catches items that were already running
 * before the panel started (host and observer mode alike) and late starters
 * whose watcher signal never reaches us. Deduplicates by service name. Also
 * retries resolution for already-tracked-but-unresolved items (backoff
 * honored). */
static void scan_bus_items(void) {
    if (!T.conn) return;
    int n = 0;
    char **names = list_sni_services(&n);
    for (int i = 0; i < n; i++) {
        if (find_item_by_service(names[i]) >= 0) continue;
        add_item(names[i], "/StatusNotifierItem");
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);

    /* Retry unresolved items on every scan, honoring the retry backoff. */
    retry_pending_meta();
}

int tray_init(char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    DBusError derr;
    dbus_error_init(&derr);
    T.conn = dbus_bus_get_private(DBUS_BUS_SESSION, &derr);
    if (!T.conn) {
        if (err && errlen) snprintf(err, errlen, "no session bus");
        dbus_error_free(&derr);
        return -1;
    }
    dbus_connection_set_exit_on_disconnect(T.conn, false);

    int rc = dbus_bus_request_name(T.conn, "org.kde.StatusNotifierWatcher",
                                   0, &derr);
    if (dbus_error_is_set(&derr)) {
        dbus_error_free(&derr);
        if (err && errlen)
            snprintf(err, errlen, "cannot request StatusNotifierWatcher name");
        dbus_connection_close(T.conn);
        dbus_connection_unref(T.conn);
        T.conn = NULL;
        return -1;
    }

    if (rc == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        /* Host mode: we own the watcher name, exactly as before. */
        static DBusObjectPathVTable vtable = { NULL, tray_filter, NULL, NULL, NULL, NULL };
        dbus_connection_register_object_path(T.conn, "/StatusNotifierWatcher",
                                             &vtable, NULL);

        dbus_bus_add_match(T.conn,
            "type='signal',interface='org.kde.StatusNotifierItem'", &derr);
        dbus_bus_add_match(T.conn,
            "type='signal',interface='org.kde.StatusNotifierWatcher'", &derr);
        dbus_connection_flush(T.conn);
        dbus_error_free(&derr);
    } else if (rc == DBUS_REQUEST_NAME_REPLY_IN_QUEUE ||
               rc == DBUS_REQUEST_NAME_REPLY_EXISTS) {
        /* Observer mode: another process owns the watcher name. Do not emit
         * watcher signals; just observe the existing watcher. */
        observer_init();
    } else {
        if (err && errlen)
            snprintf(err, errlen, "another StatusNotifierWatcher is running");
        dbus_connection_close(T.conn);
        dbus_connection_unref(T.conn);
        T.conn = NULL;
        return -1;
    }

    /* Connection-wide filter: signals are dispatched by path, and in
     * observer mode we own no object path at all. The filter receives every
     * incoming message and ignores what it does not care about. */
    dbus_connection_add_filter(T.conn, tray_filter, NULL, NULL);

    /* Items that were already running before we started never send a
     * RegisterStatusNotifierItem call, so enumerate the bus once now. */
    scan_bus_items();
    T.next_scan_at = now_ms() + TRAY_SCAN_INTERVAL_MS;

    T.active = true;
    int fd = -1;
    dbus_connection_get_unix_fd(T.conn, &fd);
    return fd;
}

void tray_shutdown(void) {
    /* icon surfaces are owned by the icon theme cache; nothing to destroy */
    for (int i = 0; i < T.count; i++)
        item_free(&T.items[i]);
    T.count = 0;
    if (T.conn) {
        dbus_connection_remove_filter(T.conn, tray_filter, NULL);
        if (!T.observer) {
            dbus_connection_unregister_object_path(T.conn, "/StatusNotifierWatcher");
            dbus_bus_release_name(T.conn, "org.kde.StatusNotifierWatcher", NULL);
        }
        dbus_connection_close(T.conn);
        dbus_connection_unref(T.conn);
        T.conn = NULL;
    }
    T.active = false;
    T.observer = false;
}

bool tray_active(void) { return T.active; }

int tray_fd(void) {
    int fd = -1;
    if (T.conn) dbus_connection_get_unix_fd(T.conn, &fd);
    return fd;
}

void tray_dispatch(void) {
    if (!T.conn) return;
    dbus_connection_read_write_dispatch(T.conn, 0);
    dbus_connection_flush(T.conn);

    long long now = now_ms();
    if (now >= T.next_scan_at) {
        T.next_scan_at = now + TRAY_SCAN_INTERVAL_MS;
        scan_bus_items();
    }
    retry_pending_meta();
}

void tray_set_callback(void (*cb)(void *ud), void *ud) {
    T.cb = cb;
    T.cb_ud = ud;
}

/* Resolved-item indexing: the public API only ever sees items whose object
 * path and metadata are confirmed, so unresolved "?" phantoms never draw. */
int tray_item_count(void) { return resolved_count(); }

const char *tray_item_title(int idx) {
    int i = resolved_index(idx);
    if (i < 0) return "";
    const char *t = T.items[i].title;
    return t[0] ? t : T.items[i].icon_name;
}

cairo_surface_t *tray_item_icon(int idx, int size) {
    int i = resolved_index(idx);
    if (i < 0) return NULL;
    TrayItem *it = &T.items[i];
    if (it->icon && it->icon_size == size) return it->icon;
    item_invalidate_icon(it);
    if (it->icon_name[0]) {
        it->icon = icon_lookup(it->icon_name, size);
        /* Themed lookup failed: try <IconThemePath>/<IconName>.{png,svg}. */
        if (!it->icon && it->icon_theme_path[0]) {
            char path[512];
            const char *exts[] = { "png", "svg" };
            for (int e = 0; e < 2 && !it->icon; e++) {
                snprintf(path, sizeof(path), "%s/%s.%s",
                         it->icon_theme_path, it->icon_name, exts[e]);
                if (access(path, R_OK) == 0)
                    it->icon = render_image_load(path, size, size,
                                                 RENDER_MODE_FIT);
            }
        }
    }
    if (!it->icon && it->pixbuf) {
        it->icon = decode_icon_pixmap(it);
        it->icon_owned = it->icon != NULL;
    }
    it->icon_size = size;
    return it->icon;
}

static void item_call(int idx, const char *method) {
    if (idx < 0 || idx >= T.count || !T.conn) return;
    TrayItem *it = &T.items[idx];
    /* If the item is not resolved yet, try once (bounded) to find its path
     * before activating, so a click on a freshly-registered item works. */
    if (!it->resolved) resolve_item(it);
    tray_dbg("activate %s%s (%s)", it->service, it->path, method);
    DBusMessage *msg = dbus_message_new_method_call(it->service, it->path,
            "org.kde.StatusNotifierItem", method);
    if (!msg) return;
    dbus_int32_t x = 0, y = 0;
    dbus_message_append_args(msg, DBUS_TYPE_INT32, &x, DBUS_TYPE_INT32, &y,
                             DBUS_TYPE_INVALID);
    dbus_connection_send(T.conn, msg, NULL);
    dbus_connection_flush(T.conn);
    dbus_message_unref(msg);
}

void tray_item_activate(int idx) {
    int i = resolved_index(idx);
    if (i < 0) return;
    item_call(i, "Activate");
}

void tray_item_menu(int idx) {
    int i = resolved_index(idx);
    if (i < 0) return;
    item_call(i, "ContextMenu");
}