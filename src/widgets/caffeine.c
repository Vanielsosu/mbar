/* caffeine.c — toggle idle/screensaver inhibition via the compositor. */

#include "log.h"
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "icon.h"
#include "render.h"
#include "widget_int.h"
#include "wayland.h"

/* Default icon file name (icons-path / bundled icons) and the Nerd Font
 * coffee glyph (nf-fa-coffee, U+F0F4) used when no icon file is found. */
#define CAFFEINE_DEFAULT_ICON "caffeine"
#define CAFFEINE_DEFAULT_GLYPH "\xEF\x83\xB4"

typedef struct {
    char icon[64];
    char glyph[64];
    char text[32];
    char fg[32];
    char active_fg[32];
    char bg[32];
    char active_bg[32];
    int padding;
    int spacing;
    int radius;
    int icon_size;
    bool show_text;
    bool active;
    bool applied;        /* inhibitor created on the current bar surface */
    bool supported;      /* compositor exposes zwp_idle_inhibit_manager_v1 */
    bool warned;         /* printed the unsupported warning once */
    /* Active pill inset (bar-level defaults, overridable per widget). */
    int pill_margin_x, pill_margin_y;
} CaffeineData;

/* Process-wide inhibition state: survives bar/config reloads so the caffeine
 * toggle does not silently switch off when bars are recreated. */
static bool g_caffeine_active;

static int cf_measure(Widget *w, int h) {
    (void)h;
    CaffeineData *d = w->data;
    if (w->upright)
        return bar_upright_row_height(bar_bcfg(w->bar));
    PangoLayout *layout = bar_layout(w->bar);
    int pw = 0;
    if (!d->show_text) {
        int isz = d->icon_size > 0 ? d->icon_size : 16;
        if (icon_named(d->icon, isz)) return isz + d->padding * 2;
        pango_layout_set_font_description(layout, bar_icon_font(w->bar));
        pango_layout_set_width(layout, -1);
        pango_layout_set_text(layout, d->glyph, -1);
        pango_layout_get_pixel_size(layout, &pw, NULL);
    } else {
        pango_layout_set_font_description(layout, bar_font(w->bar));
        pango_layout_set_width(layout, -1);
        pango_layout_set_text(layout, d->text, -1);
        pango_layout_get_pixel_size(layout, &pw, NULL);
    }
    return pw + d->padding * 2;
}

static void cf_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    CaffeineData *d = w->data;
    double r, g, b, a;

    /* Bars are created before their surface, so the inhibitor can only be
     * attached once drawing starts; do it here and re-sync across reloads. */
    if (d->active != g_caffeine_active) {
        d->active = g_caffeine_active;
        d->applied = false;
    }
    if (d->active && !d->applied) {
        d->applied = wayland_surface_set_idle_inhibit(bar_surface(w->bar), true);
    }

    /* Rounded background when active, or when bg has any alpha. */
    const char *fill_col = d->active ? d->active_bg : d->bg;
    if (parse_color_bg(fill_col, widget_eff_bg_opacity(w), &r, &g, &b, &a) &&
        a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        /* Pill geometry: the widget rect inset by the pill margins. */
        int pw = w->width - 2 * d->pill_margin_x;
        int ph = h - 2 * d->pill_margin_y;
        if (pw < 1) pw = 1;
        if (ph < 1) ph = 1;
        draw_rounded_rect(cr, x + d->pill_margin_x, y + d->pill_margin_y,
                          pw, ph, d->radius);
        cairo_fill(cr);
    }

    const char *fg = d->active ? d->active_fg : d->fg;
    if (!d->supported) fg = "#6a6a6a";

    PangoLayout *layout = bar_layout(w->bar);
    if (!d->show_text) {
        int isz = d->icon_size > 0 ? d->icon_size : 16;
        int ix = x + (w->width - isz) / 2;
        int iy = y + (h - isz) / 2;
        if (icon_draw(cr, d->icon, isz, ix, iy, fg)) return;
        pango_layout_set_font_description(layout, bar_icon_font(w->bar));
        pango_layout_set_width(layout, -1);
        pango_layout_set_text(layout, d->glyph, -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(layout, &tw, &th);
        if (parse_color(fg, &r, &g, &b, &a))
            cairo_set_source_rgba(cr, r, g, b, a);
        else
            cairo_set_source_rgba(cr, 0.85, 0.85, 0.85, 1.0);
        cairo_move_to(cr, x + (w->width - tw) / 2.0, y + (h - th) / 2.0);
        pango_cairo_show_layout(cr, layout);
        pango_layout_set_font_description(layout, bar_font(w->bar));
    } else {
        draw_text(cr, layout, d->text, x, y, w->width, h, fg, true);
    }
}

