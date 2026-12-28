/* render.h — shared drawing helpers for the panel. */
#ifndef MP_RENDER_H
#define MP_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "theme.h"

#define RENDER_MODE_FILL    0
#define RENDER_MODE_FIT     1
#define RENDER_MODE_STRETCH 2

#define OPACITY_UNSET (-1)

static inline double opacity_to_alpha(int pct) {
    if (pct <= 0) return 0.0;
    if (pct >= 100) return 1.0;
    return (double)pct / 100.0;
}

/* Cubic ease-out curve in [0, 1] for opt-in micro-animations. */
static inline double anim_ease_out(double t) {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    double inv = 1.0 - t;
    return 1.0 - inv * inv * inv;
}

void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h,
                       double radius);
/* Stroke a rounded rectangle inset by half `line_width` so the stroke stays
 * inside (x, y, w, h) with crisp edges. */
void draw_rounded_rect_stroke(cairo_t *cr, double x, double y, double w, double h,
                              double radius, double line_width,
                              const char *color, int opacity);
void draw_text(cairo_t *cr, PangoLayout *layout, const char *text, int x,
               int y, int max_w, int line_h, const char *color, bool center);
/* Like draw_text(), with opt-in Pango markup (falls back to plain text on
 * invalid XML markup and always clears layout attributes afterward). */
void draw_text_ex(cairo_t *cr, PangoLayout *layout, const char *text, int x,
                  int y, int max_w, int line_h, const char *color, bool center,
                  bool markup);
/* Configure `layout` with plain text or validated Pango markup. Returns true
 * if markup was parsed and applied, false if plain text was set. */
bool render_set_text_markup(PangoLayout *layout, const char *text, bool markup);

/* Draw a compact rounded inline progress bar (frac clamped to 0..1). */
void draw_inline_progress(cairo_t *cr, double x, double y, double w, double h,
                          double frac, const char *color,
                          const char *track_color);

/* Draw a smooth antialiased sparkline (with optional translucent area fill).
 * Auto-scales min/max from `vals` when `max_v <= min_v`. */
void draw_sparkline(cairo_t *cr, double x, double y, double w, double h,
                    const double *vals, int n, double min_v, double max_v,
                    const char *color, bool fill);
bool parse_color(const char *str, double *r, double *g, double *b, double *a);
bool parse_color_rgba(const char *str, Rgba *out);
/* Parse a colour string and, when bg_opacity is in 0..100, override any
 * non-zero alpha channel with bg_opacity / 100.0. OPACITY_UNSET (< 0) leaves
 * the colour's own alpha intact; fully transparent colours stay transparent. */
bool parse_color_bg(const char *str, int bg_opacity,
                    double *r, double *g, double *b, double *a);
/* Draw a rounded background fill if `bg` is a valid colour with effective
 * alpha > 0 after applying `bg_opacity`. */
void draw_widget_bg(cairo_t *cr, const char *bg, int bg_opacity,
                    int x, int y, int w, int h, int radius);

/* Load an image file (PNG/JPEG/SVG via gdk-pixbuf) into a cairo ARGB32
 * surface of exactly target_w x target_h. Returns NULL on failure. */
cairo_surface_t *render_image_load(const char *path, int target_w, int target_h,
                                   int mode);

/* Load an encoded image (PNG/JPEG/WebP/SVG via GdkPixbufLoader) from an
 * in-memory byte buffer into a cairo ARGB32 surface of target_w x target_h.
 * Returns NULL on failure. */
cairo_surface_t *render_image_load_bytes(const unsigned char *data, size_t len,
                                         int target_w, int target_h, int mode);

/* Paint `sur` scaled to fit inside the box (x, y, w, h) preserving its aspect
 * ratio, centred in the box and clipped to it. Handles surfaces that are
 * larger or smaller than the slot (e.g. a 256x256 icon in a 16x16 slot). */
void render_icon_fit(cairo_t *cr, cairo_surface_t *sur, double x, double y,
                     double w, double h);

/* Convert a GdkPixbuf into a cairo surface (scaled to w x h when > 0). */
cairo_surface_t *render_pixbuf_surface(void *pixbuf, int w, int h);

long long render_now_ms(void);
long long render_wall_ms(void);
void render_sleep_ms(long long ms);

#endif
