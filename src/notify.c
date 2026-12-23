/* notify.c — org.freedesktop.Notifications server with history. */

#include "notify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dbus/dbus.h>

#include "icon.h"
#include "render.h"
#include "version.h"

#define MAX_HISTORY 128
#define MAX_DROPDOWN_ITEMS 32

struct Notify {
    NotificationCfg cfg;
    Notify *self;
    DBusConnection *conn;
    char bus_name[128];
    bool owns_name;

    Notification items[MAX_HISTORY];
    int count;
    int next_id;

    cairo_surface_t *icon_cache[MAX_HISTORY];
    int icon_cache_id[MAX_HISTORY];

    void (*cb)(void *ud);
    void *cb_ud;
};

/* Strip Pango/HTML-like markup from a notification body (the spec's
 * body-markup capability) and decode the common entities, so the plain-text
 * drop-down/toast renderer never shows tags literally or mis-parses '&'. */
static void strip_markup(const char *in, char *out, size_t outlen) {
    if (!out || outlen == 0) return;
    out[0] = '\0';
    if (!in) return;
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < outlen; ) {
        if (in[i] == '<') {
            const char *end = strchr(in + i + 1, '>');
            if (end) { i = (size_t)(end - in) + 1; continue; }
        }
        if (in[i] == '&') {
            static const struct { const char *ent; char ch; } ents[] = {
                { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' },
                { "&quot;", '"' }, { "&apos;", '\'' }, { "&#39;", '\'' },
            };
            bool matched = false;
            for (size_t k = 0; k < sizeof(ents) / sizeof(ents[0]); k++) {
                size_t n = strlen(ents[k].ent);
                if (strncmp(in + i, ents[k].ent, n) == 0) {
                    out[o++] = ents[k].ch;
                    i += n;
                    matched = true;
                    break;
                }
            }
            if (matched) continue;
        }
        out[o++] = in[i++];
    }
    out[o] = '\0';
}

static int history_limit(const Notify *n) {
    int cap = n ? n->cfg.history : 0;
    if (cap < 1) cap = 1;
    if (cap > MAX_HISTORY) cap = MAX_HISTORY;
    return cap;
}

static int dropdown_limit(const Notify *n) {
    int cap = n ? n->cfg.max_items : 0;
    if (cap < 1) cap = 1;
    if (cap > MAX_DROPDOWN_ITEMS) cap = MAX_DROPDOWN_ITEMS;
    return cap;
}

static Notify *g_notify;

void notify_set_global(Notify *n) { g_notify = n; }
Notify *notify_global(void) { return g_notify; }

static void notify_changed(Notify *n) {
    if (n->cb) n->cb(n->cb_ud);
}

static int find_id(Notify *n, int id) {
    for (int i = 0; i < n->count; i++)
        if (n->items[i].id == id) return i;
    return -1;
}

static void free_icon_data(Notification *nt) {
    free(nt->icon_data);
    nt->icon_data = NULL;
    nt->icon_w = nt->icon_h = 0;
}

static void remove_at(Notify *n, int idx) {
    free_icon_data(&n->items[idx]);
    if (n->icon_cache[idx]) {
        cairo_surface_destroy(n->icon_cache[idx]);
        n->icon_cache[idx] = NULL;
        n->icon_cache_id[idx] = 0;
    }
    if (idx < n->count - 1) {
        size_t tail = (size_t)(n->count - idx - 1);
        memmove(&n->items[idx], &n->items[idx + 1], sizeof(n->items[0]) * tail);
        memmove(&n->icon_cache[idx], &n->icon_cache[idx + 1],
                sizeof(n->icon_cache[0]) * tail);
        memmove(&n->icon_cache_id[idx], &n->icon_cache_id[idx + 1],
                sizeof(n->icon_cache_id[0]) * tail);
    }
    n->count--;
    n->icon_cache[n->count] = NULL;
    n->icon_cache_id[n->count] = 0;
}

