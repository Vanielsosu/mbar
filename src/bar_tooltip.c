/* bar_tooltip.c — lightweight layer-shell hover tooltips for bar widgets.
 *
 * Uses a dedicated non-interactive overlay surface (`ns = "mbar-tooltip"`,
 * `keyboard = false`) armed after [general] tooltip_delay_ms when hovering a
 * widget that implements WidgetOps.tooltip(). Suppressed whenever any
 * drop-down is open or a pointer button grab is active. */

#include "bar_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"
#include "wayland.h"

#define TIP_PAD_X    10
#define TIP_PAD_Y     6
#define TIP_RADIUS    8
#define TIP_MAX_W   360
#define TIP_MAX_H   240

static void tip_measure(Bar *bar, const char *text, bool markup,
                        int *out_w, int *out_h) {
    int w = 0, h = 0;
    PangoLayout *layout = bar->tip.layout ? bar->tip.layout : bar->layout;
    if (layout && text && text[0]) {
        if (bar->font)
            pango_layout_set_font_description(layout, bar->font);
        pango_layout_set_width(layout, (TIP_MAX_W - TIP_PAD_X * 2) * PANGO_SCALE);
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
        render_set_text_markup(layout, text, markup);
        pango_layout_get_pixel_size(layout, &w, &h);
        pango_layout_set_attributes(layout, NULL);
        pango_layout_set_width(layout, -1);
    }
    w += TIP_PAD_X * 2;
    h += TIP_PAD_Y * 2;
    if (w < 32) w = 32;
    if (h < 24) h = 24;
    if (w > TIP_MAX_W) w = TIP_MAX_W;
    if (h > TIP_MAX_H) h = TIP_MAX_H;
    *out_w = w;
    *out_h = h;
}

static void tip_render(Bar *bar) {
    if (!bar || !bar->tip.open || !bar->tip.configured ||
        !bar->tip.cr || !bar->tip.cs || !bar->tip.surface)
        return;
    if (cairo_surface_status(bar->tip.cs) != CAIRO_STATUS_SUCCESS) return;
    if (cairo_image_surface_get_width(bar->tip.cs) != bar->tip.w ||
        cairo_image_surface_get_height(bar->tip.cs) != bar->tip.h)
        return;

    if (bar->tip.anim_open) {
        long long now = render_now_ms();
        if (bar->tip.anim_start == 0) bar->tip.anim_start = now;
        int dur = (bar->cfg && bar->cfg->animation_ms >= 50)
                      ? bar->cfg->animation_ms : 150;
        double t = (double)(now - bar->tip.anim_start) / (double)dur;
        if (t >= 1.0) {
            bar->tip.anim_alpha = 1.0;
            bar->tip.anim_open = false;
        } else {
            bar->tip.anim_alpha = 0.2 + 0.8 * anim_ease_out(t);
        }
    }

    int w = bar->tip.w;
    int h = bar->tip.h;
    cairo_t *cr = bar->tip.cr;
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    double eff_alpha = bar->tip.anim_alpha;
    if (bar->cfg) {
        int op = config_dropdown_opacity(bar->cfg, &bar->bcfg, OPACITY_UNSET);
        eff_alpha *= opacity_to_alpha(op);
    }
    bool use_group = eff_alpha < 0.999;
    if (eff_alpha > 0.001) {
        if (use_group) cairo_push_group(cr);

        int bg_op = bar->cfg
                        ? config_dropdown_bg_opacity(bar->cfg, &bar->bcfg,
                                                     OPACITY_UNSET)
                        : OPACITY_UNSET;
        double r, g, b, a;
        if (parse_color_bg("@dd_bg", bg_op, &r, &g, &b, &a) && a > 0.0) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, 0.5, 0.5, w - 1.0, h - 1.0, TIP_RADIUS);
            cairo_fill(cr);
        }
        if (bg_op != 0) {
            draw_rounded_rect_stroke(cr, 0, 0, w, h, TIP_RADIUS, 1.0,
                                     "@card_border", OPACITY_UNSET);
        }

        if (bar->tip.layout && bar->tip.text[0]) {
            if (bar->font)
                pango_layout_set_font_description(bar->tip.layout, bar->font);
            pango_layout_set_width(bar->tip.layout,
                                   (w - TIP_PAD_X * 2) * PANGO_SCALE);
            pango_layout_set_wrap(bar->tip.layout, PANGO_WRAP_WORD_CHAR);
            pango_layout_set_ellipsize(bar->tip.layout, PANGO_ELLIPSIZE_END);
            render_set_text_markup(bar->tip.layout, bar->tip.text,
                                   bar->tip.markup);
            double tr = 0.93, tg = 0.93, tb = 0.93, ta = 1.0;
            parse_color("@dd_text", &tr, &tg, &tb, &ta);
            cairo_set_source_rgba(cr, tr, tg, tb, ta);
            cairo_move_to(cr, TIP_PAD_X, TIP_PAD_Y);
            pango_cairo_show_layout(cr, bar->tip.layout);
            pango_layout_set_attributes(bar->tip.layout, NULL);
            pango_layout_set_width(bar->tip.layout, -1);
        }

        if (use_group) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, eff_alpha);
        }
    }
    cairo_restore(cr);
    cairo_surface_flush(bar->tip.cs);

    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(bar->tip.surface,
                                                    (uint32_t)w, (uint32_t)h,
                                                    &pixels, &stride);
    if (!buf || !pixels) {
        bar->tip.dirty = true;
        return;
    }
    unsigned char *src = cairo_image_surface_get_data(bar->tip.cs);
    int src_stride = cairo_image_surface_get_stride(bar->tip.cs);
    if (!src || src_stride <= 0) return;
    if (stride == src_stride && stride == w * 4) {
        memcpy(pixels, src, (size_t)h * (size_t)stride);
    } else {
        for (int y = 0; y < h; y++)
            memcpy((unsigned char *)pixels + (size_t)y * (size_t)stride,
                   src + (size_t)y * (size_t)src_stride, (size_t)w * 4);
    }
    bar->tip.dirty = bar->tip.anim_open;
    wayland_surface_commit(bar->tip.surface, buf);
}

