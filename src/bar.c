/* bar.c — one layer-shell bar per (BarCfg, output) with widget layout,
 * state refresh, pointer routing and drop-down popups. */

#include "log.h"
#include "bar.h"

#include <linux/input.h>
#include <wayland-client-protocol.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "render.h"
#include "wayland.h"
#include "widget.h"
#include "widgets/keyboard.h"
#include "widgets/widget_int.h"

struct Bar {
    const Config *cfg;
    BarCfg bcfg;
    char output_name[64];

    Wl *wl;
    WlSurface *surface;
    Ipc *ipc;
    BarState state;
    char monitor_name[64];

    Widget **widgets;   /* dynamically grown widget list */
    int nwidgets;
    int widgets_cap;
    int nleft;      /* first nleft entries are the left section */
    Widget *hover;  /* widget under the pointer, for hover drop-downs */
    bool ptr_inside;/* pointer is currently over the bar surface */
    int ptr_x, ptr_y;/* last pointer position in bar coordinates */

    cairo_surface_t *cs;
    cairo_t *cr;
    PangoLayout *layout;
    PangoFontDescription *font;
    PangoFontDescription *icon_font;
    int width, height;
    bool configured;
    bool dirty;

    /* drop-down */
    struct {
        WlSurface *surface;
        cairo_surface_t *cs;
        cairo_t *cr;
        PangoLayout *layout;
        Widget *owner;
        int w, h;
        bool open;
        bool configured; /* a buffer may only be attached after the first configure */
        long long close_at;
        int px, py;      /* last pointer position in drop-down-local coords */
        bool ptr_inside; /* pointer is currently over the drop-down surface */
    } dd;

    /* auto-hide */
    bool autohide;
    bool hidden;
    long long hide_at;
    long long last_inside;
};

/* ------------------------------------------------------------------ */
/* Accessors used by widgets                                           */
/* ------------------------------------------------------------------ */

const Config *bar_config(Bar *bar) { return bar->cfg; }
const BarCfg *bar_bcfg(Bar *bar) { return bar ? &bar->bcfg : NULL; }
Ipc *bar_ipc(Bar *bar) { return bar->ipc; }
Wl *bar_wl(Bar *bar) { return bar->wl; }
WlSurface *bar_surface(Bar *bar) { return bar->surface; }
cairo_t *bar_cairo(Bar *bar) { return bar->cr; }
PangoLayout *bar_layout(Bar *bar) { return bar->layout; }
PangoLayout *bar_dd_layout(Bar *bar) {
    if (bar && bar->dd.layout) return bar->dd.layout;
    return bar ? bar->layout : NULL;
}
PangoFontDescription *bar_font(Bar *bar) { return bar->font; }
PangoFontDescription *bar_icon_font(Bar *bar) { return bar->icon_font; }
int bar_width(Bar *bar) { return bar->width; }
int bar_height(Bar *bar) { return bar->height; }
const BarState *bar_state(Bar *bar) { return &bar->state; }
void bar_request_redraw(Bar *bar) { if (bar) bar->dirty = true; }
void bar_redraw(Bar *bar) { if (bar) bar->dirty = true; }
bool bar_configured(Bar *bar) { return bar && bar->configured; }
bool bar_dropdown_is_open(Bar *bar) { return bar && bar->dd.open; }

bool bar_widget_hovered(Bar *bar, Widget *w) { return bar && w && bar->hover == w; }

/* Widget under a bar-local x coordinate, or NULL when in a gap. */
static Widget *widget_at(Bar *bar, int x) {
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (x >= w->x && x < w->x + w->width) return w;
    }
    return NULL;
}

void bar_apply_keyboard_layout(Bar *bar, const char *layout) {
    if (!bar || !layout || !layout[0]) return;
    for (int i = 0; i < bar->nwidgets; i++)
        keyboard_widget_apply_layout(bar->widgets[i], layout);
}

Widget *bar_dropdown_owner(Bar *bar) { return bar ? bar->dd.owner : NULL; }
int bar_dropdown_width(Bar *bar) { return bar ? bar->dd.w : 0; }
int bar_dropdown_height(Bar *bar) { return bar ? bar->dd.h : 0; }

void bar_dropdown_defer_close(Bar *bar, int delay_ms) {
    if (!bar || !bar->dd.open) return;
    if (delay_ms < 0) delay_ms = 0;
    bar->dd.close_at = render_now_ms() + delay_ms;
}

