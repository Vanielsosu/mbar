/* tray_icon.c — StatusNotifierItem icon/metadata/resolve helpers extracted
 * from tray.c: IconPixmap direct Cairo decoding, icon theme/file lookup
 * fallback, async Properties.GetAll metadata fetch and async Introspect
 * capability probing. */

#include "log.h"
#include "tray.h"
#include "tray_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <cairo/cairo.h>

#include "core/dbus_glue.h"
#include "icon.h"
#include "render.h"

#define TRAY_MAX_PIXMAPS 64

static const char *const SNI_IFACES[2] = {
    "org.kde.StatusNotifierItem",
    "org.freedesktop.StatusNotifierItem",
};

/* Preferred tray icon size used when selecting among IconPixmap variants. */
int tray_icon_want(void) {
    return T.icon_want > 0 ? T.icon_want : 16;
}

const char *tray_item_iface(const TrayItem *it) {
    return SNI_IFACES[(it && it->use_fdo_iface) ? 1 : 0];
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

static TrayItem *find_item_by_pending_meta(DBusPendingCall *pc) {
    for (int i = 0; i < T.count; i++)
        if (T.items[i].pending_meta == pc) return &T.items[i];
    return NULL;
}

static TrayItem *find_item_by_pending_introspect(DBusPendingCall *pc) {
    for (int i = 0; i < T.count; i++)
        if (T.items[i].pending_introspect == pc) return &T.items[i];
    return NULL;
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

static void on_introspect_reply(DBusPendingCall *pc, DBusMessage *reply,
                                const char *err_name, const char *err_msg,
                                void *ud) {
    (void)err_name;
    (void)err_msg;
    (void)ud;
    TrayItem *it = find_item_by_pending_introspect(pc);
    if (!it) return;
    dbus_pending_cancel(&it->pending_introspect);
    if (!reply) return;

    const char *xml = NULL;
    if (dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &xml,
                              DBUS_TYPE_INVALID) && xml) {
        const char *iface = tray_item_iface(it);
        it->has_activate = introspect_has(xml, iface, "Activate");
        it->has_context_menu = introspect_has(xml, iface, "ContextMenu");
        if (!it->has_activate && !it->has_context_menu && it->use_fdo_iface) {
            it->has_activate = introspect_has(xml, SNI_IFACES[0], "Activate");
            it->has_context_menu =
                introspect_has(xml, SNI_IFACES[0], "ContextMenu");
        }
        tray_dbg("caps %s%s (activate=%d context=%d dbusmenu=%d)",
                 it->service, it->path, it->has_activate,
                 it->has_context_menu, it->has_dbusmenu);
    }
}

/* Detect which activation interfaces the item actually implements. AppIndicator
 * items (Steam, EasyEffects, ...) expose no Activate/ContextMenu; their menu is
 * a com.canonical.dbusmenu object already discovered from Properties.GetAll. */
static void detect_item_caps_async(TrayItem *it) {
    if (!T.conn || !it) return;
    DBusMessage *msg = dbus_message_new_method_call(
        it->service, it->path, "org.freedesktop.DBus.Introspectable",
        "Introspect");
    if (!msg) return;
    (void)dbus_call_method_async(T.conn, msg, TRAY_PROBE_TIMEOUT_MS,
                                 on_introspect_reply, NULL,
                                 &it->pending_introspect);
    dbus_message_unref(msg);
}

/* Scan an IconPixmap variant (array of (iiay): width, height, ARGB big-endian
 * bytes) and return a borrowed pointer into the D-Bus message buffer for the
 * entry that best fits `want` (zero-copy; valid until reply is unreffed). */
static bool pick_icon_pixmap_from_variant(DBusMessageIter *val_var, int want,
                                          const unsigned char **out_buf,
                                          size_t *out_len, int *out_w,
                                          int *out_h) {
    DBusMessageIter var, arr;
    if (!dbus_iter_unwrap_variant(val_var, &var) ||
        !dbus_iter_enter_array(&var, &arr))
        return false;

    int ws[TRAY_MAX_PIXMAPS], hs[TRAY_MAX_PIXMAPS];
    size_t lens[TRAY_MAX_PIXMAPS];
    const unsigned char *bufs[TRAY_MAX_PIXMAPS];
    int npix = 0;

    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT) {
        DBusMessageIter ent, dat;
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
        if (dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_ARRAY &&
            dbus_message_iter_get_element_type(&ent) == DBUS_TYPE_BYTE) {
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

    int best = icon_pick_pixmap_size(ws, hs, npix, want);
    if (best < 0 || !bufs[best]) return false;
    *out_buf = bufs[best];
    *out_len = lens[best];
    *out_w = ws[best];
    *out_h = hs[best];
    return true;
}

/* Decode ARGB big-endian IconPixmap wire bytes directly into an owned
 * premultiplied Cairo ARGB32 surface. Wire bytes are never copied or retained
 * on TrayItem. Oversized pixmaps (> max(target, 48)) are downscaled cleanly
 * and the temporary full-size surface is destroyed immediately. */
static cairo_surface_t *decode_icon_pixmap_bytes(const unsigned char *px,
                                                 size_t len, int w, int h,
                                                 int target) {
    if (!px || w <= 0 || h <= 0 || w > 8192 || h > 8192 || target <= 0)
        return NULL;
    size_t need = (size_t)w * (size_t)h * 4;
    if (len < need) return NULL;

    cairo_surface_t *src = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                      w, h);
    if (cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(src);
        return NULL;
    }
    unsigned char *dst = cairo_image_surface_get_data(src);
    int stride = cairo_image_surface_get_stride(src);
    for (int y = 0; y < h; y++) {
        const unsigned char *srow = px + (size_t)y * (size_t)w * 4;
        uint32_t *drow = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++) {
            /* wire format: ARGB big-endian bytes */
            unsigned a = srow[(size_t)x * 4 + 0];
            unsigned r = srow[(size_t)x * 4 + 1];
            unsigned g = srow[(size_t)x * 4 + 2];
            unsigned b = srow[(size_t)x * 4 + 3];
            /* cairo ARGB32 is premultiplied. */
            if (a != 255u) {
                r = (r * a + 127u) / 255u;
                g = (g * a + 127u) / 255u;
                b = (b * a + 127u) / 255u;
            }
            drow[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(src);

    int cap = target > 48 ? target : 48;
    if (w <= cap && h <= cap)
        return src;

    int dw = 0, dh = 0, dx = 0, dy = 0;
    icon_fit_box(w, h, cap, cap, &dw, &dh, &dx, &dy);
    if (dw <= 0 || dh <= 0) {
        cairo_surface_destroy(src);
        return NULL;
    }
    cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                      dw, dh);
    if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(out);
        cairo_surface_destroy(src);
        return NULL;
    }
    cairo_t *cr = cairo_create(out);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_scale(cr, (double)dw / (double)w, (double)dh / (double)h);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(out);
    cairo_surface_destroy(src);
    return out;
}

void item_invalidate_icon(TrayItem *it) {
    if (it->icon_owned && it->icon) cairo_surface_destroy(it->icon);
    it->icon = NULL;
    it->icon_owned = false;
    it->icon_from_pixmap = false;
    it->icon_size = 0;
}

void item_free(TrayItem *it) {
    if (!it) return;
    dbus_pending_cancel(&it->pending_meta);
    dbus_pending_cancel(&it->pending_introspect);
    dbus_pending_cancel(&it->pending_owner);
    item_invalidate_icon(it);
}

/* Resolve it->icon from it->icon_name / it->icon_theme_path at `size`. */
static void load_named_icon(TrayItem *it, int size) {
    if (!it->icon_name[0]) return;
    it->icon = icon_lookup(it->icon_name, size);
    if (it->icon) return;

    /* Themed lookup failed: try <IconThemePath>/<IconName>.{png,svg}. */
    if (!it->icon_theme_path[0] ||
        strstr(it->icon_name, "..") != NULL ||
        strchr(it->icon_name, '/') != NULL)
        return;

    char path[512];
    static const char *const exts[] = { "png", "svg" };
    for (int e = 0; e < 2 && !it->icon; e++) {
        int pn = snprintf(path, sizeof(path), "%s/%s.%s",
                          it->icon_theme_path, it->icon_name, exts[e]);
        if (pn < 0 || (size_t)pn >= sizeof(path)) continue;
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            it->icon = render_image_load(path, size, size, RENDER_MODE_FIT);
            if (it->icon) it->icon_owned = true;
        }
    }
}

