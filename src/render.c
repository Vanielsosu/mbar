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
    if (!cr || w <= 0.0 || h <= 0.0) return;
    double r = radius;
    if (r < 0.0) r = 0.0;
    if (r > h / 2.0) r = h / 2.0;
    if (r > w / 2.0) r = w / 2.0;
    if (r == 0.0) {
        cairo_rectangle(cr, x, y, w, h);
        return;
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

void draw_rounded_rect_stroke(cairo_t *cr, double x, double y, double w, double h,
                              double radius, double line_width,
                              const char *color, int opacity) {
    if (!cr || !color || !color[0] || w <= 0.0 || h <= 0.0 || line_width <= 0.0)
        return;
    double r, g, b, a;
    if (!parse_color_bg(color, opacity, &r, &g, &b, &a) || a <= 0.0) return;
    double inset = line_width * 0.5;
    double iw = w - line_width;
    double ih = h - line_width;
    if (iw <= 0.0 || ih <= 0.0) return;
    double rad = radius - inset;
    if (rad < 0.0) rad = 0.0;
    cairo_save(cr);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_set_line_width(cr, line_width);
    draw_rounded_rect(cr, x + inset, y + inset, iw, ih, rad);
    cairo_stroke(cr);
    cairo_restore(cr);
}

/* ------------------------------------------------------------------ */
/* Colour parsing with O(1) generation-tagged Rgba cache              */
/* ------------------------------------------------------------------ */

#define COLOR_CACHE_SIZE    256u
#define COLOR_CACHE_MASK    (COLOR_CACHE_SIZE - 1u)
#define COLOR_CACHE_KEY_MAX 32u

typedef struct {
    char key[COLOR_CACHE_KEY_MAX];
    Rgba rgba;
    uint8_t key_len;
    bool valid;
    bool occupied;
} ColorCacheEntry;

static struct {
    uint64_t gen;
    uint32_t count;
    ColorCacheEntry entries[COLOR_CACHE_SIZE];
} g_color_cache;

static inline int render_hex_nibble(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex_rgba(const char *str, Rgba *out) {
    const char *s = str;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') s++;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    else return false;

    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;

    unsigned v[4] = { 0, 0, 0, 255 };
    if (len == 3 || len == 4) {
        for (size_t i = 0; i < len; i++) {
            int d = render_hex_nibble((unsigned char)s[i]);
            if (d < 0) return false;
            v[i] = (unsigned)(d * 17);
        }
    } else if (len == 6 || len == 8) {
        for (size_t i = 0; i < len; i += 2) {
            int hi = render_hex_nibble((unsigned char)s[i]);
            int lo = render_hex_nibble((unsigned char)s[i + 1]);
            if (hi < 0 || lo < 0) return false;
            v[i / 2] = (unsigned)((hi << 4) | lo);
        }
    } else {
        return false;
    }

    out->r = v[0] / 255.0;
    out->g = v[1] / 255.0;
    out->b = v[2] / 255.0;
    out->a = (len == 4 || len == 8) ? (v[3] / 255.0) : 1.0;
    return true;
}

bool parse_color_rgba(const char *str, Rgba *out) {
    if (!str || !str[0] || !out) return false;

    uint64_t gen = theme_generation();
    if (g_color_cache.gen != gen) {
        memset(g_color_cache.entries, 0, sizeof(g_color_cache.entries));
        g_color_cache.count = 0;
        g_color_cache.gen = gen;
    }

    uint32_t hash = 2166136261u;
    size_t len = 0;
    while (str[len] && len < COLOR_CACHE_KEY_MAX - 1u) {
        hash ^= (unsigned char)str[len];
        hash *= 16777619u;
        len++;
    }

    if (str[len] == '\0') {
        uint32_t idx = hash & COLOR_CACHE_MASK;
        for (uint32_t probe = 0; probe < COLOR_CACHE_SIZE; probe++) {
            ColorCacheEntry *e = &g_color_cache.entries[idx];
            if (!e->occupied) {
                Rgba parsed = { 0 };
                bool ok = theme_resolve_rgba(str, &parsed) ||
                          parse_hex_rgba(str, &parsed);
                if (g_color_cache.count >= (COLOR_CACHE_SIZE * 3u) / 4u) {
                    memset(g_color_cache.entries, 0,
                           sizeof(g_color_cache.entries));
                    g_color_cache.count = 0;
                    e = &g_color_cache.entries[hash & COLOR_CACHE_MASK];
                }
                memcpy(e->key, str, len + 1);
                e->key_len = (uint8_t)len;
                e->rgba = parsed;
                e->valid = ok;
                e->occupied = true;
                g_color_cache.count++;
                if (ok) *out = parsed;
                return ok;
            }
            if (e->key_len == len && memcmp(e->key, str, len) == 0) {
                if (e->valid) *out = e->rgba;
                return e->valid;
            }
            idx = (idx + 1u) & COLOR_CACHE_MASK;
        }
    }

    Rgba parsed = { 0 };
    bool ok = theme_resolve_rgba(str, &parsed) ||
              parse_hex_rgba(str, &parsed);
    if (ok) *out = parsed;
    return ok;
}

bool parse_color(const char *str, double *r, double *g, double *b, double *a) {
    Rgba c;
    if (!parse_color_rgba(str, &c)) return false;
    if (r) *r = c.r;
    if (g) *g = c.g;
    if (b) *b = c.b;
    if (a) *a = c.a;
    return true;
}

bool parse_color_bg(const char *str, int bg_opacity,
                    double *r, double *g, double *b, double *a) {
    Rgba c;
    if (!parse_color_rgba(str, &c)) return false;
    if (bg_opacity >= 0 && c.a > 0.0)
        c.a = opacity_to_alpha(bg_opacity);
    if (r) *r = c.r;
    if (g) *g = c.g;
    if (b) *b = c.b;
    if (a) *a = c.a;
    return true;
}

void draw_widget_bg(cairo_t *cr, const char *bg, int bg_opacity,
                    int x, int y, int w, int h, int radius) {
    if (!cr || !bg || !bg[0] || w <= 0 || h <= 0) return;
    double r, g, b, a;
    if (!parse_color_bg(bg, bg_opacity, &r, &g, &b, &a) || a <= 0.0) return;
    if (radius < 0) radius = 0;
    cairo_set_source_rgba(cr, r, g, b, a);
    draw_rounded_rect(cr, x, y, w, h, radius);
    cairo_fill(cr);
}

bool render_set_text_markup(PangoLayout *layout, const char *text, bool markup) {
    if (!layout) return false;
    if (!text) text = "";
    pango_layout_set_attributes(layout, NULL);
    if (markup && text[0] &&
        pango_parse_markup(text, -1, 0, NULL, NULL, NULL, NULL)) {
        pango_layout_set_markup(layout, text, -1);
        return true;
    }
    pango_layout_set_text(layout, text, -1);
    return false;
}

void draw_text_ex(cairo_t *cr, PangoLayout *layout, const char *text, int x,
                  int y, int max_w, int line_h, const char *color, bool center,
                  bool markup) {
    if (!cr || !layout || !text) return;
    bool used_markup = render_set_text_markup(layout, text, markup);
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

    Rgba c;
    if (parse_color_rgba(color, &c))
        cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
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
    if (used_markup) pango_layout_set_attributes(layout, NULL);
}

void draw_text(cairo_t *cr, PangoLayout *layout, const char *text, int x,
               int y, int max_w, int line_h, const char *color, bool center) {
    draw_text_ex(cr, layout, text, x, y, max_w, line_h, color, center, false);
}

void draw_inline_progress(cairo_t *cr, double x, double y, double w, double h,
                          double frac, const char *color,
                          const char *track_color) {
    if (!cr || w <= 2.0 || h <= 1.0) return;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    double rad = h * 0.5;
    Rgba tc;
    if (!track_color || !track_color[0] || !parse_color_rgba(track_color, &tc)) {
        if (!parse_color_rgba("@dd_track", &tc)) {
            tc = (Rgba){ 1.0, 1.0, 1.0, 0.16 };
        }
    }
    cairo_set_source_rgba(cr, tc.r, tc.g, tc.b, tc.a);
    draw_rounded_rect(cr, x, y, w, h, rad);
    cairo_fill(cr);

    double fw = w * frac;
    if (fw > 0.5) {
        Rgba fc;
        if (!color || !color[0] || !parse_color_rgba(color, &fc)) {
            if (!parse_color_rgba("@accent", &fc)) {
                fc = (Rgba){ 0.51, 0.88, 0.95, 1.0 };
            }
        }
        cairo_set_source_rgba(cr, fc.r, fc.g, fc.b, fc.a);
        draw_rounded_rect(cr, x, y, fw, h, rad);
        cairo_fill(cr);
    }
}

void draw_sparkline(cairo_t *cr, double x, double y, double w, double h,
                    const double *vals, int n, double min_v, double max_v,
                    const char *color, bool fill) {
    if (!cr || !vals || n <= 0 || w <= 2.0 || h <= 2.0) return;

    double lo = min_v, hi = max_v;
    if (hi <= lo) {
        lo = vals[0];
        hi = vals[0];
        for (int i = 1; i < n; i++) {
            if (vals[i] < lo) lo = vals[i];
            if (vals[i] > hi) hi = vals[i];
        }
        if (hi <= lo) {
            lo = 0.0;
            hi = (hi > 0.0) ? hi : 1.0;
        }
    }
    double range = hi - lo;
    if (range <= 0.0) range = 1.0;

    Rgba c;
    if (!color || !color[0] || !parse_color_rgba(color, &c)) {
        if (!parse_color_rgba("@accent", &c)) {
            c = (Rgba){ 0.51, 0.88, 0.95, 1.0 };
        }
    }

    double pad_y = 1.0;
    double usable_h = h - 2.0 * pad_y;
    if (usable_h < 1.0) usable_h = 1.0;

    cairo_save(cr);
    cairo_rectangle(cr, x, y, w, h);
    cairo_clip(cr);

    if (n == 1) {
        double t = (vals[0] - lo) / range;
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        double py = y + pad_y + (1.0 - t) * usable_h;
        cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
        cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, x, py);
        cairo_line_to(cr, x + w, py);
        cairo_stroke(cr);
        cairo_restore(cr);
        return;
    }

    double step = w / (double)(n - 1);
    if (fill) {
        cairo_new_path(cr);
        for (int i = 0; i < n; i++) {
            double t = (vals[i] - lo) / range;
            if (t < 0.0) t = 0.0;
            if (t > 1.0) t = 1.0;
            double px = x + (double)i * step;
            double py = y + pad_y + (1.0 - t) * usable_h;
            if (i == 0) cairo_move_to(cr, px, py);
            else        cairo_line_to(cr, px, py);
        }
        cairo_line_to(cr, x + w, y + h);
        cairo_line_to(cr, x, y + h);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a * 0.22);
        cairo_fill(cr);
    }

    cairo_new_path(cr);
    for (int i = 0; i < n; i++) {
        double t = (vals[i] - lo) / range;
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        double px = x + (double)i * step;
        double py = y + pad_y + (1.0 - t) * usable_h;
        if (i == 0) cairo_move_to(cr, px, py);
        else        cairo_line_to(cr, px, py);
    }
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
    cairo_set_line_width(cr, 1.5);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_stroke(cr);
    cairo_restore(cr);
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

static void pixbuf_blit_to_surface(GdkPixbuf *pb, cairo_surface_t *sur,
                                   int src_x, int src_y,
                                   int dst_x, int dst_y,
                                   int copy_w, int copy_h) {
    int nch = gdk_pixbuf_get_n_channels(pb);
    if (nch <= 0 || copy_w <= 0 || copy_h <= 0) return;
    int src_stride = gdk_pixbuf_get_rowstride(pb);
    const guchar *px = gdk_pixbuf_get_pixels(pb);
    unsigned char *dst_base = cairo_image_surface_get_data(sur);
    int dst_stride = cairo_image_surface_get_stride(sur);

    for (int yy = 0; yy < copy_h; yy++) {
        const guchar *row = px + (size_t)(src_y + yy) * (size_t)src_stride
                               + (size_t)src_x * (size_t)nch;
        unsigned char *dst = dst_base + (size_t)(dst_y + yy) * (size_t)dst_stride
                                      + (size_t)dst_x * 4;
        if (nch == 3) {
            for (int xx = 0; xx < copy_w; xx++) {
                dst[xx * 4 + 0] = row[xx * 3 + 2];
                dst[xx * 4 + 1] = row[xx * 3 + 1];
                dst[xx * 4 + 2] = row[xx * 3 + 0];
                dst[xx * 4 + 3] = 255;
            }
        } else if (nch == 4) {
            for (int xx = 0; xx < copy_w; xx++) {
                unsigned char R = row[xx * 4 + 0];
                unsigned char G = row[xx * 4 + 1];
                unsigned char B = row[xx * 4 + 2];
                unsigned char A = row[xx * 4 + 3];
                dst[xx * 4 + 0] = (unsigned char)((unsigned)B * A / 255);
                dst[xx * 4 + 1] = (unsigned char)((unsigned)G * A / 255);
                dst[xx * 4 + 2] = (unsigned char)((unsigned)R * A / 255);
                dst[xx * 4 + 3] = A;
            }
        } else {
            for (int xx = 0; xx < copy_w; xx++) {
                unsigned char R = row[xx * nch + 0];
                unsigned char G = nch > 1 ? row[xx * nch + 1] : R;
                unsigned char B = nch > 2 ? row[xx * nch + 2] : R;
                unsigned char A = nch > 3 ? row[xx * nch + 3] : 255;
                dst[xx * 4 + 0] = (unsigned char)((unsigned)B * A / 255);
                dst[xx * 4 + 1] = (unsigned char)((unsigned)G * A / 255);
                dst[xx * 4 + 2] = (unsigned char)((unsigned)R * A / 255);
                dst[xx * 4 + 3] = A;
            }
        }
    }
    cairo_surface_mark_dirty(sur);
}

static cairo_surface_t *pixbuf_to_surface(GdkPixbuf *pb) {
    int sw = gdk_pixbuf_get_width(pb);
    int sh = gdk_pixbuf_get_height(pb);
    if (sw <= 0 || sh <= 0) return NULL;

    cairo_surface_t *sur = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sw, sh);
    if (cairo_surface_status(sur) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(sur);
        return NULL;
    }
    pixbuf_blit_to_surface(pb, sur, 0, 0, 0, 0, sw, sh);
    return sur;
}