static void emit_closed(Notify *n, int id, uint32_t reason) {
    if (!n->conn) return;
    DBusMessage *sig = dbus_message_new_signal("/org/freedesktop/Notifications",
            "org.freedesktop.Notifications", "NotificationClosed");
    if (!sig) return;
    dbus_uint32_t uid = (dbus_uint32_t)id;
    dbus_uint32_t ureason = (dbus_uint32_t)reason;
    dbus_message_append_args(sig, DBUS_TYPE_UINT32, &uid,
                             DBUS_TYPE_UINT32, &ureason, DBUS_TYPE_INVALID);
    dbus_connection_send(n->conn, sig, NULL);
    dbus_message_unref(sig);
}

static cairo_surface_t *convert_icon_data(Notify *n, const Notification *nt) {
    (void)n;
    if (!nt->icon_data || nt->icon_w <= 0 || nt->icon_h <= 0) return NULL;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
            nt->icon_w, nt->icon_h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        return NULL;
    }
    unsigned char *dst = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);
    const unsigned char *src = nt->icon_data;
    for (int y = 0; y < nt->icon_h; y++) {
        uint32_t *row = (uint32_t *)(dst + (size_t)y * stride);
        const unsigned char *srow = src + (size_t)y * nt->icon_w * 4;
        for (int x = 0; x < nt->icon_w; x++) {
            /* Normalized RGBA bytes -> premultiplied Cairo ARGB32 */
            unsigned r = srow[x * 4 + 0];
            unsigned g = srow[x * 4 + 1];
            unsigned b = srow[x * 4 + 2];
            unsigned a = srow[x * 4 + 3];
            if (a != 255) {
                r = (r * a + 127) / 255;
                g = (g * a + 127) / 255;
                b = (b * a + 127) / 255;
            }
            row[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(s);
    return s;
}

cairo_surface_t *notify_notification_icon(Notify *n, const Notification *nt) {
    if (nt->icon_data) {
        for (int i = 0; i < n->count; i++) {
            if (n->items[i].id == nt->id && n->icon_cache[i]) {
                if (n->icon_cache_id[i] == nt->id) return n->icon_cache[i];
            }
        }
        cairo_surface_t *s = convert_icon_data(n, nt);
        if (s) {
            for (int i = 0; i < n->count; i++) {
                if (n->items[i].id == nt->id) {
                    if (n->icon_cache[i]) cairo_surface_destroy(n->icon_cache[i]);
                    n->icon_cache[i] = s;
                    n->icon_cache_id[i] = nt->id;
                    break;
                }
            }
        }
        return s;
    }
    if (nt->icon[0])
        return icon_lookup(nt->icon, 24);
    return NULL;
}

static bool parse_hints(Notify *n, DBusMessageIter *iter, Notification *nt) {
    (void)n;
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_ARRAY) return false;
    DBusMessageIter arr;
    dbus_message_iter_recurse(iter, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry, var;
        dbus_message_iter_recurse(&arr, &entry);
        const char *key = NULL;
        if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&entry, &key);
        if (!key) { dbus_message_iter_next(&arr); continue; }
        dbus_message_iter_next(&entry);
        if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) {
            dbus_message_iter_next(&arr);
            continue;
        }
        dbus_message_iter_recurse(&entry, &var);
        int type = dbus_message_iter_get_arg_type(&var);
        if (!strcmp(key, "urgency") && type == DBUS_TYPE_BYTE) {
            unsigned char u = 1;
            dbus_message_iter_get_basic(&var, &u);
            nt->urgency = u;
        } else if ((!strcmp(key, "image-path") || !strcmp(key, "image_path")) &&
                   type == DBUS_TYPE_STRING) {
            const char *p = NULL;
            dbus_message_iter_get_basic(&var, &p);
            if (p) snprintf(nt->icon, sizeof(nt->icon), "%s", p);
        } else if ((!strcmp(key, "image-data") || !strcmp(key, "icon_data")) &&
                   type == DBUS_TYPE_STRUCT) {
            DBusMessageIter st;
            dbus_message_iter_recurse(&var, &st);
            dbus_int32_t w = 0, h = 0, stride = 0;
            dbus_bool_t has_alpha = 0;
            dbus_int32_t bits = 0, channels = 0;
            int idx = 0;
            while (dbus_message_iter_get_arg_type(&st) != DBUS_TYPE_INVALID) {
                int t = dbus_message_iter_get_arg_type(&st);
                if (idx == 0 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &w);
                else if (idx == 1 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &h);
                else if (idx == 2 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &stride);
                else if (idx == 3 && t == DBUS_TYPE_BOOLEAN) dbus_message_iter_get_basic(&st, &has_alpha);
                else if (idx == 4 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &bits);
                else if (idx == 5 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &channels);
                else if (idx == 6 && t == DBUS_TYPE_ARRAY &&
                         dbus_message_iter_get_element_type(&st) == DBUS_TYPE_BYTE) {
                    DBusMessageIter bytes;
                    dbus_message_iter_recurse(&st, &bytes);
                    int len = 0;
                    const unsigned char *data = NULL;
                    dbus_message_iter_get_fixed_array(&bytes, &data, &len);
                    int ch = (channels == 3 || channels == 4) ? channels : (has_alpha ? 4 : 3);
                    if (w > 0 && h > 0 && w <= 4096 && h <= 4096 &&
                        (bits == 0 || bits == 8) && data && len > 0) {
                        int min_row = w * ch;
                        int rs = (stride >= min_row) ? stride : min_row;
                        size_t need = (size_t)(h - 1) * (size_t)rs + (size_t)min_row;
                        if ((size_t)len >= need) {
                            free_icon_data(nt);
                            nt->icon_data = malloc((size_t)w * (size_t)h * 4);
                            if (nt->icon_data) {
                                for (int y = 0; y < h; y++) {
                                    const unsigned char *sr = data + (size_t)y * (size_t)rs;
                                    unsigned char *dr = nt->icon_data + (size_t)y * (size_t)w * 4;
                                    for (int x = 0; x < w; x++) {
                                        dr[x * 4 + 0] = sr[x * ch + 0];
                                        dr[x * 4 + 1] = sr[x * ch + 1];
                                        dr[x * 4 + 2] = sr[x * ch + 2];
                                        dr[x * 4 + 3] = (ch == 4 && has_alpha) ? sr[x * ch + 3] : 255;
                                    }
                                }
                                nt->icon_w = w;
                                nt->icon_h = h;
                            }
                        }
                    }
                }
                idx++;
                dbus_message_iter_next(&st);
            }
        }
        dbus_message_iter_next(&arr);
    }
    return true;
}

