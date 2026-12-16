/* tray.c — org.kde.StatusNotifierWatcher implementation. */

#include "log.h"
#include "tray.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dbus/dbus.h>

#include "dbusmenu.h"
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
/* Liveness sweep cadence: how often every tracked service name is checked
 * for an owner, so items of exited applications disappear from the bar. */
#define TRAY_LIVENESS_INTERVAL_MS 1000
/* Upper bound for the per-name GetNameOwner probe. The probe is only a
 * hint: on timeout or error the item is kept (the resolve retry backoff
 * still drops genuinely dead services after TRAY_MAX_RESOLVE_ATTEMPTS). */
#define TRAY_LIVENESS_TIMEOUT_MS 100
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
    bool has_activate;      /* org.kde.StatusNotifierItem.Activate exists */
    bool has_context_menu;  /* org.kde.StatusNotifierItem.ContextMenu exists */
    bool has_dbusmenu;      /* Menu property -> com.canonical.dbusmenu works */
    char menu_path[200];    /* dbusmenu object path from the Menu property */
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
    long long next_liveness_at; /* monotonic ms deadline for liveness sweep */
    bool want_host;      /* watcher name became free: try to claim it */
    bool want_observer;  /* someone else took the watcher name: observe it */
    int icon_want;       /* preferred tray icon size (0 -> 16 px default) */
} T;

/* Preferred tray icon size used when selecting among IconPixmap variants. */
static int tray_icon_want(void) {
    return T.icon_want > 0 ? T.icon_want : 16;
}

void tray_set_icon_size(int size) { T.icon_want = size; }

static long long now_ms(void) {
    return render_now_ms();
}

/* Debug logging: only when MBAR_DEBUG is set in the environment. */
static void tray_dbg(const char *fmt, ...) {
    if (!getenv("MBAR_DEBUG")) return;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    log_warn("[tray] %s", msg);
}

static void scan_bus_items(void);
static void observer_init(void);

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
                             int timeout_ms);

/* Introspect the item object once: returns malloc'd XML or NULL. */
static char *introspect_xml(const char *service, const char *path) {
    if (!T.conn) return NULL;
    DBusMessage *msg = dbus_message_new_method_call(service, path,
            "org.freedesktop.DBus.Introspectable", "Introspect");
    if (!msg) return NULL;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_PROBE_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) { dbus_error_free(&err); return NULL; }
    const char *xml = NULL;
    if (!dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &xml,
                               DBUS_TYPE_INVALID) || !xml) {
        dbus_message_unref(reply);
        return NULL;
    }
    char *copy = strdup(xml);
    dbus_message_unref(reply);
    return copy;
}

/* True when `member` is declared inside <interface name="iface"> in XML. */
static bool introspect_has(const char *xml, const char *iface,
                           const char *member) {
    if (!xml || !iface || !member) return false;
    char pat[256];
    snprintf(pat, sizeof(pat), "interface name=\"%s\"", iface);
    const char *sec = strstr(xml, pat);
    if (!sec) return false;
    const char *end = strstr(sec + 1, "interface name=");
    if (!end) end = xml + strlen(xml);
    char mpat[128];
    snprintf(mpat, sizeof(mpat), "method name=\"%s\"", member);
    const char *hit = strstr(sec, mpat);
    return hit && hit < end;
}

/* Detect which activation interfaces the item actually implements. AppIndicator
 * items (Steam, EasyEffects, ...) expose no Activate/ContextMenu; their menu is
 * a com.canonical.dbusmenu object referenced by the Menu property. */