static cairo_surface_t *scale_surface(cairo_surface_t *tmp, int sw, int sh,
                                      int tw, int th, int mode) {
    if (!tmp) return NULL;
    if (sw <= 0 || sh <= 0 || tw <= 0 || th <= 0) {
        cairo_surface_destroy(tmp);
        return NULL;
    }
    if (sw == tw && sh == th && mode != RENDER_MODE_FIT) return tmp;
    cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, tw, th);
    if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(out);
        cairo_surface_destroy(tmp);
        return NULL;
    }
    cairo_t *cr = cairo_create(out);
    double sx = (double)tw / sw;
    double sy = (double)th / sh;
    if (mode == RENDER_MODE_FILL) {
        double s = sx > sy ? sx : sy;
        cairo_translate(cr, (tw - sw * s) / 2.0, (th - sh * s) / 2.0);
        cairo_scale(cr, s, s);
    } else if (mode == RENDER_MODE_FIT) {
        double s = sx < sy ? sx : sy;
        cairo_translate(cr, (tw - sw * s) / 2.0, (th - sh * s) / 2.0);
        cairo_scale(cr, s, s);
    } else {
        cairo_scale(cr, sx, sy);
    }
    cairo_set_source_surface(cr, tmp, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
    cairo_surface_flush(out);
    return out;
}

