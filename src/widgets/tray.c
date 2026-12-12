/* tray.c widget — StatusNotifierItem icons. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"
#include "tray.h"
#include "widget_int.h"

typedef struct {
    int padding;
    int spacing;
    int icon_size;
} TrayWidgetData;

static int tw_measure(Widget *w, int h) {
    (void)h;
    TrayWidgetData *d = w->data;
    int n = tray_item_count();
    if (n <= 0) return 0;
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    return n * sz + (n - 1) * d->spacing + d->padding * 2;
}

static void draw_fallback(cairo_t *cr, int x, int y, int sz, const char *title) {
    double r, g, b, a;
    if (parse_color("#4a4a4a", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, sz, sz, 4);
        cairo_fill(cr);
    }
    char ch[2] = { title && title[0] ? title[0] : '?', 0 };
    cairo_surface_t *sur = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sz, sz);
    cairo_t *c = cairo_create(sur);
    PangoLayout *l = pango_cairo_create_layout(c);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_size(fd, (int)(sz * 0.6 * PANGO_SCALE));
    pango_layout_set_font_description(l, fd);
    pango_layout_set_text(l, ch, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(l, &pw, &ph);
    cairo_set_source_rgba(c, 0.9, 0.9, 0.9, 1.0);
    cairo_move_to(c, (sz - pw) / 2.0, (sz - ph) / 2.0);
    pango_cairo_show_layout(c, l);
    pango_font_description_free(fd);
    g_object_unref(l);
    cairo_destroy(c);
    cairo_surface_flush(sur);
    cairo_set_source_surface(cr, sur, x, y);
    cairo_paint(cr);
    cairo_surface_destroy(sur);
}

static void tw_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    TrayWidgetData *d = w->data;
    int n = tray_item_count();
    if (n <= 0) return;
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    int cx = x + d->padding;
    int cy = y + (h - sz) / 2;
    for (int i = 0; i < n; i++) {
        cairo_surface_t *icon = tray_item_icon(i, sz);
        if (icon) {
            cairo_set_source_surface(cr, icon, cx, cy);
            cairo_paint(cr);
        } else {
            draw_fallback(cr, cx, cy, sz, tray_item_title(i));
        }
        cx += sz + d->spacing;
    }
}

static bool tw_click(Widget *w, uint32_t button, int x, int y) {
    (void)y;
    TrayWidgetData *d = w->data;
    int n = tray_item_count();
    if (n <= 0) return false;
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    int idx = (x - d->padding) / (sz + d->spacing);
    if (idx < 0 || idx >= n) return false;
    if (button == BTN_LEFT) tray_item_activate(idx);
    else if (button == BTN_RIGHT) tray_item_menu(idx);
    else return false;
    return true;
}

static void tw_destroy(Widget *w) { free(w->data); }

Widget *tray_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    TrayWidgetData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "tray");
    w->bar = bar;
    w->data = d;
    d->padding = widget_opt_int(cfg, "tray", "padding", 6);
    d->spacing = widget_opt_int(cfg, "tray", "spacing", 8);
    d->icon_size = widget_opt_int(cfg, "tray", "icon_size", 16);
    static const struct WidgetOps ops = {
        .measure = tw_measure,
        .draw = tw_draw,
        .click = tw_click,
        .destroy = tw_destroy,
    };
    w->ops = &ops;
    return w;
}