static void tip_configure(WlSurface *s, int32_t w, int32_t h, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (w <= 0 || h <= 0) return;
    bool same = (bar->tip.cs != NULL && bar->tip.cr != NULL &&
                 bar->tip.layout != NULL &&
                 cairo_image_surface_get_width(bar->tip.cs) == w &&
                 cairo_image_surface_get_height(bar->tip.cs) == h);
    bar->tip.w = w;
    bar->tip.h = h;
    if (!same) {
        if (bar->tip.cs) cairo_surface_destroy(bar->tip.cs);
        if (bar->tip.cr) cairo_destroy(bar->tip.cr);
        if (bar->tip.layout) g_object_unref(bar->tip.layout);
        bar->tip.cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        if (cairo_surface_status(bar->tip.cs) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(bar->tip.cs);
            bar->tip.cs = NULL;
            bar->tip.cr = NULL;
            bar->tip.layout = NULL;
            bar->tip.configured = false;
            return;
        }
        bar->tip.cr = cairo_create(bar->tip.cs);
        cairo_font_options_t *fo = cairo_font_options_create();
        cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
        cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
        cairo_set_font_options(bar->tip.cr, fo);
        cairo_font_options_destroy(fo);
        bar->tip.layout = pango_cairo_create_layout(bar->tip.cr);
        if (bar->tip.layout && bar->font)
            pango_layout_set_font_description(bar->tip.layout, bar->font);
    }
    bar->tip.configured = true;
    bar->tip.dirty = true;
    tip_render(bar);
}

static void tip_open(Bar *bar, const char *text, bool markup) {
    if (!bar || !text || !text[0]) return;
    snprintf(bar->tip.text, sizeof(bar->tip.text), "%s", text);
    bar->tip.markup = markup;

    int w = 0, h = 0;
    tip_measure(bar, bar->tip.text, bar->tip.markup, &w, &h);
    BarDropdownPlace p = bar_dropdown_place_margined(bar->bcfg.position,
                                                     bar->width, bar->height,
                                                     bar->bcfg.margin_x,
                                                     bar->bcfg.margin_y,
                                                     bar->bcfg.exclusive,
                                                     bar->tip.anchor_x, w, h);
    if (p.w <= 0 || p.h <= 0) return;

    bool freshly_opened = !bar->tip.open;
    if (freshly_opened && bar->cfg && bar->cfg->animations) {
        bar->tip.anim_open = true;
        bar->tip.anim_start = 0;
        bar->tip.anim_alpha = 0.0;
    } else if (freshly_opened) {
        bar->tip.anim_open = false;
        bar->tip.anim_start = 0;
        bar->tip.anim_alpha = 1.0;
    }

    if (!bar->tip.surface) {
        bar->tip.configured = false;
        WlSurfaceCfg sc = {
            .ns = "mbar-tooltip",
            .output = bar->output_name,
            .layer = 3,
            .anchor_top = p.anchor_top,
            .anchor_x = p.anchor_x,
            .full_width = false,
            .full_height = false,
            .width = p.w,
            .height = p.h,
            .exclusive = 0,
            .margin_x = p.margin_x,
            .margin_y = p.margin_y,
            .keyboard = false,
        };
        WlCallbacks cb = {
            .configure = tip_configure,
            .ud = bar,
        };
        bar->tip.surface = wayland_surface_create(bar->wl, &sc, &cb);
        if (!bar->tip.surface) return;
    } else if (bar->tip.configured &&
               wayland_surface_width(bar->tip.surface) == p.w &&
               wayland_surface_height(bar->tip.surface) == p.h) {
        wayland_surface_set_margin(bar->tip.surface, p.margin_x, p.margin_y);
    } else {
        bar->tip.configured = false;
        wayland_surface_set_geometry(bar->tip.surface, p.margin_x, p.margin_y,
                                     p.w, p.h);
    }
    bar->tip.open = true;
    bar->tip.dirty = true;
}