cairo_surface_t *render_image_load(const char *path, int target_w, int target_h,
                                   int mode) {
    if (!path || target_w <= 0 || target_h <= 0) return NULL;

    GError *err = NULL;
    GdkPixbuf *pb = NULL;
    int cover_w = 0, cover_h = 0;

    if (mode == RENDER_MODE_FILL) {
        gint orig_w = 0, orig_h = 0;
        if (gdk_pixbuf_get_file_info(path, &orig_w, &orig_h) != NULL &&
            orig_w > 0 && orig_h > 0) {
            double sx = (double)target_w / (double)orig_w;
            double sy = (double)target_h / (double)orig_h;
            double scale = sx > sy ? sx : sy;
            double cw_d = ceil((double)orig_w * scale);
            double ch_d = ceil((double)orig_h * scale);
            if (cw_d >= 1.0 && ch_d >= 1.0 &&
                cw_d <= 32768.0 && ch_d <= 32768.0) {
                cover_w = (int)cw_d;
                cover_h = (int)ch_d;
                if (cover_w < target_w) cover_w = target_w;
                if (cover_h < target_h) cover_h = target_h;
                pb = gdk_pixbuf_new_from_file_at_scale(path, cover_w, cover_h,
                                                       TRUE, &err);
            }
        }
        if (!pb && !err)
            pb = gdk_pixbuf_new_from_file(path, &err);
    } else if (mode == RENDER_MODE_FIT) {
        pb = gdk_pixbuf_new_from_file_at_scale(path, target_w, target_h,
                                               TRUE, &err);
    } else { /* RENDER_MODE_STRETCH */
        pb = gdk_pixbuf_new_from_file_at_scale(path, target_w, target_h,
                                               FALSE, &err);
    }

    if (!pb) {
        if (err) { log_warn("render: %s: %s\n", path, err->message); g_error_free(err); }
        return NULL;
    }

    int sw = gdk_pixbuf_get_width(pb);
    int sh = gdk_pixbuf_get_height(pb);
    if (sw <= 0 || sh <= 0) {
        g_object_unref(pb);
        return NULL;
    }

    /* Direct conversion into the final target-sized Cairo surface without a
     * full-resolution intermediate surface or redundant Cairo scaling pass. */
    if (mode == RENDER_MODE_FILL) {
        if (cover_w > 0 && cover_h > 0 &&
            sw >= target_w && sh >= target_h &&
            sw <= cover_w + 1 && sh <= cover_h + 1) {
            cairo_surface_t *out =
                cairo_image_surface_create(CAIRO_FORMAT_ARGB32, target_w, target_h);
            if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
                cairo_surface_destroy(out);
                g_object_unref(pb);
                return NULL;
            }
            int src_x = (sw - target_w) / 2;
            int src_y = (sh - target_h) / 2;
            pixbuf_blit_to_surface(pb, out, src_x, src_y, 0, 0, target_w, target_h);
            g_object_unref(pb);
            return out;
        }
    } else if (mode == RENDER_MODE_FIT) {
        if (sw == target_w && sh == target_h) {
            cairo_surface_t *out = pixbuf_to_surface(pb);
            g_object_unref(pb);
            return out;
        }
        if (sw <= target_w && sh <= target_h) {
            cairo_surface_t *out =
                cairo_image_surface_create(CAIRO_FORMAT_ARGB32, target_w, target_h);
            if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
                cairo_surface_destroy(out);
                g_object_unref(pb);
                return NULL;
            }
            int dst_x = (target_w - sw) / 2;
            int dst_y = (target_h - sh) / 2;
            pixbuf_blit_to_surface(pb, out, 0, 0, dst_x, dst_y, sw, sh);
            g_object_unref(pb);
            return out;
        }
    } else { /* RENDER_MODE_STRETCH */
        if (sw == target_w && sh == target_h) {
            cairo_surface_t *out = pixbuf_to_surface(pb);
            g_object_unref(pb);
            return out;
        }
    }

    /* Fallback when file info was unavailable or a loader ignored scale. */
    cairo_surface_t *tmp = pixbuf_to_surface(pb);
    g_object_unref(pb);
    return scale_surface(tmp, sw, sh, target_w, target_h, mode);
}