static bool cf_click(Widget *w, uint32_t button, int x, int y) {
    (void)x; (void)y;
    if (button != BTN_LEFT) return false;
    CaffeineData *d = w->data;
    if (!d->supported) {
        if (!d->warned) {
            d->warned = true;
            log_warn(
                    "caffeine: idle-inhibit not supported by compositor\n");
        }
        return false;
    }
    d->active = !d->active;
    g_caffeine_active = d->active;
    d->applied = wayland_surface_set_idle_inhibit(bar_surface(w->bar), d->active);
    bar_redraw(w->bar);
    return true;
}

static void cf_init(Widget *w) {
    CaffeineData *d = w->data;
    d->supported = wayland_has_idle_inhibit(bar_wl(w->bar));
    d->active = g_caffeine_active;
    d->applied = false;
}

static bool cf_tooltip(Widget *w, int x, int y, char *buf, size_t cap,
                       bool *is_markup) {
    (void)x; (void)y;
    if (!buf || cap == 0) return false;
    if (is_markup) *is_markup = false;
    CaffeineData *d = w ? w->data : NULL;
    if (!d) return false;
    bool active = (d->active != g_caffeine_active) ? g_caffeine_active : d->active;
    snprintf(buf, cap, "%s",
             active ? "Caffeine: Active (idle inhibit on)"
                    : "Caffeine: Inactive");
    return buf[0] != '\0';
}

static void cf_destroy(Widget *w) {
    CaffeineData *d = w->data;
    if (d && d->applied)
        wayland_surface_set_idle_inhibit(bar_surface(w->bar), false);
    free(w->data);
}

Widget *caffeine_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    CaffeineData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "caffeine");
    w->bar = bar;
    w->data = d;
    snprintf(d->icon, sizeof(d->icon), "%s",
             widget_opt_str(cfg, "caffeine", "icon", CAFFEINE_DEFAULT_ICON));
    snprintf(d->glyph, sizeof(d->glyph), "%s",
             widget_opt_str(cfg, "caffeine", "glyph", CAFFEINE_DEFAULT_GLYPH));
    snprintf(d->text, sizeof(d->text), "%s",
             widget_opt_str(cfg, "caffeine", "text", "caffeine"));
    d->show_text = widget_opt_bool(cfg, "caffeine", "show_text", false);
    d->padding = widget_opt_int(cfg, "caffeine", "padding", 6);
    d->spacing = widget_opt_int(cfg, "caffeine", "spacing", 4);
    d->radius = widget_opt_int(cfg, "caffeine", "radius", 4);
    d->icon_size = widget_opt_int(cfg, "caffeine", "icon_size", 16);
    if (d->icon_size < 8) d->icon_size = 8;
    if (d->icon_size > 64) d->icon_size = 64;
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "caffeine", "fg", "#ffffff"));
    snprintf(d->active_fg, sizeof(d->active_fg), "%s",
             widget_opt_str(cfg, "caffeine", "active_fg", "#1d1d1d"));
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "caffeine", "bg", "#00000000"));
    snprintf(d->active_bg, sizeof(d->active_bg), "%s",
             widget_opt_str(cfg, "caffeine", "active_bg", "#83e0f2"));
    {
        const BarCfg *bc = bar_bcfg(bar);
        d->pill_margin_x = widget_opt_int(cfg, "caffeine", "pill_margin_x",
                                          bc ? bc->pill_margin_x : 0);
        d->pill_margin_y = widget_opt_int(cfg, "caffeine", "pill_margin_y",
                                          bc ? bc->pill_margin_y : 0);
        if (d->pill_margin_x < 0) d->pill_margin_x = 0;
        if (d->pill_margin_x > 31) d->pill_margin_x = 31;
        if (d->pill_margin_y < 0) d->pill_margin_y = 0;
        if (d->pill_margin_y > 31) d->pill_margin_y = 31;
    }
    static const struct WidgetOps ops = {
        .init = cf_init,
        .measure = cf_measure,
        .draw = cf_draw,
        .click = cf_click,
        .tooltip = cf_tooltip,
        .destroy = cf_destroy,
    };
    w->ops = &ops;
    return w;
}