/* ------------------------------------------------------------------ */
/* Rendering                                                           */
/* ------------------------------------------------------------------ */

static void bar_compute_layout(Bar *bar) {
    int pad = bar->bcfg.padding;
    int spacing = bar->bcfg.spacing;
    int x = pad;

    /* left section */
    for (int i = 0; i < bar->nleft; i++) {
        Widget *w = bar->widgets[i];
        int mw = w->ops->measure ? w->ops->measure(w, bar->height) : 0;
        if (mw < w->width_min) mw = w->width_min;
        w->width = mw;
        w->x = x;
        x += mw + spacing;
    }
    /* First x free for the centre section (left section + trailing gap). */
    int left_end = x;

    /* measure centre section */
    int total = 0;
    for (int i = bar->nleft; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (!w->align_center) continue;
        int mw = w->ops->measure ? w->ops->measure(w, bar->height) : 0;
        if (mw < w->width_min) mw = w->width_min;
        w->width = mw;
        total += mw + spacing;
    }
    if (total > 0) total -= spacing;

    /* right section */
    x = bar->width - pad;
    for (int i = bar->nwidgets - 1; i >= bar->nleft; i--) {
        Widget *w = bar->widgets[i];
        if (w->align_center) continue;
        int mw = w->ops->measure ? w->ops->measure(w, bar->height) : 0;
        if (mw < w->width_min) mw = w->width_min;
        w->width = mw;
        x -= mw;
        w->x = x;
        x -= spacing;
    }
    /* Last x free for the centre section (right section + leading gap). */
    int right_start = x;

    /* If the centre section is wider than the free space between the side
     * sections, shrink its widgets proportionally so the centre never
     * overlaps them (widget drawing is clipped to the assigned width). */
    int avail = right_start - left_end;
    if (avail < 0) avail = 0;
    if (total > avail && total > 0) {
        int sum = 0, ncenter = 0;
        for (int i = bar->nleft; i < bar->nwidgets; i++) {
            Widget *w = bar->widgets[i];
            if (!w->align_center) continue;
            sum += w->width;
            ncenter++;
        }
        int gaps = ncenter > 1 ? spacing * (ncenter - 1) : 0;
        int usable = avail - gaps;
        if (usable < 0) usable = 0;
        int used = 0;
        for (int i = bar->nleft; i < bar->nwidgets; i++) {
            Widget *w = bar->widgets[i];
            if (!w->align_center) continue;
            w->width = sum > 0 ? usable * w->width / sum : 1;
            if (w->width < 1) w->width = 1;
            used += w->width;
        }
        total = used + gaps;
    }

    /* Centre section: centred when there is room, otherwise clamped so it
     * never overlaps the left/right widgets or leaves the bar. */
    int cx = bar_center_start(bar->width, total, left_end, right_start);
    for (int i = bar->nleft; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (!w->align_center) continue;
        w->x = cx;
        cx += w->width + spacing;
    }
}

