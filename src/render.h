/* render.h — shared drawing helpers for the panel. */
#ifndef MP_RENDER_H
#define MP_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#define RENDER_MODE_FILL    0
#define RENDER_MODE_FIT     1
#define RENDER_MODE_STRETCH 2

void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h,
                       double radius);
void draw_text(cairo_t *cr, PangoLayout *layout, const char *text, int x,
               int y, int max_w, int line_h, const char *color, bool center);
bool parse_color(const char *str, double *r, double *g, double *b, double *a);

/* Load an image file (PNG/JPEG/SVG via gdk-pixbuf) into a cairo ARGB32
 * surface of exactly target_w x target_h. Returns NULL on failure. */
cairo_surface_t *render_image_load(const char *path, int target_w, int target_h,
                                   int mode);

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