/* Parse a Properties.GetAll reply (a{sv}) for a StatusNotifierItem and
 * immediately build it->icon without retaining raw IconPixmap bytes.
 * Returns the number of properties read (> 0 on valid reply), 0 on an empty
 * dict, or -1 if the reply signature was malformed. */
static int parse_sni_props(TrayItem *it, DBusMessage *reply, int icon_want) {
    DBusMessageIter root, arr, val;
    if (!dbus_message_iter_init(reply, &root) ||
        !dbus_iter_enter_array(&root, &arr))
        return -1;

    int n_keys = 0;
    const char *title = NULL, *icon_name = NULL, *icon_theme_path = NULL;
    const char *status = NULL, *menu_path = NULL;
    bool item_is_menu = false, has_item_is_menu = false;

    const unsigned char *pix_buf = NULL;
    size_t pix_len = 0;
    int pix_w = 0, pix_h = 0;
    bool has_pixmap = false;

    const char *key = NULL;
    while (dbus_iter_next_dict_entry(&arr, &key, &val)) {
        n_keys++;
        const char *s = NULL;
        bool b = false;
        if (!strcmp(key, "Title") && dbus_iter_get_variant_str(&val, &s)) {
            title = s;
        } else if (!strcmp(key, "IconName") &&
                   dbus_iter_get_variant_str(&val, &s)) {
            icon_name = s;
        } else if (!strcmp(key, "IconThemePath") &&
                   dbus_iter_get_variant_str(&val, &s)) {
            icon_theme_path = s;
        } else if (!strcmp(key, "Status") &&
                   dbus_iter_get_variant_str(&val, &s)) {
            status = s;
        } else if (!strcmp(key, "Menu") &&
                   dbus_iter_get_variant_objpath(&val, &s)) {
            if (strlen(s) < sizeof(it->menu_path) &&
                dbus_validate_path(s, NULL))
                menu_path = s;
        } else if (!strcmp(key, "ItemIsMenu") &&
                   dbus_iter_get_variant_bool(&val, &b)) {
            item_is_menu = b;
            has_item_is_menu = true;
        } else if (!strcmp(key, "IconPixmap")) {
            has_pixmap = pick_icon_pixmap_from_variant(
                &val, icon_want, &pix_buf, &pix_len, &pix_w, &pix_h);
        }
    }
    if (n_keys == 0) return 0;

    if (title) snprintf(it->title, sizeof(it->title), "%s", title);
    if (status) snprintf(it->status, sizeof(it->status), "%s", status);
    if (has_item_is_menu) it->item_is_menu = item_is_menu;
    if (menu_path) {
        snprintf(it->menu_path, sizeof(it->menu_path), "%s", menu_path);
        it->has_dbusmenu = true;
    }

    snprintf(it->icon_name, sizeof(it->icon_name), "%s",
             icon_name ? icon_name : "");
    snprintf(it->icon_theme_path, sizeof(it->icon_theme_path), "%s",
             icon_theme_path ? icon_theme_path : "");

    /* Build it->icon now: prefer themed/IconThemePath icon; fall back to
     * decoding IconPixmap directly from the D-Bus message buffer so raw wire
     * bytes are freed immediately when the reply is unreffed. */
    item_invalidate_icon(it);
    load_named_icon(it, icon_want);
    if (!it->icon && has_pixmap && pix_buf) {
        it->icon = decode_icon_pixmap_bytes(pix_buf, pix_len, pix_w, pix_h,
                                            icon_want);
        it->icon_owned = it->icon != NULL;
        it->icon_from_pixmap = it->icon != NULL;
    }
    it->icon_size = icon_want;
    return n_keys;
}

