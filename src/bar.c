/* bar.c — one layer-shell bar per (BarCfg, output): widget lifecycle, state
 * refresh, selective redraw/damage, pointer routing and auto-hide.
 * Layout geometry lives in bar_layout.c, the auto-hide state machine in
 * bar_autohide.c, and the drop-down surface in bar_dropdown.c. */

#include "log.h"
#include "bar.h"
#include "bar_internal.h"

#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client-protocol.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "core/statebus.h"
#include "render.h"
#include "wayland.h"
#include "widget.h"
#include "widgets/keyboard.h"
#include "widgets/widget_int.h"

/* ------------------------------------------------------------------ */
/* Accessors used by widgets                                           */
/* ------------------------------------------------------------------ */

const Config *bar_config(Bar *bar) { return bar->cfg; }
const BarCfg *bar_bcfg(Bar *bar) { return bar ? &bar->bcfg : NULL; }
CompositorBackend *bar_backend(Bar *bar) { return bar->backend; }
Wl *bar_wl(Bar *bar) { return bar->wl; }
WlSurface *bar_surface(Bar *bar) { return bar->surface; }
cairo_t *bar_cairo(Bar *bar) { return bar->cr; }
PangoLayout *bar_layout(Bar *bar) { return bar->layout; }
PangoFontDescription *bar_font(Bar *bar) { return bar->font; }
PangoFontDescription *bar_icon_font(Bar *bar) { return bar->icon_font; }
int bar_width(Bar *bar) { return bar->width; }
int bar_height(Bar *bar) { return bar->height; }
const BarState *bar_state(Bar *bar) { return &bar->state; }
void bar_redraw(Bar *bar) {
    if (!bar) return;
    bar->dirty = true;
    bar->dirty_all = true;
}
bool bar_configured(Bar *bar) { return bar && bar->configured; }
bool bar_dropdown_is_open(Bar *bar) { return bar && bar->dd.open; }

bool bar_widget_hovered(Bar *bar, Widget *w) { return bar && w && bar->hover == w; }

/* Widget under a bar-local coordinate, or NULL when in a gap. */
static Widget *widget_at(Bar *bar, int x) {
    LayoutBox *b = bar_layout_hit(&bar->lay, x, 0);
    return b ? b->widget : NULL;
}

void bar_apply_keyboard_layout(Bar *bar, const char *layout) {
    if (!bar || !layout || !layout[0]) return;
    for (int i = 0; i < bar->nwidgets; i++)
        keyboard_widget_apply_layout(bar->widgets[i], layout);
}

/* Mark a set of state topics dirty. Bars only repaint the widgets that
 * subscribe to those topics (falls back to a full redraw when layout moves). */
void bar_state_changed(Bar *bar, uint32_t topics) {
    if (!bar || !topics) return;
    bar->dirty_topics |= topics;
    bar->dirty = true;
}

/* StateBus subscription callback. */
static void bar_on_state(void *ud, uint32_t topics) {
    bar_state_changed((Bar *)ud, topics);
}

static void bar_subscribe(Bar *bar) {
    if (!bar || !bar->bus || bar->state_sub > 0) return;
    bar->state_sub = statebus_subscribe(bar->bus,
            STATEBUS_TOPIC_MONITORS | STATEBUS_TOPIC_CLIENTS |
            STATEBUS_TOPIC_KEYBOARD | STATEBUS_TOPIC_TRAY |
            STATEBUS_TOPIC_NOTIFY, bar_on_state, bar);
}

/* ------------------------------------------------------------------ */
/* Layout + rendering                                                  */
/* ------------------------------------------------------------------ */

static bool bar_is_vertical(const Bar *bar) {
    return bar && bar_position_is_vertical(bar->bcfg.position);
}

static int bar_len(const Bar *bar) {
    return bar_is_vertical(bar) ? bar->height : bar->width;
}

static int bar_thick(const Bar *bar) {
    return bar_is_vertical(bar) ? bar->width : bar->height;
}