static DBusHandlerResult handle_notify(Notify *n, DBusMessage *msg) {
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications",
                                    "Notify")) {
        DBusMessageIter it;
        if (!dbus_message_iter_init(msg, &it)) return DBUS_HANDLER_RESULT_HANDLED;
        const char *app = "", *icon = "", *summary = "", *body = "";
        dbus_uint32_t replaces = 0;
        dbus_int32_t expire = -1;
        DBusMessageIter actions, hints;

        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&it, &app);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32)
            dbus_message_iter_get_basic(&it, &replaces);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&it, &icon);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&it, &summary);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&it, &body);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&it, &actions);
        }
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&it, &hints);
        }
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_INT32)
            dbus_message_iter_get_basic(&it, &expire);

        Notification nt;
        memset(&nt, 0, sizeof(nt));
        snprintf(nt.app_name, sizeof(nt.app_name), "%s", app);
        snprintf(nt.icon, sizeof(nt.icon), "%s", icon);
        snprintf(nt.summary, sizeof(nt.summary), "%s", summary);
        strip_markup(body, nt.body, sizeof(nt.body));
        nt.urgency = 1;
        nt.time_ms = render_now_ms();

        DBusMessageIter hit;
        dbus_message_iter_init(msg, &hit);
        int argi = 0;
        while (dbus_message_iter_get_arg_type(&hit) != DBUS_TYPE_INVALID) {
            if (argi == 6 && dbus_message_iter_get_arg_type(&hit) == DBUS_TYPE_ARRAY)
                parse_hints(n, &hit, &nt);
            argi++;
            dbus_message_iter_next(&hit);
        }

        int idx = -1;
        bool replaced = false;
        if (replaces) {
            idx = find_id(n, (int)replaces);
            if (idx >= 0) {
                free_icon_data(&n->items[idx]);
                if (n->icon_cache[idx]) {
                    cairo_surface_destroy(n->icon_cache[idx]);
                    n->icon_cache[idx] = NULL;
                    n->icon_cache_id[idx] = 0;
                }
                replaced = true;
            }
        }
        if (idx < 0) {
            if (n->count >= history_limit(n)) {
                remove_at(n, 0);
                idx = n->count;
            } else {
                idx = n->count++;
            }
        }
        nt.id = replaced ? (int)replaces : n->next_id++;
        if (expire < 0) expire = 5000;
        nt.expire_at = expire ? nt.time_ms + expire : 0;
        nt.popup = true;
        nt.popup_until = expire ? nt.time_ms + expire : 0;
        n->items[idx] = nt;

        dbus_uint32_t id = (dbus_uint32_t)nt.id;
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            dbus_message_append_args(reply, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
            dbus_connection_send(n->conn, reply, NULL);
            dbus_message_unref(reply);
        }
        notify_changed(n);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications",
                                    "CloseNotification")) {
        dbus_uint32_t id = 0;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_UINT32, &id,
                                  DBUS_TYPE_INVALID)) {
            int idx = find_id(n, (int)id);
            if (idx >= 0) {
                remove_at(n, idx);
                emit_closed(n, (int)id, 2);
                notify_changed(n);
            }
        }
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            dbus_connection_send(n->conn, reply, NULL);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications",
                                    "GetCapabilities")) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            DBusMessageIter it, arr;
            dbus_message_iter_init_append(reply, &it);
            dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);
            const char *caps[] = {"body", "body-markup", "icon-static", "persistence"};
            for (int i = 0; i < 4; i++)
                dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &caps[i]);
            dbus_message_iter_close_container(&it, &arr);
            dbus_connection_send(n->conn, reply, NULL);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications",
                                    "GetServerInformation")) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            const char *name = "mbar";
            const char *vendor = "mangowm";
            const char *version = MBAR_VERSION;
            const char *spec = "1.2";
            dbus_message_append_args(reply, DBUS_TYPE_STRING, &name,
                                     DBUS_TYPE_STRING, &vendor,
                                     DBUS_TYPE_STRING, &version,
                                     DBUS_TYPE_STRING, &spec, DBUS_TYPE_INVALID);
            dbus_connection_send(n->conn, reply, NULL);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static DBusHandlerResult notify_filter(DBusConnection *conn, DBusMessage *msg,
                                       void *ud) {
    (void)conn;
    Notify *n = ud;
    return handle_notify(n, msg);
}

