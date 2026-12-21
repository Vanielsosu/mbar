/* tray_icon.c — StatusNotifierItem icon/metadata/resolve helpers extracted
 * from tray.c: IconPixmap wire decoding, icon theme/file lookup fallback,
 * metadata fetch (Title/IconName/IconThemePath/IconPixmap), capability
 * probing and object-path resolution. */

#include "log.h"
#include "tray.h"
#include "tray_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cairo/cairo.h>

#include "icon.h"
#include "render.h"

/* Preferred tray icon size used when selecting among IconPixmap variants. */
int tray_icon_want(void) {
    return T.icon_want > 0 ? T.icon_want : 16;
}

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

char *get_string_prop(const char *service, const char *path,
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
        if (strlen(menu) < sizeof(it->menu_path) &&
            dbus_validate_path(menu, NULL)) {
            snprintf(it->menu_path, sizeof(it->menu_path), "%s", menu);
            it->has_dbusmenu = true;
        }
        free(menu);
    }
}

char *get_string_prop(const char *service, const char *path,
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
cairo_surface_t *decode_icon_pixmap(const TrayItem *it, int size) {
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

void item_invalidate_icon(TrayItem *it) {
    if (it->icon_owned && it->icon) cairo_surface_destroy(it->icon);
    it->icon = NULL;
    it->icon_owned = false;
    it->icon_size = 0;
}

void item_free_pixbuf(TrayItem *it) {
    if (it->pixbuf) {
        free(it->pixbuf);
        it->pixbuf = NULL;
    }
    it->pixbuf_len = 0;
    it->pixbuf_w = 0;
    it->pixbuf_h = 0;
}

void item_free(TrayItem *it) {
    item_invalidate_icon(it);
    item_free_pixbuf(it);
}

/* Fetch Id/Title/IconName/IconThemePath/IconPixmap for one item using the
 * item's currently-selected object path (it->path). Returns true when at
 * least one metadata field could be read. The Id probe doubles as a
 * liveness/timeout check performed by the caller (resolve_item). */
bool fetch_item_meta(TrayItem *it, int icon_want) {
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
bool resolve_item(TrayItem *it) {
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

cairo_surface_t *tray_item_icon_at(TrayItem *it, int size) {
    if (!it) return NULL;
    if (it->icon && it->icon_size == size) return it->icon;
    item_invalidate_icon(it);
    if (it->icon_name[0]) {
        it->icon = icon_lookup(it->icon_name, size);
        /* Themed lookup failed: try <IconThemePath>/<IconName>.{png,svg}. */
        if (!it->icon && it->icon_theme_path[0] &&
            strstr(it->icon_name, "..") == NULL &&
            strchr(it->icon_name, '/') == NULL) {
            char path[512];
            const char *exts[] = { "png", "svg" };
            for (int e = 0; e < 2 && !it->icon; e++) {
                int pn = snprintf(path, sizeof(path), "%s/%s.%s",
                                  it->icon_theme_path, it->icon_name, exts[e]);
                if (pn < 0 || (size_t)pn >= sizeof(path)) continue;
                struct stat st;
                if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
                    it->icon = render_image_load(path, size, size,
                                                 RENDER_MODE_FIT);
                    if (it->icon) it->icon_owned = true;
                }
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

