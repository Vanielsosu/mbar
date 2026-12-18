/* render.c — drawing helpers, image loading, clock helpers. */

#include "log.h"
#include "render.h"

#include "theme.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <gdk-pixbuf/gdk-pixbuf.h>

void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h,
                       double radius) {
    double r = radius;
    if (r > h / 2.0) r = h / 2.0;
    if (r > w / 2.0) r = w / 2.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

bool parse_color(const char *str, double *r, double *g, double *b, double *a) {
    if (!str) return false;
    /* GTK/Qt palette support: "@token" and known mbar default colours are
     * remapped onto the desktop theme before parsing. */
    str = theme_color(str);
    const char *s = str;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') s++;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    else return false;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;
    unsigned int v[8];
    if (len == 3 || len == 4) {
        for (size_t i = 0; i < len; i++) {
            if (!isxdigit((unsigned char)s[i])) return false;
            int d = isdigit((unsigned char)s[i]) ? s[i] - '0'
                        : tolower((unsigned char)s[i]) - 'a' + 10;
            v[i] = (unsigned)(d * 17);
        }
    } else if (len == 6 || len == 8) {
        for (size_t i = 0; i < len; i += 2) {
            if (!isxdigit((unsigned char)s[i]) ||
                !isxdigit((unsigned char)s[i + 1])) return false;
            char tmp[3] = { s[i], s[i + 1], 0 };
            v[i / 2] = (unsigned)strtoul(tmp, NULL, 16);
        }
    } else {
        return false;
    }
    *r = v[0] / 255.0;
    *g = v[1] / 255.0;
    *b = v[2] / 255.0;
    *a = (len == 4 || len == 8) ? v[3] / 255.0 : 1.0;
    return true;
}

void draw_text(cairo_t *cr, PangoLayout *layout, const char *text, int x,
               int y, int max_w, int line_h, const char *color, bool center) {
    if (!cr || !layout || !text) return;
    pango_layout_set_text(layout, text, -1);
#if PANGO_VERSION_CHECK(1, 56, 0)
    pango_layout_set_wrap(layout, PANGO_WRAP_NONE);
#else
    /* PANGO_WRAP_NONE was added in Pango 1.56; older releases (e.g. 1.52
     * on Ubuntu 24.04) need a wrapping mode.  With ellipsize set and a
     * width, Pango still reports a single ellipsized line, which is what
     * every caller of draw_text() expects. */
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
#endif
    pango_layout_set_ellipsize(layout, max_w > 0 ? PANGO_ELLIPSIZE_END
                                                 : PANGO_ELLIPSIZE_NONE);
    pango_layout_set_width(layout, max_w > 0 ? max_w * PANGO_SCALE : -1);

    double r, g, b, a;
    if (parse_color(color, &r, &g, &b, &a))
        cairo_set_source_rgba(cr, r, g, b, a);
    else
        cairo_set_source_rgba(cr, 0.85, 0.85, 0.85, 1.0);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    double dx = x;
    if (center && max_w > 0) dx = x + (max_w - tw) / 2.0;
    double dy = y + (line_h - th) / 2.0;
    cairo_move_to(cr, dx, dy);
    pango_cairo_show_layout(cr, layout);
    pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
}

/* ------------------------------------------------------------------ */
/* Image loading                                                       */
/* ------------------------------------------------------------------ */

void render_icon_fit(cairo_t *cr, cairo_surface_t *sur, double x, double y,
                     double w, double h) {
    if (!cr || !sur || w <= 0 || h <= 0) return;
    int sw = cairo_image_surface_get_width(sur);
    int sh = cairo_image_surface_get_height(sur);
    if (sw <= 0 || sh <= 0) return;

    double scale = fmin(w / sw, h / sh);
    double dw = sw * scale, dh = sh * scale;
    double dx = x + (w - dw) / 2.0;
    double dy = y + (h - dh) / 2.0;

    cairo_save(cr);
    cairo_rectangle(cr, x, y, w, h);
    cairo_clip(cr);
    cairo_translate(cr, dx, dy);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, sur, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
}

/* Draw src (w x h) onto a dest surface of dw x dh in the given mode. */
static cairo_surface_t *scale_to(const unsigned char *pixels, int sw, int sh,
                                 int dst_w, int dst_h, int mode) {
    if (sw <= 0 || sh <= 0 || dst_w <= 0 || dst_h <= 0) return NULL;
    cairo_surface_t *tmp = cairo_image_surface_create_for_data(
        (unsigned char *)pixels, CAIRO_FORMAT_ARGB32, sw, sh, sw * 4);
    cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                      dst_w, dst_h);
    cairo_t *cr = cairo_create(out);
    /* Leave the destination transparent: icons and images with an alpha
     * channel must composite over the bar background instead of being
     * flattened onto an opaque black rectangle. */

    if (mode == RENDER_MODE_STRETCH) {
        cairo_scale(cr, (double)dst_w / sw, (double)dst_h / sh);
        cairo_set_source_surface(cr, tmp, 0, 0);
        cairo_paint(cr);
    } else if (mode == RENDER_MODE_FIT) {
        double sc = fmin((double)dst_w / sw, (double)dst_h / sh);
        double w = sw * sc, h = sh * sc;
        cairo_save(cr);
        cairo_translate(cr, (dst_w - w) / 2.0, (dst_h - h) / 2.0);
        cairo_scale(cr, sc, sc);
        cairo_set_source_surface(cr, tmp, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
    } else { /* FILL: cover + centre */
        double sc = fmax((double)dst_w / sw, (double)dst_h / sh);
        double w = sw * sc, h = sh * sc;
        cairo_save(cr);
        cairo_translate(cr, (dst_w - w) / 2.0, (dst_h - h) / 2.0);
        cairo_scale(cr, sc, sc);
        cairo_set_source_surface(cr, tmp, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
    cairo_surface_flush(out);
    return out;
}

cairo_surface_t *render_image_load(const char *path, int target_w, int target_h,
                                   int mode) {
    if (!path || target_w <= 0 || target_h <= 0) return NULL;
    GError *err = NULL;
    GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, &err);
    if (!pb) {
        if (err) { log_warn("render: %s: %s\n", path, err->message); g_error_free(err); }
        return NULL;
    }
    int sw = gdk_pixbuf_get_width(pb);
    int sh = gdk_pixbuf_get_height(pb);
    int nch = gdk_pixbuf_get_n_channels(pb);
    int stride = gdk_pixbuf_get_rowstride(pb);
    guchar *px = gdk_pixbuf_get_pixels(pb);

    /* Copy into packed ARGB32. */
    unsigned char *packed = malloc((size_t)sw * sh * 4);
    if (!packed) { g_object_unref(pb); return NULL; }
    for (int yy = 0; yy < sh; yy++) {
        const guchar *row = px + (size_t)yy * stride;
        unsigned char *dst = packed + (size_t)yy * sw * 4;
        for (int xx = 0; xx < sw; xx++) {
            unsigned char R = row[xx * nch + 0];
            unsigned char G = nch > 1 ? row[xx * nch + 1] : R;
            unsigned char B = nch > 2 ? row[xx * nch + 2] : R;
            unsigned char A = nch > 3 ? row[xx * nch + 3] : 255;
            dst[xx * 4 + 0] = (unsigned char)(B * A / 255);
            dst[xx * 4 + 1] = (unsigned char)(G * A / 255);
            dst[xx * 4 + 2] = (unsigned char)(R * A / 255);
            dst[xx * 4 + 3] = A;
        }
    }
    g_object_unref(pb);
    cairo_surface_t *out = scale_to(packed, sw, sh, target_w, target_h, mode);
    free(packed);
    return out;
}

cairo_surface_t *render_pixbuf_surface(void *pixbuf_ptr, int w, int h) {
    GdkPixbuf *pb = pixbuf_ptr;
    if (!pb) return NULL;
    int sw = gdk_pixbuf_get_width(pb);
    int sh = gdk_pixbuf_get_height(pb);
    int nch = gdk_pixbuf_get_n_channels(pb);
    int stride = gdk_pixbuf_get_rowstride(pb);
    guchar *px = gdk_pixbuf_get_pixels(pb);
    unsigned char *packed = malloc((size_t)sw * sh * 4);
    if (!packed) return NULL;
    for (int yy = 0; yy < sh; yy++) {
        const guchar *row = px + (size_t)yy * stride;
        unsigned char *dst = packed + (size_t)yy * sw * 4;
        for (int xx = 0; xx < sw; xx++) {
            unsigned char R = row[xx * nch + 0];
            unsigned char G = nch > 1 ? row[xx * nch + 1] : R;
            unsigned char B = nch > 2 ? row[xx * nch + 2] : R;
            unsigned char A = nch > 3 ? row[xx * nch + 3] : 255;
            dst[xx * 4 + 0] = (unsigned char)(B * A / 255);
            dst[xx * 4 + 1] = (unsigned char)(G * A / 255);
            dst[xx * 4 + 2] = (unsigned char)(R * A / 255);
            dst[xx * 4 + 3] = A;
        }
    }
    cairo_surface_t *out;
    if (w > 0 && h > 0)
        out = scale_to(packed, sw, sh, w, h, RENDER_MODE_FILL);
    else {
        out = cairo_image_surface_create_for_data(packed, CAIRO_FORMAT_ARGB32,
                                                  sw, sh, sw * 4);
        /* caller must keep data alive: copy instead */
        cairo_surface_t *copy = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sw, sh);
        cairo_t *cr = cairo_create(copy);
        cairo_set_source_surface(cr, out, 0, 0);
        cairo_paint(cr);
        cairo_destroy(cr);
        cairo_surface_destroy(out);
        out = copy;
    }
    free(packed);
    return out;
}

long long render_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

long long render_wall_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void render_sleep_ms(long long ms) {
    if (ms <= 0) return;
    struct timespec ts = { .tv_sec = (time_t)(ms / 1000),
                           .tv_nsec = (long)((ms % 1000) * 1000000) };
    nanosleep(&ts, NULL);
}