static void bar_draw_content(Bar *bar) {
    bar_compute_layout(bar);

    cairo_set_operator(bar->cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(bar->cr, 0, 0, 0, 0);
    cairo_paint(bar->cr);
    cairo_set_operator(bar->cr, CAIRO_OPERATOR_OVER);

    /* Hidden autohide bars keep only a 3px input sliver at the screen edge
     * (so the pointer can reveal them) but are drawn fully transparent: no
     * background, no widgets, no visible line. */
    if (bar->hidden) return;

    double r = 0.12, g = 0.10, b = 0.08, a = 0.90;
    if (!parse_color(bar->bcfg.background, &r, &g, &b, &a))
        parse_color("#201b14e6", &r, &g, &b, &a);
    cairo_set_source_rgba(bar->cr, r, g, b, a);
    cairo_rectangle(bar->cr, 0, 0, bar->width, bar->height);
    cairo_fill(bar->cr);

    /* Hover highlight: a rounded rect behind the hovered widget. Only
     * interactive widgets (click/dropdown/scroll) get it, and widget-owned
     * backgrounds still draw on top. */
    bool hover_on = bar->bcfg.hover_set ? bar->bcfg.hover : true;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        w->height = bar->height;
        bool interactive = w->ops->click || w->ops->dropdown_size ||
                           w->ops->scroll;
        if (hover_on && bar->hover == w && interactive) {
            double hr, hg, hb, ha;
            if (parse_color(bar->bcfg.hover_bg, &hr, &hg, &hb, &ha)) {
                cairo_set_source_rgba(bar->cr, hr, hg, hb, ha);
                int rad = bar->bcfg.hover_radius;
                if (rad < 0) rad = 0;
                /* Margin-inset pill: shrunk from the widget's left/right and
                 * the bar's top/bottom by the bar-level hover_margin_x/y. */
                int hx = w->x + bar->bcfg.hover_margin_x;
                int hy = bar->bcfg.hover_margin_y;
                int hw = w->width - 2 * bar->bcfg.hover_margin_x;
                int hh = bar->height - 2 * bar->bcfg.hover_margin_y;
                if (hx < w->x) hx = w->x;
                if (hw < 1) hw = 1;
                if (hx + hw > w->x + w->width)
                    hw = w->x + w->width - hx;
                if (hh < 1) hh = 1;
                draw_rounded_rect(bar->cr, hx, hy, hw, hh, rad);
                cairo_fill(bar->cr);
            }
        }
        if (w->ops->draw) {
            /* Clip widget output to its assigned width so an oversized
             * widget (e.g. a taskbar with clients = "all") cannot paint
             * over its neighbours. */
            cairo_save(bar->cr);
            cairo_rectangle(bar->cr, w->x, 0, w->width, bar->height);
            cairo_clip(bar->cr);
            w->ops->draw(w, bar->cr, w->x, 0, bar->height);
            cairo_restore(bar->cr);
        }
    }

    /* Optional inner edge lines, painted last so they sit on the bar's edge
     * above the background and widgets. Skipped when the colour is invalid. */
    BarBorderLayout bl = bar_border_layout(bar->height, bar->bcfg.border_top,
                                           bar->bcfg.border_bottom,
                                           bar->bcfg.border_width);
    if (bl.top || bl.bottom) {
        double br, bg, bb, ba;
        if (parse_color(bar->bcfg.border_color, &br, &bg, &bb, &ba)) {
            cairo_set_source_rgba(bar->cr, br, bg, bb, ba);
            if (bl.top) {
                cairo_rectangle(bar->cr, 0, bl.top_y, bar->width, bl.top_h);
                cairo_fill(bar->cr);
            }
            if (bl.bottom) {
                cairo_rectangle(bar->cr, 0, bl.bottom_y, bar->width,
                                bl.bottom_h);
                cairo_fill(bar->cr);
            }
        }
    }
}

static void bar_blit(Bar *bar) {
    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(bar->surface,
            (uint32_t)bar->width, (uint32_t)bar->height, &pixels, &stride);
    if (!buf || !pixels) return;
    unsigned char *src = cairo_image_surface_get_data(bar->cs);
    int src_stride = cairo_image_surface_get_stride(bar->cs);
    int rows = bar->height;
    for (int y = 0; y < rows; y++)
        memcpy((unsigned char *)pixels + (size_t)y * stride,
               src + (size_t)y * src_stride, (size_t)bar->width * 4);
    wayland_surface_commit(bar->surface, buf);
    bar->dirty = false;
}

static void bar_dd_draw(Bar *bar);

void bar_render_if_dirty(Bar *bar) {
    if (!bar || !bar->configured || !bar->dirty) return;
    bar_draw_content(bar);
    cairo_surface_flush(bar->cs);
    bar_blit(bar);
    /* Repaint an open drop-down in the same frame as the bar so interactive
     * widgets (calendar navigation, sysmon, notification list) update at the
     * speed of the click instead of the bar refresh interval. */
    if (bar->dd.open) bar_dd_draw(bar);
}

/* ------------------------------------------------------------------ */
/* Drop-down                                                           */
/* ------------------------------------------------------------------ */