cairo_surface_t *render_image_load_bytes(const unsigned char *data, size_t len,
                                         int target_w, int target_h, int mode) {
    if (!data || len == 0 || target_w <= 0 || target_h <= 0) return NULL;

    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    if (!loader) return NULL;

    GError *err = NULL;
    if (!gdk_pixbuf_loader_write(loader, (const guchar *)data, (gsize)len, &err)) {
        if (err) {
            log_warn("render: inline image write failed: %s\n", err->message);
            g_error_free(err);
        }
        gdk_pixbuf_loader_close(loader, NULL);
        g_object_unref(loader);
        return NULL;
    }
    if (!gdk_pixbuf_loader_close(loader, &err)) {
        if (err) {
            log_warn("render: inline image close failed: %s\n", err->message);
            g_error_free(err);
        }
        g_object_unref(loader);
        return NULL;
    }

    GdkPixbuf *pb = gdk_pixbuf_loader_get_pixbuf(loader);
    if (!pb) {
        log_warn("render: inline image produced no pixbuf\n");
        g_object_unref(loader);
        return NULL;
    }
    g_object_ref(pb);
    g_object_unref(loader);

    int sw = gdk_pixbuf_get_width(pb);
    int sh = gdk_pixbuf_get_height(pb);
    if (sw <= 0 || sh <= 0) {
        g_object_unref(pb);
        return NULL;
    }

    cairo_surface_t *tmp = pixbuf_to_surface(pb);
    g_object_unref(pb);
    return scale_surface(tmp, sw, sh, target_w, target_h, mode);
}

cairo_surface_t *render_pixbuf_surface(void *pixbuf_ptr, int w, int h) {
    GdkPixbuf *pb = pixbuf_ptr;
    if (!pb) return NULL;
    int sw = gdk_pixbuf_get_width(pb);
    int sh = gdk_pixbuf_get_height(pb);
    cairo_surface_t *tmp = pixbuf_to_surface(pb);
    if (w > 0 && h > 0)
        return scale_surface(tmp, sw, sh, w, h, RENDER_MODE_FILL);
    return tmp;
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