static void bar_compute_layout(Bar *bar) {
    BarLayoutSpec spec = {
        .width = bar_len(bar),
        .height = bar_thick(bar),
        .padding = bar->bcfg.padding,
        .spacing = bar->bcfg.spacing,
    };
    Widget **left = bar->widgets;
    Widget **center = bar->widgets + bar->nleft;
    Widget **right = bar->widgets + bar->nleft + bar->ncenter;
    int ncenter_actual = bar->nwidgets - bar->nleft - bar->ncenter;
    if (bar_layout_compute(&bar->lay, &spec, left, bar->nleft,
                           center, bar->ncenter, right, ncenter_actual) != 0)
        log_warn("bar: layout computation failed for output %s\n",
                 bar->output_name);
}

/* Rounded highlight behind the hovered interactive widget. */
static void bar_draw_hover_pill(Bar *bar, Widget *w) {
    bool hover_on = bar->bcfg.hover_set ? bar->bcfg.hover : true;
    if (!hover_on || bar->hover != w) return;
    bool interactive = w->ops->click || w->ops->dropdown_size ||
                       w->ops->scroll;
    if (!interactive) return;
    double hr, hg, hb, ha;
    if (!parse_color(bar->bcfg.hover_bg, &hr, &hg, &hb, &ha)) return;
    cairo_set_source_rgba(bar->cr, hr, hg, hb, ha);
    int rad = bar->bcfg.hover_radius;
    if (rad < 0) rad = 0;
    int thick = bar_thick(bar);
    int hx = w->x + bar->bcfg.hover_margin_x;
    int hy = bar->bcfg.hover_margin_y;
    int hw = w->width - 2 * bar->bcfg.hover_margin_x;
    int hh = thick - 2 * bar->bcfg.hover_margin_y;
    if (hx < w->x) hx = w->x;
    if (hw < 1) hw = 1;
    if (hx + hw > w->x + w->width) hw = w->x + w->width - hx;
    if (hh < 1) hh = 1;
    draw_rounded_rect(bar->cr, hx, hy, hw, hh, rad);
    cairo_fill(bar->cr);
}

static void bar_draw_borders_region(Bar *bar, int x, int w) {
    BarBorderLayout bl = bar_border_layout(bar_thick(bar), bar->bcfg.border_top,
                                           bar->bcfg.border_bottom,
                                           bar->bcfg.border_width);
    if (!bl.top && !bl.bottom) return;
    double br, bg, bb, ba;
    if (!parse_color(bar->bcfg.border_color, &br, &bg, &bb, &ba)) return;
    cairo_set_source_rgba(bar->cr, br, bg, bb, ba);
    if (bl.top) {
        cairo_rectangle(bar->cr, x, bl.top_y, w, bl.top_h);
        cairo_fill(bar->cr);
    }
    if (bl.bottom) {
        cairo_rectangle(bar->cr, x, bl.bottom_y, w, bl.bottom_h);
        cairo_fill(bar->cr);
    }
}

static void bar_fill_background(Bar *bar, int x, int y, int w, int h) {
    double r = 0.12, g = 0.10, b = 0.08, a = 0.90;
    if (!parse_color(bar->bcfg.background, &r, &g, &b, &a))
        parse_color("#201b14e6", &r, &g, &b, &a);
    cairo_set_source_rgba(bar->cr, r, g, b, a);
    cairo_rectangle(bar->cr, x, y, w, h);
    cairo_fill(bar->cr);
}