static void detect_item_caps(TrayItem *it) {
    char *xml = introspect_xml(it->service, it->path);
    if (xml) {
        it->has_activate = introspect_has(xml, "org.kde.StatusNotifierItem",
                                          "Activate");
        it->has_context_menu = introspect_has(xml, "org.kde.StatusNotifierItem",
                                              "ContextMenu");
        free(xml);
    }
    char *menu = get_string_prop(it->service, it->path,
                                 "org.kde.StatusNotifierItem", "Menu",
                                 TRAY_PROP_TIMEOUT_MS);
    if (menu) {
        if (menu[0] == '/') {
            snprintf(it->menu_path, sizeof(it->menu_path), "%s", menu);
            it->has_dbusmenu = true;
        }
        free(menu);
    }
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
        /* Most SNI string properties are "s"; some (Menu) are object paths. */
        int t = dbus_message_iter_get_arg_type(&var);
        if (t == DBUS_TYPE_STRING || t == DBUS_TYPE_OBJECT_PATH) {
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
 * ARGB big-endian bytes). Scans ALL pixmaps offered by the item and copies
 * the pixel data of the one that best fits `want` (smallest >= want, else the
 * largest, see icon_pick_pixmap_size()). Returns a malloc'd copy of that
 * pixmap's pixel data, or NULL. */
#define TRAY_MAX_PIXMAPS 64
static unsigned char *get_icon_pixmap(const char *service, const char *path,
                                      int want, size_t *out_len, int *out_w,
                                      int *out_h) {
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

    int ws[TRAY_MAX_PIXMAPS], hs[TRAY_MAX_PIXMAPS];
    size_t lens[TRAY_MAX_PIXMAPS];
    const unsigned char *bufs[TRAY_MAX_PIXMAPS];
    int npix = 0;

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
                const unsigned char *buf = NULL;
                size_t len = 0;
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
                        void *raw = NULL;
                        int n = 0;
                        dbus_message_iter_get_fixed_array(&dat, &raw, &n);
                        if (n > 0 && raw) {
                            buf = raw;
                            len = (size_t)n;
                        }
                    }
                }
                /* Keep only plausible, fully-present pixmaps (4 bytes/px). */
                if (w > 0 && h > 0 && w <= 8192 && h <= 8192 && buf &&
                    len >= (size_t)w * (size_t)h * 4 && npix < TRAY_MAX_PIXMAPS) {
                    ws[npix] = w;
                    hs[npix] = h;
                    lens[npix] = len;
                    bufs[npix] = buf;
                    npix++;
                }
                dbus_message_iter_next(&arr);
            }
        }
    }

    unsigned char *data = NULL;
    int best = icon_pick_pixmap_size(ws, hs, npix, want);
    if (best >= 0 && bufs[best]) {
        size_t need = (size_t)ws[best] * (size_t)hs[best] * 4;
        if (lens[best] >= need) {
            unsigned char *copy = malloc(need);
            if (copy) {
                memcpy(copy, bufs[best], need);
                data = copy;
                *out_len = need;
                *out_w = ws[best];
                *out_h = hs[best];
            }
        }
    }
    dbus_message_unref(reply);
    return data;
}

/* Decode cached IconPixmap wire data into a cairo surface of exactly
 * size x size. Wire format is ARGB big-endian bytes; cairo wants native
 * premultiplied ARGB32 (same byte-swap pattern as notify.c convert_icon_
 * data), so the colour channels are premultiplied by alpha. The decoded
 * pixmap is then scaled to fit `size` x `size` preserving its aspect ratio
 * and centred on a transparent background. Caller owns the surface. */