Notify *notify_init(const NotificationCfg *cfg, char *err, size_t errlen) {
    Notify *n = calloc(1, sizeof(*n));
    if (!n) return NULL;
    n->cfg = *cfg;
    n->next_id = 1;
    n->count = 0;
    if (err && errlen) err[0] = '\0';

    if (!cfg->enabled) {
        if (err && errlen)
            snprintf(err, errlen, "notifications disabled in config");
        free(n);
        return NULL;
    }

    DBusError derr;
    dbus_error_init(&derr);
    n->conn = dbus_bus_get_private(DBUS_BUS_SESSION, &derr);
    if (!n->conn) {
        if (err && errlen) snprintf(err, errlen, "cannot connect to session bus");
        dbus_error_free(&derr);
        free(n);
        return NULL;
    }
    dbus_connection_set_exit_on_disconnect(n->conn, false);

    const char *path = "/org/freedesktop/Notifications";
    int req = dbus_bus_request_name(n->conn, "org.freedesktop.Notifications",
                                    DBUS_NAME_FLAG_DO_NOT_QUEUE, &derr);
    if (dbus_error_is_set(&derr) ||
        (req != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER &&
         req != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER)) {
        if (err && errlen)
            snprintf(err, errlen,
                     "another notification daemon owns the bus name");
        dbus_error_free(&derr);
        dbus_connection_close(n->conn);
        dbus_connection_unref(n->conn);
        n->conn = NULL;
        free(n);
        return NULL;
    }
    n->owns_name = true;

    static DBusObjectPathVTable vtable = { NULL, notify_filter, NULL, NULL, NULL, NULL };
    dbus_connection_register_object_path(n->conn, path, &vtable, n);
    return n;
}