void bar_tip_hide(Bar *bar) {
    if (!bar) return;
    bar->tip.show_at = 0;
    bar->tip.owner = NULL;
    bar->tip.dirty = false;
    bar->tip.anim_open = false;
    bar->tip.anim_start = 0;
    bar->tip.anim_alpha = 1.0;
    if (!bar->tip.open && !bar->tip.surface) return;
    bar->tip.open = false;
    bar->tip.configured = false;
    bar->tip.text[0] = '\0';
    if (bar->tip.surface) {
        wayland_surface_destroy(bar->tip.surface);
        bar->tip.surface = NULL;
    }
}

void bar_tip_arm(Bar *bar, Widget *w, int anchor_x, int wx, int wy,
                 long long now_ms) {
    if (!bar) return;
    int delay = bar->cfg ? bar->cfg->tooltip_delay_ms : 0;
    if (delay <= 0 || bar->dd.open || bar->grab_widget || !w || !w->ops ||
        !w->ops->tooltip) {
        bar_tip_hide(bar);
        return;
    }

    if (bar->tip.open && bar->tip.owner == w) {
        /* Update open tooltip dynamically (e.g. moving across tray/taskbar icons). */
        char buf[1024] = {0};
        bool markup = false;
        if (!w->ops->tooltip(w, wx, wy, buf, sizeof(buf), &markup) || !buf[0]) {
            bar_tip_hide(bar);
            return;
        }
        bar->tip.local_x = wx;
        bar->tip.local_y = wy;
        if (strcmp(buf, bar->tip.text) != 0 || markup != bar->tip.markup ||
            abs(anchor_x - bar->tip.anchor_x) > 16) {
            bar->tip.anchor_x = anchor_x;
            tip_open(bar, buf, markup);
        }
        return;
    }

    if (bar->tip.open && bar->tip.owner != w)
        bar_tip_hide(bar);

    bool same_pending = (bar->tip.owner == w && bar->tip.show_at > 0);
    bar->tip.owner = w;
    bar->tip.anchor_x = anchor_x;
    bar->tip.local_x = wx;
    bar->tip.local_y = wy;
    if (!same_pending)
        bar->tip.show_at = now_ms + delay;
}

void bar_tip_tick(Bar *bar, long long now_ms) {
    if (!bar) return;
    if (bar->dd.open || bar->grab_widget) {
        if (bar->tip.open || bar->tip.show_at) bar_tip_hide(bar);
        return;
    }
    if (bar->tip.show_at > 0 && now_ms >= bar->tip.show_at) {
        bar->tip.show_at = 0;
        Widget *w = bar->tip.owner;
        if (!w || w != bar->hover || !w->ops || !w->ops->tooltip) return;
        char buf[1024] = {0};
        bool markup = false;
        if (w->ops->tooltip(w, bar->tip.local_x, bar->tip.local_y,
                            buf, sizeof(buf), &markup) && buf[0]) {
            tip_open(bar, buf, markup);
        }
    }
    if (bar->tip.open && bar->tip.anim_open)
        bar->tip.dirty = true;
}

void bar_tip_draw_if_dirty(Bar *bar) {
    if (!bar || !bar->tip.open || !bar->tip.configured || !bar->tip.dirty)
        return;
    tip_render(bar);
}

long long bar_tip_next_deadline(const Bar *bar, long long now_ms) {
    if (!bar) return 0;
    if (bar->tip.show_at > 0) return bar->tip.show_at;
    if (bar->tip.open && bar->tip.anim_open) return now_ms + 16;
    return 0;
}

void bar_tip_destroy(Bar *bar) {
    if (!bar) return;
    bar_tip_hide(bar);
    if (bar->tip.cs) cairo_surface_destroy(bar->tip.cs);
    if (bar->tip.cr) cairo_destroy(bar->tip.cr);
    if (bar->tip.layout) g_object_unref(bar->tip.layout);
    bar->tip.cs = NULL;
    bar->tip.cr = NULL;
    bar->tip.layout = NULL;
}
