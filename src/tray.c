/* tray.c — org.kde.StatusNotifierWatcher implementation. */

#include "tray.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dbus/dbus.h>

#include "icon.h"
#include "render.h"

#define MAX_ITEMS 32

/* Upper bounds for blocking D-Bus calls so a dead peer can never stall the
 * UI loop for long. Property/metadata reads are tiny; the one-time watcher
 * enumeration gets a slightly larger budget. */
#define TRAY_PROP_TIMEOUT_MS 300
#define TRAY_ENUM_TIMEOUT_MS 800

/* Lazy ListNames rescan cadence and metadata retry spacing. */
#define TRAY_SCAN_INTERVAL_MS 5000
#define TRAY_META_RETRY_MS 3000

typedef struct {
    char service[160];
    char path[160];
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
    bool meta_pending;     /* metadata fetch timed out; retry later */
    long long meta_retry_at; /* monotonic ms deadline for the retry */
} TrayItem;

static struct {
    DBusConnection *conn;
    bool active;
    bool observer; /* true when another process owns the watcher name */
    TrayItem items[MAX_ITEMS];
    int count;
    void (*cb)(void *ud);
    void *cb_ud;
    long long next_scan_at; /* monotonic ms deadline for ListNames scan */
} T;

static long long now_ms(void) {
    return render_now_ms();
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

static char *get_string_prop(const char *service, const char *iface,
                             const char *prop) {
    if (!T.conn) return NULL;
    DBusMessage *msg = dbus_message_new_method_call(service, "/StatusNotifierItem",
            "org.freedesktop.DBus.Properties", "Get");
    if (!msg) return NULL;
    const char *iface_arg = iface;
    const char *prop_arg = prop;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface_arg,
                             DBUS_TYPE_STRING, &prop_arg, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_PROP_TIMEOUT_MS, &err);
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

/* Fetch the IconPixmap property (variant of array of (iiay): width, height,
 * ARGB big-endian bytes). Returns a malloc'd copy of the first pixmap's
 * pixel data, or NULL. */
static unsigned char *get_icon_pixmap(const char *service, size_t *out_len,
                                      int *out_w, int *out_h) {
    if (!T.conn || !out_len || !out_w || !out_h) return NULL;
    *out_len = 0;
    *out_w = 0;
    *out_h = 0;
    DBusMessage *msg = dbus_message_new_method_call(service,
            "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "Get");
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

/* Fetch Id/Title/IconName/IconPixmap for one item. The Id probe doubles as a
 * liveness/timeout check: if it fails the item is marked meta-pending and
 * retried later from tray_dispatch instead of blocking again immediately. */
static void fetch_item_meta(TrayItem *it) {
    char *id = get_string_prop(it->service, "org.kde.StatusNotifierItem", "Id");
    if (!id) {
        it->meta_pending = true;
        it->meta_retry_at = now_ms() + TRAY_META_RETRY_MS;
        return;
    }
    free(id); /* only used as a liveness probe; not stored */

    char *title = get_string_prop(it->service, "org.kde.StatusNotifierItem",
                                  "Title");
    if (title) {
        snprintf(it->title, sizeof(it->title), "%s", title);
        free(title);
    }
    char *name = get_string_prop(it->service, "org.kde.StatusNotifierItem",
                                 "IconName");
    if (name) {
        snprintf(it->icon_name, sizeof(it->icon_name), "%s", name);
        free(name);
    }
    /* IconThemePath is a string array; icon_lookup() cannot be extended from
     * this file, so per the fallback we rely on IconPixmap below instead. */
    size_t plen = 0;
    int pw = 0, ph = 0;
    unsigned char *pix = get_icon_pixmap(it->service, &plen, &pw, &ph);
    if (pix) {
        item_free_pixbuf(it);
        it->pixbuf = pix;
        it->pixbuf_len = plen;
        it->pixbuf_w = pw;
        it->pixbuf_h = ph;
        item_invalidate_icon(it);
    }
    it->meta_pending = false;
    it->meta_retry_at = 0;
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
    snprintf(it->service, sizeof(it->service), "%s", service);
    snprintf(it->path, sizeof(it->path), "%s", path);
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
    tray_changed();
}

static void remove_item_at(int idx) {
    if (idx < 0 || idx >= T.count) return;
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

static DBusHandlerResult tray_filter(DBusConnection *conn, DBusMessage *msg,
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

/* Observer mode: query the existing watcher for its registered items once,
 * with a short timeout so an unresponsive owner cannot hang startup. */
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
        fprintf(stderr, "tray: observer: watcher did not answer; scanning bus\n");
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
        fprintf(stderr, "tray: observer: watcher did not answer; scanning bus\n");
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
                    fprintf(stderr, "tray: observer: skipping path item %s\n",
                            entry);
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
 * whose watcher signal never reaches us. Deduplicates by service name. */
static void scan_bus_items(void) {
    if (!T.conn) return;
    DBusMessage *msg = dbus_message_new_method_call(
            "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "ListNames");
    if (!msg) return;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_ENUM_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) { dbus_error_free(&err); return; }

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
                if (find_item_by_service(name) >= 0) continue;
                add_item(name, "/StatusNotifierItem");
            }
        }
    }
    dbus_message_unref(reply);
}

/* Fetch metadata for items whose first fetch timed out. Bounded: retries are
 * spaced TRAY_META_RETRY_MS apart, so a dead service is never polled in a
 * tight loop. */
static void retry_pending_meta(void) {
    long long now = now_ms();
    for (int i = 0; i < T.count; i++) {
        TrayItem *it = &T.items[i];
        if (!it->meta_pending || now < it->meta_retry_at) continue;
        it->meta_retry_at = 0;
        fetch_item_meta(it);
    }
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

int tray_item_count(void) { return T.count; }

const char *tray_item_title(int idx) {
    if (idx < 0 || idx >= T.count) return "";
    const char *t = T.items[idx].title;
    return t[0] ? t : T.items[idx].icon_name;
}

cairo_surface_t *tray_item_icon(int idx, int size) {
    if (idx < 0 || idx >= T.count) return NULL;
    TrayItem *it = &T.items[idx];
    if (it->icon && it->icon_size == size) return it->icon;
    item_invalidate_icon(it);
    if (it->icon_name[0])
        it->icon = icon_lookup(it->icon_name, size);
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

void tray_item_activate(int idx) { item_call(idx, "Activate"); }
void tray_item_menu(int idx) { item_call(idx, "ContextMenu"); }