static void dd_configure(WlSurface *s, int32_t w, int32_t h, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (w <= 0 || h <= 0) return;
    bar->dd.w = w;
    bar->dd.h = h;
    if (bar->dd.cs) cairo_surface_destroy(bar->dd.cs);
    if (bar->dd.cr) cairo_destroy(bar->dd.cr);
    if (bar->dd.layout) g_object_unref(bar->dd.layout);
    bar->dd.configured = true;
    bar->dd.cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    bar->dd.cr = cairo_create(bar->dd.cs);
    /* A PangoLayout is bound to the cairo context it was created with, so a
     * fresh menu surface needs a fresh layout (widgets use bar_dd_layout()
     * while drawing a drop-down). */
    bar->dd.layout = pango_cairo_create_layout(bar->dd.cr);
    if (bar->dd.layout && bar->font)
        pango_layout_set_font_description(bar->dd.layout, bar->font);
    bar_dd_draw(bar);
}

static void dd_button(WlSurface *s, uint32_t button, uint32_t state,
                      int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (bar->dd.open && bar->dd.owner && bar->dd.owner->ops->dropdown_click)
        bar->dd.owner->ops->dropdown_click(bar->dd.owner, button, x, y);
}

static void dd_enter(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->dd.close_at = 0;
    bar->dd.ptr_inside = true;
}

/* Pointer motion over the drop-down surface: forward local coordinates to the
 * owner's row hover handler, then repaint the drop-down so the highlight
 * follows the pointer. The surface may be unconfigured right after creation;
 * bar_dd_draw() already guards that case. */
static void dd_motion(WlSurface *s, int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->dd.px = x;
    bar->dd.py = y;
    bar->dd.ptr_inside = true;
    if (bar->dd.open && bar->dd.owner && bar->dd.owner->ops->dropdown_motion)
        bar->dd.owner->ops->dropdown_motion(bar->dd.owner, x, y);
    if (bar->dd.open && bar->dd.configured) bar_dd_draw(bar);
}

static void dd_leave(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->dd.ptr_inside = false;
    bar->dd.px = -1;
    bar->dd.py = -1;
    if (bar->dd.open && bar->dd.owner && bar->dd.owner->ops->dropdown_motion) {
        bar->dd.owner->ops->dropdown_motion(bar->dd.owner, -1, -1);
        if (bar->dd.open && bar->dd.configured) bar_dd_draw(bar);
    }
    bar->dd.close_at = render_now_ms() + 300;
}

static void dd_key(WlSurface *s, uint32_t key, uint32_t state, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED && key == KEY_ESC)
        bar_dropdown_close(bar);
}