static bool send_get_all_step(TrayItem *it);

static void meta_fail_round(TrayItem *it, const char *reason) {
    if (it->meta_resolving) {
        it->resolved = false;
        it->resolve_attempts++;
        tray_dbg("resolution failed (attempt %d) %s%s (%s)",
                 it->resolve_attempts, it->service, it->path,
                 reason ? reason : "error");
    }
    it->meta_pending = true;
    it->meta_retry_at = now_ms() + TRAY_META_RETRY_MS;
}

static void on_meta_reply(DBusPendingCall *pc, DBusMessage *reply,
                          const char *err_name, const char *err_msg,
                          void *ud) {
    (void)err_msg;
    (void)ud;
    TrayItem *it = find_item_by_pending_meta(pc);
    if (!it) return;
    dbus_pending_cancel(&it->pending_meta);

    if (reply && parse_sni_props(it, reply, tray_icon_want()) > 0) {
        if (it->meta_resolving) {
            bool path_changed = false;
            if (it->meta_cand_idx == 1 &&
                strcmp(it->path, "/StatusNotifierItem") != 0) {
                snprintf(it->path, sizeof(it->path), "/StatusNotifierItem");
                path_changed = true;
            }
            bool iface_changed = (it->use_fdo_iface != (it->meta_iface_idx == 1));
            it->use_fdo_iface = (it->meta_iface_idx == 1);
            it->resolved = true;
            it->resolve_attempts = 0;
            it->meta_pending = false;
            it->meta_retry_at = 0;
            if (path_changed || iface_changed)
                tray_item_add_match(it);
            detect_item_caps_async(it);
            tray_dbg("resolved %s%s (iface=%s dbusmenu=%d)", it->service,
                     it->path, tray_item_iface(it), it->has_dbusmenu);
        } else {
            it->meta_pending = false;
            it->meta_retry_at = 0;
        }
        tray_notify_changed();
        return;
    }

    /* Dead service: skip alternate interface/path fallbacks. */
    bool peer_gone = err_name &&
                     (!strcmp(err_name, DBUS_ERROR_SERVICE_UNKNOWN) ||
                      !strcmp(err_name, DBUS_ERROR_NAME_HAS_NO_OWNER));

    if (!peer_gone && it->meta_resolving) {
        if (it->meta_iface_idx == 0) {
            it->meta_iface_idx = 1;
            if (send_get_all_step(it)) return;
        } else if (it->meta_cand_idx == 0 &&
                   strcmp(it->path, "/StatusNotifierItem") != 0) {
            it->meta_cand_idx = 1;
            it->meta_iface_idx = 0;
            if (send_get_all_step(it)) return;
        }
    }

    meta_fail_round(it, err_name ? err_name : "empty");
}