static void bar_draw_content(Bar *bar) {
    bar_compute_layout(bar);

    cairo_set_operator(bar->cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(bar->cr, 0, 0, 0, 0);
    cairo_paint(bar->cr);
    cairo_set_operator(bar->cr, CAIRO_OPERATOR_OVER);

    bar->dmg_x = 0;
    bar->dmg_y = 0;
    bar->dmg_w = bar->width;
    bar->dmg_h = bar->height;

    /* Hidden autohide bars keep only a 3px input sliver at the screen edge
     * (so the pointer can reveal them) but are drawn fully transparent: no
     * background, no widgets, no visible line. */
    if (bar->ah.hidden) return;

    bar_fill_background(bar, 0, 0, bar->width, bar->height);

    bool vert = bar_is_vertical(bar);
    int len = bar_len(bar);
    int thick = bar_thick(bar);

    cairo_save(bar->cr);
    if (vert) {
        cairo_translate(bar->cr, (double)bar->width, 0.0);
        cairo_rotate(bar->cr, M_PI / 2.0);
        if (bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
    }

    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        w->height = thick;
        bar_draw_hover_pill(bar, w);
        if (w->ops->draw) {
            cairo_save(bar->cr);
            cairo_rectangle(bar->cr, w->x, 0, w->width, thick);
            cairo_clip(bar->cr);
            w->ops->draw(w, bar->cr, w->x, 0, thick);
            cairo_restore(bar->cr);
        }
    }

    bar_draw_borders_region(bar, 0, len);
    cairo_restore(bar->cr);
    if (vert && bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
}

/* Repaint only the widgets subscribed to the dirty topics. Returns false when
 * the layout would change (measured width differs) and a full redraw is
 * required. Sets bar->dmg_* to the union of repainted widget rectangles. */
bool bar_draw_topics(Bar *bar) {
    bar->dmg_w = 0;
    bar->dmg_h = 0;
    if (!bar->dirty_topics) return true;
    if (bar->ah.hidden) return false; /* hidden bar: full redraw is a cheap clear */
    if (bar->dd.open) return false; /* keep popup/anchor visuals consistent */

    bool vert = bar_is_vertical(bar);
    int len = bar_len(bar);
    int thick = bar_thick(bar);

    /* Geometry check first: any subscribed widget that changed width moves
     * its neighbours, so the whole bar must be laid out again. */
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (!(w->ops->topics & bar->dirty_topics)) continue;
        int mw = w->ops->measure ? w->ops->measure(w, thick) : 0;
        if (mw < w->width_min) mw = w->width_min;
        if (mw != w->width) return false;
    }

    cairo_save(bar->cr);
    if (vert) {
        cairo_translate(bar->cr, (double)bar->width, 0.0);
        cairo_rotate(bar->cr, M_PI / 2.0);
        if (bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
    }

    int dx0 = -1, dx1 = -1;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (!(w->ops->topics & bar->dirty_topics)) continue;
        int rx = w->x;
        int rw = w->width;
        if (rx < 0) { rw += rx; rx = 0; }
        if (rx + rw > len) rw = len - rx;
        if (rw <= 0) continue;
        if (dx1 < 0) { dx0 = rx; dx1 = rx + rw; }
        else {
            if (rx < dx0) dx0 = rx;
            if (rx + rw > dx1) dx1 = rx + rw;
        }

        cairo_save(bar->cr);
        cairo_set_operator(bar->cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(bar->cr, 0, 0, 0, 0);
        cairo_rectangle(bar->cr, rx, 0, rw, thick);
        cairo_fill(bar->cr);
        cairo_set_operator(bar->cr, CAIRO_OPERATOR_OVER);
        bar_fill_background(bar, rx, 0, rw, thick);
        cairo_restore(bar->cr);

        bar_draw_hover_pill(bar, w);
        if (w->ops->draw) {
            cairo_save(bar->cr);
            cairo_rectangle(bar->cr, rx, 0, rw, thick);
            cairo_clip(bar->cr);
            w->ops->draw(w, bar->cr, w->x, 0, thick);
            cairo_restore(bar->cr);
        }
        bar_draw_borders_region(bar, rx, rw);
    }

    cairo_restore(bar->cr);
    if (vert && bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);

    if (dx1 < 0) return true;
    bar_logical_to_surface_rect(vert, bar->width, dx0, 0, dx1 - dx0, thick,
                                &bar->dmg_x, &bar->dmg_y,
                                &bar->dmg_w, &bar->dmg_h);
    return true;
}

static bool bar_blit_damage(Bar *bar, int x, int y, int w, int h) {
    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(bar->surface,
            (uint32_t)bar->width, (uint32_t)bar->height, &pixels, &stride);
    if (!buf || !pixels) return false;
    unsigned char *src = cairo_image_surface_get_data(bar->cs);
    int src_stride = cairo_image_surface_get_stride(bar->cs);
    if (stride == src_stride && stride == bar->width * 4) {
        memcpy(pixels, src, (size_t)bar->height * (size_t)stride);
    } else {
        for (int row = 0; row < bar->height; row++)
            memcpy((unsigned char *)pixels + (size_t)row * stride,
                   src + (size_t)row * src_stride, (size_t)bar->width * 4);
    }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > bar->width) w = bar->width - x;
    if (y + h > bar->height) h = bar->height - y;
    if (w > 0 && h > 0)
        wayland_surface_commit_damage(bar->surface, buf, x, y, w, h);
    else
        wayland_surface_commit(bar->surface, buf);
    bar->dirty = false;
    return true;
}

void bar_render_if_dirty(Bar *bar) {
    if (!bar || !bar->configured || !bar->dirty) return;
    bool full = bar->dirty_all || bar->dirty_topics == 0;
    if (!full) {
        if (!bar_draw_topics(bar)) full = true;
    }
    if (full) bar_draw_content(bar);
    cairo_surface_flush(bar->cs);
    bool committed;
    if (!full && bar->dmg_w > 0 && bar->dmg_h > 0) {
        committed = bar_blit_damage(bar, bar->dmg_x, bar->dmg_y,
                                    bar->dmg_w, bar->dmg_h);
    } else {
        committed = bar_blit_damage(bar, 0, 0, bar->width, bar->height);
    }
    if (committed) {
        bar->dirty = false;
        bar->dirty_all = false;
        bar->dirty_topics = 0;
    }
    /* Repaint an open drop-down in the same frame as the bar so interactive
     * widgets (calendar navigation, sysmon, notification list) update at the
     * speed of the click instead of the bar refresh interval. */
    if (bar->dd.open) bar_dd_draw(bar);
}

/* ------------------------------------------------------------------ */
/* Pointer/keyboard callbacks (bar surface only; drop-down callbacks   */
/* live in bar_dropdown.c)                                             */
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
    bar->dirty_all = true;
    /* Autohide bars start visible, then hide after hide_delay_ms even if the
     * pointer never enters them (the first leave event would otherwise be
     * required to arm the timer). */
    bar_autohide_arm(&bar->ah, render_now_ms(), bar->cfg->hide_delay_ms);
}