void notify_destroy(Notify *n) {
    if (!n) return;
    for (int i = 0; i < n->count; i++) free_icon_data(&n->items[i]);
    for (int i = 0; i < MAX_HISTORY; i++)
        if (n->icon_cache[i]) cairo_surface_destroy(n->icon_cache[i]);
    if (n->conn) {
        dbus_connection_unregister_object_path(n->conn,
                "/org/freedesktop/Notifications");
        if (n->owns_name)
            dbus_bus_release_name(n->conn, "org.freedesktop.Notifications", NULL);
        dbus_connection_close(n->conn);
        dbus_connection_unref(n->conn);
    }
    free(n);
}

struct DBusConnection *notify_connection(Notify *n) {
    return n ? n->conn : NULL;
}

int notify_fd(Notify *n) {
    int fd = -1;
    if (n && n->conn) dbus_connection_get_unix_fd(n->conn, &fd);
    return fd;
}

void notify_dispatch(Notify *n) {
    if (!n || !n->conn) return;
    /* Non-blocking pump. Outgoing replies are flushed by the D-Bus writable
     * watches attached through dbus_glue; avoid dbus_connection_flush() here
     * because it blocks on a stuck peer. */
    dbus_connection_read_write_dispatch(n->conn, 0);
}

long long notify_next_deadline(Notify *n) {
    long long best = 0;
    if (!n) return 0;
    for (int i = 0; i < n->count; i++) {
        if (!n->items[i].popup) continue;
        long long e = n->items[i].popup_until;
        if (e && (!best || e < best)) best = e;
    }
    return best;
}

static int find_by_id(Notify *n, int id) {
    return find_id(n, id);
}

void notify_tick(Notify *n, long long now_ms) {
    if (!n) return;
    bool changed = false;
    /* Notifications stay in history; only the transient toast state expires. */
    for (int i = n->count - 1; i >= 0; i--) {
        if (n->items[i].popup && n->items[i].popup_until &&
                now_ms >= n->items[i].popup_until) {
            int id = n->items[i].id;
            n->items[i].popup = false;
            emit_closed(n, id, 1);
            changed = true;
        }
    }
    if (changed) notify_changed(n);
}

void notify_set_callback(Notify *n, void (*cb)(void *ud), void *ud) {
    if (!n) return;
    n->cb = cb;
    n->cb_ud = ud;
}

int notify_count(Notify *n) { return n ? n->count : 0; }

int notify_history_limit(Notify *n) { return history_limit(n); }

int notify_max_items(Notify *n) { return dropdown_limit(n); }

const Notification *notify_get(Notify *n, int idx) {
    if (!n || idx < 0 || idx >= n->count) return NULL;
    return &n->items[idx];
}

void notify_dismiss(Notify *n, int id) {
    if (!n) return;
    int idx = find_by_id(n, id);
    if (idx < 0) return;
    remove_at(n, idx);
    emit_closed(n, id, 2);
    notify_changed(n);
}

void notify_clear(Notify *n) {
    if (!n) return;
    while (n->count > 0) {
        int id = n->items[0].id;
        remove_at(n, 0);
        emit_closed(n, id, 2);
    }
    notify_changed(n);
}

int notify_unread(Notify *n) { return n ? n->count : 0; }

int notify_popup_count(Notify *n) {
    if (!n) return 0;
    int c = 0;
    for (int i = 0; i < n->count; i++)
        if (n->items[i].popup) c++;
    return c;
}

int notify_popup_list(Notify *n, const Notification **out, int max) {
    if (!n || !out || max <= 0) return 0;
    int filled = 0;
    for (int i = n->count - 1; i >= 0 && filled < max; i--) {
        if (!n->items[i].popup) continue;
        out[filled++] = &n->items[i];
    }
    return filled;
}

void notify_popup_hide(Notify *n, int id) {
    if (!n) return;
    int idx = find_by_id(n, id);
    if (idx < 0) return;
    if (!n->items[idx].popup) return;
    n->items[idx].popup = false;
    notify_changed(n);
}