static bool send_get_all_step(TrayItem *it) {
    if (!T.conn || !it) return false;
    const char *path = (it->meta_cand_idx == 1) ? "/StatusNotifierItem"
                                                : it->path;
    const char *iface = SNI_IFACES[it->meta_iface_idx ? 1 : 0];
    int timeout = it->meta_resolving ? TRAY_PROBE_TIMEOUT_MS
                                     : TRAY_PROP_TIMEOUT_MS;
    return dbus_get_all_props_async(T.conn, it->service, path, iface, timeout,
                                    on_meta_reply, NULL, &it->pending_meta);
}

/* Kick off non-blocking resolution (candidate paths x KDE/freedesktop
 * interfaces via Properties.GetAll). Safe from inside D-Bus filters. */
bool tray_item_resolve_async(TrayItem *it) {
    if (!T.conn || !it) return false;
    if (it->pending_meta) return true;
    it->meta_resolving = true;
    it->meta_cand_idx = 0;
    it->meta_iface_idx = 0;
    if (!send_get_all_step(it)) {
        meta_fail_round(it, "send failed");
        return false;
    }
    return true;
}

/* Kick off a non-blocking metadata refresh for a resolved item (or resolve an
 * unresolved one). When `force` is true (e.g. NewIcon/NewTitle), any stale
 * in-flight refresh is cancelled and replaced immediately without clearing the
 * currently displayed icon until the new properties arrive. */
bool tray_item_refresh_async(TrayItem *it, bool force) {
    if (!T.conn || !it) return false;
    if (!it->resolved) return tray_item_resolve_async(it);
    if (it->pending_meta && !force) return true;
    it->meta_resolving = false;
    it->meta_cand_idx = 0;
    it->meta_iface_idx = it->use_fdo_iface ? 1 : 0;
    if (!send_get_all_step(it)) {
        meta_fail_round(it, "send failed");
        return false;
    }
    return true;
}

cairo_surface_t *tray_item_icon_at(TrayItem *it, int size) {
    if (!it || size <= 0) return NULL;
    if (it->icon_from_pixmap && it->icon) return it->icon;
    if (it->icon_size == size) return it->icon;
    item_invalidate_icon(it);
    load_named_icon(it, size);
    it->icon_size = size;
    return it->icon;
}