static void bar_button(WlSurface *s, uint32_t button, uint32_t state,
                       int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    int lx = 0, ly = 0;
    bar_surface_to_logical(bar_is_vertical(bar), bar->width, x, y, &lx, &ly);
    /* Keep the pointer position fresh even for release events. */
    bar->ptr_inside = true;
    bar->ptr_x = lx;
    bar->ptr_y = ly;
    bar_autohide_on_motion(&bar->ah, render_now_ms());
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    /* Clicking the owner widget toggles its drop-down; any other bar click
     * closes an open drop-down first. */
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (lx >= w->x && lx < w->x + w->width) {
            if (bar->dd.open && bar->dd.owner == w) {
                if (!w->ops->multi_item_dropdown) {
                    bar_dropdown_close(bar);
                    return;
                }
            } else if (bar->dd.open) {
                bar_dropdown_close(bar);
            }
            /* Widget ops receive coordinates local to the widget. */
            if (w->ops->click) w->ops->click(w, button, lx - w->x, ly);
            return;
        }
    }
    if (bar->dd.open) bar_dropdown_close(bar);
}

static void bar_motion(WlSurface *s, int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    int lx = 0, ly = 0;
    bar_surface_to_logical(bar_is_vertical(bar), bar->width, x, y, &lx, &ly);
    bar_autohide_on_motion(&bar->ah, render_now_ms());
    bar->ptr_inside = true;
    bar->ptr_x = lx;
    bar->ptr_y = ly;
    /* Track which widget the pointer is over and notify widgets on changes,
     * so a widget can open its drop-down on hover (taskbar preview) and
     * repaint a hover highlight. */
    Widget *hit = widget_at(bar, lx);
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
                hit->ops->hover_enter(hit, lx - hit->x, ly);
        }
        bar->dirty = true;
        bar->dirty_all = true;
    }
    /* Every motion inside the widget, with widget-local coordinates. */
    if (hit && hit->ops->motion) hit->ops->motion(hit, lx - hit->x, ly);
}

static void bar_axis(WlSurface *s, int32_t axis, int32_t value, void *ud) {
    (void)s;
    Bar *bar = ud;
    /* Scroll goes only to the widget under the pointer; ignore gaps.
     * bar_scroll_delta() maps Wayland's positive-down axis value onto the
     * documented widget convention: delta > 0 = scroll up, delta < 0 = down. */
    Widget *target = bar->ptr_inside ? widget_at(bar, bar->ptr_x) : bar->hover;
    if (target && target->ops->scroll)
        target->ops->scroll(target, axis, bar_scroll_delta(value));
}