static cairo_surface_t *decode_icon_pixmap(const TrayItem *it, int size) {
    if (!it->pixbuf || it->pixbuf_w <= 0 || it->pixbuf_h <= 0 || size <= 0)
        return NULL;
    size_t need = (size_t)it->pixbuf_w * (size_t)it->pixbuf_h * 4;
    if (it->pixbuf_len < need) return NULL;
    cairo_surface_t *src = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
            it->pixbuf_w, it->pixbuf_h);
    if (cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(src);
        return NULL;
    }
    unsigned char *dst = cairo_image_surface_get_data(src);
    int stride = cairo_image_surface_get_stride(src);
    const unsigned char *px = it->pixbuf;
    for (int y = 0; y < it->pixbuf_h; y++) {
        for (int x = 0; x < it->pixbuf_w; x++) {
            /* wire format: ARGB big-endian bytes */
            unsigned char a = px[((size_t)y * it->pixbuf_w + x) * 4 + 0];
            unsigned char r = px[((size_t)y * it->pixbuf_w + x) * 4 + 1];
            unsigned char g = px[((size_t)y * it->pixbuf_w + x) * 4 + 2];
            unsigned char b = px[((size_t)y * it->pixbuf_w + x) * 4 + 3];
            /* cairo ARGB32 is premultiplied. */
            r = (unsigned char)(((unsigned)r * a + 127u) / 255u);
            g = (unsigned char)(((unsigned)g * a + 127u) / 255u);
            b = (unsigned char)(((unsigned)b * a + 127u) / 255u);
            uint32_t *p = (uint32_t *)(dst + (size_t)y * stride + (size_t)x * 4);
            *p = ((uint32_t)a << 24) | ((uint32_t)r << 16) |
                 ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
    cairo_surface_mark_dirty(src);

    cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
            size, size);
    if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(out);
        cairo_surface_destroy(src);
        return NULL;
    }
    int dw = 0, dh = 0, dx = 0, dy = 0;
    icon_fit_box(it->pixbuf_w, it->pixbuf_h, size, size, &dw, &dh, &dx, &dy);
    cairo_t *cr = cairo_create(out);
    /* Start from a fully transparent background, then draw the fitted image. */
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    if (dw > 0 && dh > 0) {
        cairo_translate(cr, dx, dy);
        cairo_scale(cr, (double)dw / (double)it->pixbuf_w,
                    (double)dh / (double)it->pixbuf_h);
        cairo_set_source_surface(cr, src, 0, 0);
        cairo_paint(cr);
    }
    cairo_destroy(cr);
    cairo_surface_flush(out);
    cairo_surface_destroy(src);
    return out;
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
static bool fetch_item_meta(TrayItem *it, int icon_want) {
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
    unsigned char *pix = get_icon_pixmap(it->service, it->path, icon_want,
                                        &plen, &pw, &ph);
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
            fetch_item_meta(it, tray_icon_want());
            detect_item_caps(it);
            tray_dbg("resolved %s%s (activate=%d context=%d dbusmenu=%d)",
                     it->service, it->path, it->has_activate,
                     it->has_context_menu, it->has_dbusmenu);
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
        if (member && !strcmp(member, "NameOwnerChanged")) {
            const char *name = NULL, *old_owner = NULL, *new_owner = NULL;
            if (dbus_message_get_args(msg, NULL,
                    DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &old_owner,
                    DBUS_TYPE_STRING, &new_owner, DBUS_TYPE_INVALID) &&
                name && !strcmp(name, "org.kde.StatusNotifierWatcher")) {
                if (!new_owner || !new_owner[0]) {
                    /* Watcher vanished: claim the name on the next dispatch
                     * iteration (blocking calls are not allowed here). */
                    if (T.observer) T.want_host = true;
                } else if (!T.observer) {
                    /* Somebody else owns the watcher now: stop acting as host. */
                    T.want_observer = true;
                }
            }
            return DBUS_HANDLER_RESULT_HANDLED;
        }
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
        if (!reply) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        DBusMessageIter it, var, arr;
        dbus_message_iter_init_append(reply, &it);
        if (prop && !strcmp(prop, "RegisteredStatusNotifierItems")) {
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "as", &var);
            dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "s", &arr);
            for (int i = 0; i < T.count; i++) {
                const char *s = T.items[i].service;
                dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &s);
            }
            dbus_message_iter_close_container(&var, &arr);
            dbus_message_iter_close_container(&it, &var);
        } else if (prop && !strcmp(prop, "IsStatusNotifierHostRegistered")) {
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &var);
            dbus_bool_t v = 1;
            dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &v);
            dbus_message_iter_close_container(&it, &var);
        } else if (prop && !strcmp(prop, "ProtocolVersion")) {
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "i", &var);
            dbus_int32_t v = 0;
            dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &v);
            dbus_message_iter_close_container(&it, &var);
        } else {
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &var);
            const char *empty = "";
            dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &empty);
            dbus_message_iter_close_container(&it, &var);
        }
        dbus_connection_send(T.conn, reply, NULL);
        dbus_connection_flush(T.conn);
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
                if (fetch_item_meta(it, tray_icon_want())) {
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

/* True when the bus daemon reports that `name` currently has no owner.
 * Uses a raw GetNameOwner call with a short timeout (dbus_bus_name_has_owner
 * would block indefinitely). Per the D-Bus spec an ownerless name yields the
 * NameHasNoOwner error (or, defensively, an empty owner string): that is
 * proof the owning application exited, so the item is dropped. A timeout or
 * any other error is NOT proof of death, so the caller keeps the item. */
static bool bus_name_has_no_owner(const char *name) {
    if (!T.conn || !name || !name[0]) return false;
    DBusMessage *msg = dbus_message_new_method_call(
            "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "GetNameOwner");
    if (!msg) return false;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_LIVENESS_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) {
        bool gone = dbus_error_is_set(&err) &&
                    err.name && !strcmp(err.name, DBUS_ERROR_NAME_HAS_NO_OWNER);
        dbus_error_free(&err);
        return gone; /* timeout / other error: unknown, keep the item */
    }
    bool has_no_owner = false;
    DBusMessageIter it;
    if (dbus_message_iter_init(reply, &it) &&
        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
        const char *owner = NULL;
        dbus_message_iter_get_basic(&it, &owner);
        has_no_owner = !owner || !owner[0];
    }
    dbus_message_unref(reply);
    return has_no_owner;
}

/* Drop items whose owning bus name is gone (the application exited). Without
 * this, stale icons linger in the bar forever and clicking them does nothing.
 * Covers both registration styles: items tracked by their unique connection
 * name (:1.x) and by the well-known org.kde.StatusNotifierItem-* name.
 * Runs from tray_dispatch() at TRAY_LIVENESS_INTERVAL_MS cadence; each probe
 * is bounded by TRAY_LIVENESS_TIMEOUT_MS, so a dead peer can never stall the
 * UI loop. Items that merely time out are kept: the existing resolve retry
 * backoff (TRAY_MAX_RESOLVE_ATTEMPTS) still drops unreachable services. */
static void sweep_dead_items(void) {
    for (int i = 0; i < T.count; ) {
        char svc[sizeof(T.items[i].service)];
        snprintf(svc, sizeof(svc), "%s", T.items[i].service);
        if (bus_name_has_no_owner(svc)) {
            tray_dbg("item service gone, removing %s", svc);
            remove_item_at(i);
            continue; /* index shifted; do not advance */
        }
        i++;
    }
}

/* Watch org.kde.StatusNotifierWatcher ownership changes so the panel can take
 * the watcher name over when the previous owner (a shell) exits, and can fall
 * back to observer mode if somebody else claims it. */
static void add_owner_match(void) {
    DBusError derr;
    dbus_error_init(&derr);
    dbus_bus_add_match(T.conn,
        "type='signal',sender='org.freedesktop.DBus',"
        "interface='org.freedesktop.DBus',"
        "path='/org/freedesktop/DBus',member='NameOwnerChanged',"
        "arg0='org.kde.StatusNotifierWatcher'", &derr);
    dbus_connection_flush(T.conn);
    dbus_error_free(&derr);
}

static void observer_init(void) {
    T.observer = true;
    add_owner_match();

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

/* Try to become the StatusNotifierWatcher host. Safe to call from
 * tray_dispatch(); returns true when we own the name. */
static bool become_host(void) {
    if (!T.conn) return false;
    DBusError derr;
    dbus_error_init(&derr);
    int rc = dbus_bus_request_name(T.conn, "org.kde.StatusNotifierWatcher",
                                   0, &derr);
    if (dbus_error_is_set(&derr) || rc != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        dbus_error_free(&derr);
        return false;
    }
    static DBusObjectPathVTable vtable = { NULL, tray_filter, NULL, NULL, NULL, NULL };
    dbus_connection_register_object_path(T.conn, "/StatusNotifierWatcher",
                                         &vtable, NULL);
    dbus_bus_add_match(T.conn,
        "type='signal',interface='org.kde.StatusNotifierItem'", &derr);
    dbus_bus_add_match(T.conn,
        "type='signal',interface='org.kde.StatusNotifierWatcher'", &derr);
    add_owner_match();
    dbus_connection_flush(T.conn);
    dbus_error_free(&derr);
    T.observer = false;
    T.want_host = false;
    tray_dbg("host: claimed StatusNotifierWatcher");
    scan_bus_items();
    return true;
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

    if (!become_host()) {
        /* Observer mode: another process owns the watcher name. Do not emit
         * watcher signals; just observe the existing watcher. */
        observer_init();
    }

    /* Connection-wide filter: signals are dispatched by path, and in
     * observer mode we own no object path at all. The filter receives every
     * incoming message and ignores what it does not care about. */
    dbus_connection_add_filter(T.conn, tray_filter, NULL, NULL);

    /* Items that were already running before we started never send a
     * RegisterStatusNotifierItem call, so enumerate the bus once now. */
    scan_bus_items();
    T.next_scan_at = now_ms() + TRAY_SCAN_INTERVAL_MS;
    T.next_liveness_at = now_ms() + TRAY_LIVENESS_INTERVAL_MS;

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

    if (T.want_observer && !T.observer) {
        T.want_observer = false;
        tray_dbg("host: lost watcher name; switching to observer mode");
        observer_init();
    }
    if (T.want_host && T.observer) {
        if (!become_host()) T.want_host = false;
    }

    long long now = now_ms();
    if (now >= T.next_scan_at) {
        T.next_scan_at = now + TRAY_SCAN_INTERVAL_MS;
        scan_bus_items();
    }
    /* Drop items whose owning application exited (stale tray icons). */
    if (now >= T.next_liveness_at) {
        T.next_liveness_at = now + TRAY_LIVENESS_INTERVAL_MS;
        sweep_dead_items();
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
        it->icon = decode_icon_pixmap(it, size);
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
/* ---------------------------------------------------------------- */
/* Menu interaction: dbusmenu items vs classic Activate/ContextMenu */
/* ---------------------------------------------------------------- */

int tray_item_menu_kind(int idx) {
    int i = resolved_index(idx);
    if (i < 0) return TRAY_MENU_NONE;
    TrayItem *it = &T.items[i];
    if (it->has_dbusmenu) return TRAY_MENU_DBUS;
    if (it->has_context_menu) return TRAY_MENU_CONTEXT;
    if (it->has_activate) return TRAY_MENU_ACTIVATE;
    return TRAY_MENU_NONE;
}

int tray_menu_fetch(int idx, int parent_id, TrayMenuRow *rows, int max) {
    int i = resolved_index(idx);
    if (i < 0 || !rows || max <= 0) return -1;
    TrayItem *it = &T.items[i];
    if (!it->has_dbusmenu) return -1;
    DbmRow tmp[TRAY_MENU_MAX];
    int want = max > TRAY_MENU_MAX ? TRAY_MENU_MAX : max;
    int n = dbm_fetch(T.conn, it->service, it->menu_path, parent_id, tmp, want);
    if (n < 0) return -1;
    for (int k = 0; k < n; k++) {
        rows[k].id = tmp[k].id;
        snprintf(rows[k].label, sizeof(rows[k].label), "%s", tmp[k].label);
        rows[k].separator = tmp[k].separator;
        rows[k].enabled = tmp[k].enabled;
        rows[k].submenu = tmp[k].submenu;
    }
    return n;
}

void tray_menu_activate(int idx, int id) {
    int i = resolved_index(idx);
    if (i < 0) return;
    TrayItem *it = &T.items[i];
    if (!it->has_dbusmenu) return;
    tray_dbg("menu click %s%s item %d", it->service, it->menu_path, id);
    dbm_click(T.conn, it->service, it->menu_path, id);
    tray_changed();
}