static void bar_dd_draw(Bar *bar) {
    if (!bar->dd.open || !bar->dd.cr || !bar->dd.owner) return;
    /* Attaching a buffer to a layer surface that has not been configured yet is
     * a protocol violation: the compositor may drop the whole client.  The
     * surface is created asynchronously, so skip the first paint and let
     * dd_configure() draw once the configure event has arrived. */
    if (!bar->dd.configured) return;
    cairo_save(bar->dd.cr);
    cairo_set_operator(bar->dd.cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(bar->dd.cr, 0, 0, 0, 0);
    cairo_paint(bar->dd.cr);
    cairo_set_operator(bar->dd.cr, CAIRO_OPERATOR_OVER);
    if (bar->dd.owner->ops->dropdown_draw)
        bar->dd.owner->ops->dropdown_draw(bar->dd.owner, bar->dd.cr,
                                          bar->dd.w, bar->dd.h);
    cairo_restore(bar->dd.cr);
    cairo_surface_flush(bar->dd.cs);

    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(bar->dd.surface,
            (uint32_t)bar->dd.w, (uint32_t)bar->dd.h, &pixels, &stride);
    if (!buf || !pixels) return;
    unsigned char *src = cairo_image_surface_get_data(bar->dd.cs);
    int src_stride = cairo_image_surface_get_stride(bar->dd.cs);
    for (int y = 0; y < bar->dd.h; y++)
        memcpy((unsigned char *)pixels + (size_t)y * stride,
               src + (size_t)y * src_stride, (size_t)bar->dd.w * 4);
    wayland_surface_commit(bar->dd.surface, buf);
}

void bar_dropdown_toggle(Bar *bar, Widget *owner) {
    if (!bar || !owner) return;
    if (bar->dd.open && bar->dd.owner == owner) {
        bar_dropdown_close(bar);
        return;
    }
    if (!owner->ops->dropdown_size || !owner->ops->dropdown_draw) return;

    int w = 0, h = 0;
    owner->ops->dropdown_size(owner, &w, &h);
    if (w <= 0 || h <= 0) return;
    if (w > bar->width) w = bar->width;
    if (w <= 0 || h <= 0) return;

    bar->dd.owner = owner;
    bar->dd.w = w;
    bar->dd.h = h;
    bar->dd.open = true;
    bar->dd.close_at = 0;
    bar->dd.px = -1;
    bar->dd.py = -1;
    bar->dd.ptr_inside = false;
    /* An open drop-down keeps an autohide bar visible: cancel any pending
     * hide timer. bar_tick()/bar_should_autohide() suppress hiding while the
     * drop-down stays open. */
    bar->hide_at = 0;

    int px = owner->x;
    if (px + w > bar->width - 4) px = bar->width - w - 4;
    if (px < 4) px = 4;

    bool top = strcmp(bar->bcfg.position, "bottom") != 0;
    /* The layer-surface margin is measured from the output edge, so the bar
     * height must NOT be added again here: top bars get a 2px gap under the
     * bar, bottom bars a 2px gap above it. */
    int margin_y = 2;

    if (!bar->dd.surface) {
        bar->dd.configured = false; /* wait for dd_configure() before drawing */
        WlSurfaceCfg sc = {
            .ns = "mbar-dropdown",
            .output = bar->output_name,
            .layer = 3,
            .anchor_top = top,
            .full_width = false,
            .width = w,
            .height = h,
            .exclusive = 0,
            .margin_x = px,
            .margin_y = margin_y,
            .keyboard = true,
        };
        WlCallbacks cb = {
            .configure = dd_configure,
            .button = dd_button,
            .motion = dd_motion,
            .enter = dd_enter,
            .leave = dd_leave,
            .key = dd_key,
            .ud = bar,
        };
        bar->dd.surface = wayland_surface_create(bar->wl, &sc, &cb);
    } else {
        /* Reusing the surface for a different owner/anchor: set_size() commits a
         * null buffer (unmapping the layer surface), so wait for the following
         * configure before attaching a new buffer again. */
        bar->dd.configured = false;
        wayland_surface_set_exclusive(bar->dd.surface, 0);
        wayland_surface_set_margin(bar->dd.surface, px, margin_y);
        wayland_surface_set_size(bar->dd.surface, w, h);
    }
}

void bar_dropdown_close(Bar *bar) {
    if (!bar || !bar->dd.open) return;
    if (bar->dd.owner && bar->dd.owner->ops->dropdown_motion)
        bar->dd.owner->ops->dropdown_motion(bar->dd.owner, -1, -1);
    if (bar->dd.owner && bar->dd.owner->ops->dropdown_close)
        bar->dd.owner->ops->dropdown_close(bar->dd.owner);
    bar->dd.open = false;
    bar->dd.owner = NULL;
    bar->dd.close_at = 0;
    bar->dd.configured = false;
    bar->dd.px = -1;
    bar->dd.py = -1;
    bar->dd.ptr_inside = false;
    if (bar->dd.surface) wayland_surface_destroy(bar->dd.surface);
    bar->dd.surface = NULL;
    /* The cached cairo target belongs to the destroyed surface; leaving it
     * around made the next open paint a stale-size image into a brand-new
     * (not yet configured) surface. */
    if (bar->dd.cs) cairo_surface_destroy(bar->dd.cs);
    if (bar->dd.cr) cairo_destroy(bar->dd.cr);
    if (bar->dd.layout) g_object_unref(bar->dd.layout);
    bar->dd.cs = NULL;
    bar->dd.cr = NULL;
    bar->dd.layout = NULL;
    /* Closing the drop-down re-arms auto-hide unless the pointer is already
     * back on the bar (bar_leave() skipped arming while the pointer was over
     * the drop-down, and bar_tick() kept clearing hide_at while it was open). */
    if (bar->autohide && !bar->hidden && !bar->ptr_inside && !bar->hide_at)
        bar->hide_at = render_now_ms() + bar->cfg->hide_delay_ms;
}

/* ------------------------------------------------------------------ */
/* Wayland callbacks                                                   */
/* ------------------------------------------------------------------ */

static void bar_configure(WlSurface *s, int32_t w, int32_t h, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (w <= 0 || h <= 0) return;
    if (bar->cs) cairo_surface_destroy(bar->cs);
    if (bar->cr) cairo_destroy(bar->cr);
    bar->width = w;
    bar->height = h;
    bar->cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    bar->cr = cairo_create(bar->cs);
    if (!bar->layout) bar->layout = pango_cairo_create_layout(bar->cr);
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(bar->cr, fo);
    cairo_font_options_destroy(fo);
    if (bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
    bar->configured = true;
    bar->dirty = true;
    /* Autohide bars start visible, then hide after hide_delay_ms even if the
     * pointer never enters them (the first leave event would otherwise be
     * required to arm the timer). */
    if (bar->autohide && !bar->hidden && !bar->hide_at)
        bar->hide_at = render_now_ms() + bar->cfg->hide_delay_ms;
}

static void bar_button(WlSurface *s, uint32_t button, uint32_t state,
                       int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    /* Keep the pointer position fresh even for release events. */
    bar->ptr_inside = true;
    bar->ptr_x = x;
    bar->ptr_y = y;
    bar->last_inside = render_now_ms();
    if (bar->autohide) bar->hide_at = 0;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    /* Clicking the owner widget toggles its drop-down; any other bar click
     * closes an open drop-down first. */
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (x >= w->x && x < w->x + w->width) {
            if (bar->dd.open && bar->dd.owner == w) {
                bar_dropdown_close(bar);
                return;
            }
            if (bar->dd.open) bar_dropdown_close(bar);
            /* Widget ops receive coordinates local to the widget. */
            if (w->ops->click) w->ops->click(w, button, x - w->x, y);
            return;
        }
    }
    if (bar->dd.open) bar_dropdown_close(bar);
}

static void bar_motion(WlSurface *s, int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->last_inside = render_now_ms();
    bar->ptr_inside = true;
    bar->ptr_x = x;
    bar->ptr_y = y;
    if (bar->autohide) bar->hide_at = 0;
    /* Track which widget the pointer is over and notify widgets on changes,
     * so a widget can open its drop-down on hover (taskbar preview) and
     * repaint a hover highlight. */
    Widget *hit = widget_at(bar, x);
    if (hit != bar->hover) {
        if (bar->hover) {
            bar->hover->hovered = false;
            if (bar->hover->ops->hover_leave)
                bar->hover->ops->hover_leave(bar->hover);
        }
        bar->hover = hit;
        if (hit) {
            hit->hovered = true;
            if (hit->ops->hover_enter)
                hit->ops->hover_enter(hit, x - hit->x, y);
        }
        bar->dirty = true;
    }
    /* Every motion inside the widget, with widget-local coordinates. */
    if (hit && hit->ops->motion) hit->ops->motion(hit, x - hit->x, y);
}

static void bar_axis(WlSurface *s, int32_t axis, int32_t value, void *ud) {
    (void)s;
    Bar *bar = ud;
    /* Scroll goes only to the widget under the pointer; ignore gaps. */
    Widget *target = bar->ptr_inside ? widget_at(bar, bar->ptr_x) : bar->hover;
    if (target && target->ops->scroll) target->ops->scroll(target, axis, value);
}

static void bar_enter(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->last_inside = render_now_ms();
    /* The pointer is on the bar again: do not hide underneath it. */
    if (bar->autohide) bar->hide_at = 0;
    if (bar->hidden) {
        bar->hidden = false;
        bar->hide_at = 0;
        bool top = strcmp(bar->bcfg.position, "bottom") != 0;
        (void)top;
        wayland_surface_set_margin(bar->surface, 0, 0);
        wayland_surface_set_exclusive(bar->surface,
                bar->bcfg.exclusive ? bar->bcfg.height : 0);
        bar->dirty = true;
    }
}

static void bar_leave(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->ptr_inside = false;
    if (bar->hover) {
        bar->hover->hovered = false;
        if (bar->hover->ops->hover_leave) bar->hover->ops->hover_leave(bar->hover);
        bar->hover = NULL;
        bar->dirty = true;
    }
    /* Do not arm hiding while the pointer has only moved into this bar's open
     * drop-down: the drop-down itself keeps the bar visible, and
     * bar_dropdown_close() re-arms hiding once it closes. */
    bool ptr_in_dd = bar->dd.open && bar->dd.surface &&
                     wayland_surface_pointer_inside(bar->dd.surface);
    if (bar->autohide && !ptr_in_dd) {
        bar->hide_at = render_now_ms() + bar->cfg->hide_delay_ms;
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

static void bar_add_widget(Bar *bar, Widget *w) {
    if (!w) return;
    if (bar->nwidgets >= bar->widgets_cap) {
        int nc = bar->widgets_cap ? bar->widgets_cap * 2 : 16;
        Widget **nw = realloc(bar->widgets, (size_t)nc * sizeof(Widget *));
        if (!nw) return;
        bar->widgets = nw;
        bar->widgets_cap = nc;
    }
    bar->widgets[bar->nwidgets++] = w;
}

Bar *bar_create(const Config *cfg, const BarCfg *bcfg, const char *output,
                Ipc *ipc, Wl *wl) {
    Bar *bar = calloc(1, sizeof(*bar));
    if (!bar) return NULL;
    bar->cfg = cfg;
    bar->bcfg = *bcfg;
    bar->ipc = ipc;
    bar->wl = wl;
    snprintf(bar->output_name, sizeof(bar->output_name), "%s", output);
    snprintf(bar->monitor_name, sizeof(bar->monitor_name), "%s", output);
    bar->state.monitor_name = bar->monitor_name;
    bar->autohide = bcfg->autohide_set ? bcfg->autohide : cfg->autohide;
    bar->dirty = true;


    /* fonts */
    char fd[160];
    snprintf(fd, sizeof(fd), "%s", cfg->font);
    bar->font = pango_font_description_from_string(fd);
    snprintf(fd, sizeof(fd), "%s", cfg->font_icon);
    bar->icon_font = pango_font_description_from_string(fd);

    /* widgets: left, center, right (dynamic list, no fixed cap) */
    for (int i = 0; i < bcfg->nleft; i++) {
        Widget *w = widget_create(bcfg->left[i], bar);
        if (w) bar_add_widget(bar, w);
    }
    bar->nleft = bar->nwidgets;
    for (int i = 0; i < bcfg->ncenter; i++) {
        Widget *w = widget_create(bcfg->center[i], bar);
        if (w) { w->align_center = true; bar_add_widget(bar, w); }
    }
    for (int i = 0; i < bcfg->nright; i++) {
        Widget *w = widget_create(bcfg->right[i], bar);
        if (w) bar_add_widget(bar, w);
    }

    int layer = 2;
    if (strcmp(bcfg->layer, "bottom") == 0) layer = 1;
    else if (strcmp(bcfg->layer, "overlay") == 0) layer = 3;
    else if (strcmp(bcfg->layer, "background") == 0) layer = 0;

    WlSurfaceCfg sc = {
        .ns = "mbar",
        .output = output,
        .layer = layer,
        .anchor_top = (strcmp(bcfg->position, "bottom") != 0),
        .full_width = true,
        .width = 0,
        .height = bcfg->height,
        .exclusive = bcfg->exclusive ? bcfg->height : 0,
        .margin_x = 0,
        .margin_y = 0,
        .keyboard = false,
    };
    WlCallbacks cb = {
        .configure = bar_configure,
        .button = bar_button,
        .motion = bar_motion,
        .axis = bar_axis,
        .enter = bar_enter,
        .leave = bar_leave,
        .ud = bar,
    };
    bar->surface = wayland_surface_create(wl, &sc, &cb);
    if (!bar->surface) {
        log_warn("bar: cannot create surface for output %s\n", output);
        bar_destroy(bar);
        return NULL;
    }

    bar->state.monitor_count = 0;
    bar->state.client_count = 0;
    return bar;
}

void bar_destroy(Bar *bar) {
    if (!bar) return;
    bar_dropdown_close(bar);
    for (int i = 0; i < bar->nwidgets; i++) widget_free(bar->widgets[i]);
    free(bar->widgets);
    if (bar->dd.cs) cairo_surface_destroy(bar->dd.cs);
    if (bar->dd.cr) cairo_destroy(bar->dd.cr);
    if (bar->dd.layout) g_object_unref(bar->dd.layout);
    if (bar->cs) cairo_surface_destroy(bar->cs);
    if (bar->cr) cairo_destroy(bar->cr);
    if (bar->layout) g_object_unref(bar->layout);
    if (bar->font) pango_font_description_free(bar->font);
    if (bar->icon_font) pango_font_description_free(bar->icon_font);
    if (bar->surface) wayland_surface_destroy(bar->surface);
    free(bar);
}

/* ------------------------------------------------------------------ */
/* Refresh / tick                                                      */
/* ------------------------------------------------------------------ */

void bar_apply_state(Bar *bar, const IpcMonitor *monitors, int monitor_count,
                     const IpcClient *clients, int client_count, long long now_ms) {
    if (!bar) return;
    bar->state.now_ms = now_ms;
    bool changed = false;
    if (monitor_count != bar->state.monitor_count ||
        memcmp(bar->state.monitors, monitors,
               sizeof(monitors[0]) * (size_t)monitor_count) != 0) {
        memcpy(bar->state.monitors, monitors, sizeof(monitors[0]) * (size_t)monitor_count);
        bar->state.monitor_count = monitor_count;
        changed = true;
    }
    if (client_count != bar->state.client_count ||
        memcmp(bar->state.clients, clients,
               sizeof(clients[0]) * (size_t)client_count) != 0) {
        memcpy(bar->state.clients, clients, sizeof(clients[0]) * (size_t)client_count);
        bar->state.client_count = client_count;
        changed = true;
    }
    if (changed) bar->dirty = true;
}

void bar_refresh(Bar *bar, long long now_ms) {
    if (!bar || !bar->ipc) return;
    IpcMonitor mon[8];
    int nmon = 0;
    char *json = NULL;
    if (ipc_query(bar->ipc, "get all-monitors", &json)) {
        ipc_parse_monitors(json, mon, 8, &nmon);
        free(json);
    }
    IpcClient cli[64];
    int ncli = 0;
    json = NULL;
    if (ipc_query(bar->ipc, "get all-clients", &json)) {
        ipc_parse_clients(json, cli, 64, &ncli);
        free(json);
    }
    bar_apply_state(bar, mon, nmon, cli, ncli, now_ms);
}

bool bar_should_autohide(const Bar *bar, long long now) {
    if (!bar || bar->hidden || !bar->autohide || bar->hide_at <= 0 ||
        now < bar->hide_at)
        return false;
    bool ptr_in_dd = bar->dd.ptr_inside ||
                     (bar->dd.open && bar->dd.surface &&
                      wayland_surface_pointer_inside(bar->dd.surface));
    return bar_autohide_allowed(bar->dd.open, ptr_in_dd);
}

void bar_tick(Bar *bar, long long now_ms) {
    if (!bar) return;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (w->next_tick && now_ms >= w->next_tick) {
            w->next_tick = 0;
            /* Only redraw when the widget's tick actually requests one
             * (widgets call bar_redraw() when their content changed). */
            bool prev_dirty = bar->dirty;
            bar->dirty = false;
            if (w->ops->tick) w->ops->tick(w, now_ms);
            bool tick_dirty = bar->dirty;
            bar->dirty = prev_dirty || tick_dirty;
        }
    }
    if (bar->dd.open && bar->dd.close_at && now_ms >= bar->dd.close_at) {
        bar_dropdown_close(bar);
    }
    /* While a drop-down is open the bar must stay visible: drop any pending
     * hide timer instead of hiding and losing the popup's anchor. */
    if (bar->dd.open && bar->hide_at) bar->hide_at = 0;
    if (bar_should_autohide(bar, now_ms)) {
        bar->hidden = true;
        bar->hide_at = 0;
        wayland_surface_set_exclusive(bar->surface, 0);
        /* Keep a 3px *input* sliver at the edge so the pointer can reveal
         * the bar again; the sliver itself is drawn transparent, so the bar
         * is visually fully hidden. */
        int sliver = bar->bcfg.height > 4 ? 3 : 1;
        wayland_surface_set_margin(bar->surface, 0, -(bar->bcfg.height - sliver));
        bar->dirty = true;
    }
}

long long bar_next_deadline(Bar *bar, long long now_ms) {
    (void)now_ms;
    long long best = 0;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (w->next_tick && (!best || w->next_tick < best)) best = w->next_tick;
    }
    if (bar->dd.open && bar->dd.close_at &&
        (!best || bar->dd.close_at < best)) best = bar->dd.close_at;
    if (bar->autohide && !bar->hidden && bar->hide_at &&
        (!best || bar->hide_at < best)) best = bar->hide_at;
    return best;
}


struct Widget **bar_widgets(Bar *bar, int *count) {
    if (count) *count = bar->nwidgets;
    return bar->widgets;
}