static void bar_enter(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bool was_hidden = bar->ah.hidden;
    /* The pointer is on the bar again: do not hide underneath it. */
    bar_autohide_on_enter(&bar->ah, render_now_ms());
    if (was_hidden) {
        int thick = bar_cfg_thickness(&bar->bcfg);
        wayland_surface_set_margin(bar->surface, 0, 0);
        wayland_surface_set_exclusive(bar->surface,
                bar->bcfg.exclusive ? thick : 0);
        bar->dirty = true;
        bar->dirty_all = true;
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
        bar->dirty_all = true;
    }
    /* Do not arm hiding while the pointer has only moved into this bar's open
     * drop-down: the drop-down itself keeps the bar visible, and
     * bar_dropdown_close() re-arms hiding once it closes. */
    bool ptr_in_dd = bar->dd.open && bar->dd.surface &&
                     wayland_surface_pointer_inside(bar->dd.surface);
    bar_autohide_on_leave(&bar->ah, render_now_ms(), bar->cfg->hide_delay_ms,
                          ptr_in_dd);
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
                CompositorBackend *backend, Wl *wl, StateBus *bus) {
    Bar *bar = calloc(1, sizeof(*bar));
    if (!bar) return NULL;
    bar->cfg = cfg;
    bar->bcfg = *bcfg;
    bar->backend = backend;
    bar->wl = wl;
    bar->bus = bus;
    snprintf(bar->output_name, sizeof(bar->output_name), "%s", output);
    snprintf(bar->monitor_name, sizeof(bar->monitor_name), "%s", output);
    bar->state.monitor_name = bar->monitor_name;
    bar_autohide_init(&bar->ah,
                      bcfg->autohide_set ? bcfg->autohide : cfg->autohide);
    bar->dirty = true;
    bar->dirty_all = true;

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
    bar->ncenter = bar->nwidgets - bar->nleft;
    for (int i = 0; i < bcfg->nright; i++) {
        Widget *w = widget_create(bcfg->right[i], bar);
        if (w) bar_add_widget(bar, w);
    }

    int layer = 2;
    if (strcmp(bcfg->layer, "bottom") == 0) layer = 1;
    else if (strcmp(bcfg->layer, "overlay") == 0) layer = 3;
    else if (strcmp(bcfg->layer, "background") == 0) layer = 0;

    bool vertical = bar_position_is_vertical(bcfg->position);
    bool anchor_right = strcmp(bcfg->position, "right") == 0;
    int thick = bar_cfg_thickness(bcfg);

    WlSurfaceCfg sc = {
        .ns = "mbar",
        .output = output,
        .layer = layer,
        .anchor_top = vertical ? true : (strcmp(bcfg->position, "bottom") != 0),
        .anchor_x = (vertical && anchor_right) ? 1 : 0,
        .full_width = !vertical,
        .full_height = vertical,
        .width = vertical ? thick : 0,
        .height = vertical ? 0 : thick,
        .exclusive = bcfg->exclusive ? thick : 0,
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
    bar->state.monitors = NULL;
    bar->state.monitors_cap = 0;
    bar->state.clients = NULL;
    bar->state.clients_cap = 0;
    bar_subscribe(bar);
    return bar;
}

void bar_destroy(Bar *bar) {
    if (!bar) return;
    if (bar->bus && bar->state_sub > 0)
        statebus_unsubscribe(bar->bus, bar->state_sub);
    bar->state_sub = 0;
    bar_dropdown_close(bar);
    bar_dd_destroy(bar);
    for (int i = 0; i < bar->nwidgets; i++) widget_free(bar->widgets[i]);
    free(bar->widgets);
    free(bar->state.monitors);
    free(bar->state.clients);
    bar_layout_free(&bar->lay);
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

static bool bar_state_grow(void **ptr, int *cap, int need, size_t elem) {
    if (need <= *cap) return true;
    int nc = *cap ? *cap : 8;
    while (nc < need) nc *= 2;
    void *np = realloc(*ptr, (size_t)nc * elem);
    if (!np) return false;
    *ptr = np;
    *cap = nc;
    return true;
}

void bar_apply_state(Bar *bar, const IpcMonitor *monitors, int monitor_count,
                     const IpcClient *clients, int client_count, long long now_ms) {
    if (!bar) return;
    bar->state.now_ms = now_ms;
    bool mon_changed = false, cli_changed = false;
    if (monitor_count < 0) monitor_count = 0;
    if (client_count < 0) client_count = 0;
    if (monitor_count != bar->state.monitor_count ||
        (monitor_count > 0 &&
         memcmp(bar->state.monitors, monitors,
                sizeof(monitors[0]) * (size_t)monitor_count) != 0)) {
        if (bar_state_grow((void **)&bar->state.monitors,
                           &bar->state.monitors_cap, monitor_count,
                           sizeof(monitors[0])) &&
            monitor_count >= 0) {
            if (monitor_count > 0)
                memcpy(bar->state.monitors, monitors,
                       sizeof(monitors[0]) * (size_t)monitor_count);
            bar->state.monitor_count = monitor_count;
            mon_changed = true;
        }
    }
    if (client_count != bar->state.client_count ||
        (client_count > 0 &&
         memcmp(bar->state.clients, clients,
                sizeof(clients[0]) * (size_t)client_count) != 0)) {
        if (bar_state_grow((void **)&bar->state.clients,
                           &bar->state.clients_cap, client_count,
                           sizeof(clients[0])) &&
            client_count >= 0) {
            if (client_count > 0)
                memcpy(bar->state.clients, clients,
                       sizeof(clients[0]) * (size_t)client_count);
            bar->state.client_count = client_count;
            cli_changed = true;
        }
    }
    if (mon_changed) bar_state_changed(bar, STATEBUS_TOPIC_MONITORS);
    if (cli_changed) bar_state_changed(bar, STATEBUS_TOPIC_CLIENTS);
}

void bar_refresh(Bar *bar, long long now_ms) {
    if (!bar || !bar->backend) return;
    IpcMonitor *mon = NULL;
    int nmon = 0, mon_cap = 0;
    char *json = NULL;
    if (backend_query(bar->backend, "get all-monitors", &json)) {
        backend_parse_monitors(bar->backend, json, &mon, &nmon, &mon_cap);
        free(json);
    }
    IpcClient *cli = NULL;
    int ncli = 0, cli_cap = 0;
    json = NULL;
    if (backend_query(bar->backend, "get all-clients", &json)) {
        backend_parse_clients(bar->backend, json, &cli, &ncli, &cli_cap);
        free(json);
    }
    bar_apply_state(bar, mon, nmon, cli, ncli, now_ms);
    free(mon);
    free(cli);
}

bool bar_should_autohide(const Bar *bar, long long now) {
    if (!bar) return false;
    bool ptr_in_dd = bar->dd.ptr_inside ||
                     (bar->dd.open && bar->dd.surface &&
                      wayland_surface_pointer_inside(bar->dd.surface));
    return bar_autohide_should_hide(&bar->ah, now, bar->dd.open, ptr_in_dd);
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
            if (tick_dirty) bar->dirty_all = true;
            bar->dirty = prev_dirty || tick_dirty;
        }
    }
    if (bar->dd.open && bar->dd.close_at && now_ms >= bar->dd.close_at) {
        bar_dropdown_close(bar);
    }
    /* While a drop-down is open the bar must stay visible: drop any pending
     * hide timer instead of hiding and losing the popup's anchor. */
    if (bar->dd.open && bar->ah.hide_at) bar->ah.hide_at = 0;
    if (bar_should_autohide(bar, now_ms)) {
        bar_autohide_hide(&bar->ah);
        wayland_surface_set_exclusive(bar->surface, 0);
        /* Keep a 3px *input* sliver at the edge so the pointer can reveal
         * the bar again; the sliver itself is drawn transparent, so the bar
         * is visually fully hidden. */
        int thick = bar_cfg_thickness(&bar->bcfg);
        int mx = 0, my = 0;
        bar_autohide_hidden_margin(bar->bcfg.position, thick, &mx, &my);
        wayland_surface_set_margin(bar->surface, mx, my);
        bar->dirty = true;
        bar->dirty_all = true;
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
    if (bar->ah.enabled && !bar->ah.hidden && bar->ah.hide_at &&
        (!best || bar->ah.hide_at < best)) best = bar->ah.hide_at;
    return best;
}

struct Widget **bar_widgets(Bar *bar, int *count) {
    if (count) *count = bar->nwidgets;
    return bar->widgets;
}
