/* pill.c — rounded container widget grouping multiple bar widgets.
 *
 * Groups child widgets from a [pill-NAME] config section inside a single
 * rounded capsule with optional background fill, 4-sided border, margins,
 * inner padding, and inter-child spacing. Each child receives absolute
 * bar-logical coordinates so dropdown anchoring, hover highlights, ticks,
 * StateBus topics, and pointer press/drag/release work unchanged. */

#include "log.h"
#include "render.h"
#include "widget_int.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char background[32];
    char border_color[32];
    int  border_width;
    int  round;
    int  padding;
    int  spacing;
    int  margin_x;
    int  margin_y;

    Widget **children;
    int      nchildren;
    Widget  *hovered_child;
    Widget  *grab_child;
    uint32_t grab_button;

    /* Last laid-out inner pill rect in bar-logical coordinates (or surface
     * coordinates when upright). Used to convert widget-local pointer coords
     * into child-local coordinates. */
    int last_ix;
    int last_iy;
    int last_iw;
    int last_ih;
} PillData;

static int pill_measure_child(Widget *c, int cross) {
    if (!c || !c->ops || !c->ops->measure) return 0;
    int mw = c->ops->measure(c, cross);
    if (mw < c->width_min) mw = c->width_min;
    return mw;
}

static void pill_inner_span(const PillData *d, bool upright, int thick,
                            int *out_cross_pad, int *out_cross_size) {
    int pad = upright ? d->margin_x : d->margin_y;
    if (pad < 0) pad = 0;
    if (thick > 2 && 2 * pad >= thick) pad = (thick - 2) / 2;
    int inner = thick - 2 * pad;
    if (inner < 1) inner = 1;
    if (out_cross_pad) *out_cross_pad = pad;
    if (out_cross_size) *out_cross_size = inner;
}

static int pill_measure(Widget *w, int h) {
    PillData *d = w->data;
    if (!d || d->nchildren <= 0) return 0;
    int cross_size = 1;
    pill_inner_span(d, w->upright, h, NULL, &cross_size);

    int nvis = 0;
    int sum = 0;
    for (int i = 0; i < d->nchildren; i++) {
        Widget *c = d->children[i];
        if (!c) continue;
        c->upright = w->upright;
        int mw = pill_measure_child(c, cross_size);
        if (mw > 0) {
            if (nvis > 0) sum += d->spacing;
            sum += mw;
            nvis++;
        }
    }
    if (nvis == 0) return 0;
    int end_margin = w->upright ? d->margin_y : d->margin_x;
    return 2 * end_margin + 2 * d->padding + sum;
}

/* Measure and place children inside the pill.
 * - Horizontal / rotated bars: outer box is (dx, 0, outer_w, thick).
 * - Upright vertical bars: outer box is (0, dy, thick, extent_computed).
 * Stores absolute bar-logical child->x (or row y when upright), child->width
 * (extent along main axis), and child->height (inner cross size or row extent).
 * Returns false when no child is visible. */
static bool pill_layout_children(Widget *w, int dx, int dy, int outer_w,
                                 int thick, int *out_ix, int *out_iy,
                                 int *out_iw, int *out_ih) {
    PillData *d = w->data;
    if (!d || d->nchildren <= 0) return false;

    int cross_pad = 0, cross_size = 1;
    pill_inner_span(d, w->upright, thick, &cross_pad, &cross_size);

    int stack_mw[16];
    int *mws = (d->nchildren <= 16)
                   ? stack_mw
                   : malloc((size_t)d->nchildren * sizeof(*mws));
    if (!mws) return false;

    int nvis = 0;
    int vis_sum = 0;
    for (int i = 0; i < d->nchildren; i++) {
        Widget *c = d->children[i];
        if (!c) { mws[i] = 0; continue; }
        c->upright = w->upright;
        int mw = pill_measure_child(c, cross_size);
        if (mw < 0) mw = 0;
        mws[i] = mw;
        if (mw > 0) {
            vis_sum += mw;
            nvis++;
        }
    }
    if (nvis == 0) {
        if (mws != stack_mw) free(mws);
        for (int i = 0; i < d->nchildren; i++) {
            if (d->children[i]) d->children[i]->width = 0;
        }
        return false;
    }

    int gaps = nvis > 1 ? d->spacing * (nvis - 1) : 0;
    int total_content = vis_sum + gaps;

    if (w->upright) {
        int ix = cross_pad;
        int iw = cross_size;
        int iy = dy + d->margin_y;
        int ih = 2 * d->padding + total_content;
        int cy = iy + d->padding;
        for (int i = 0; i < d->nchildren; i++) {
            Widget *c = d->children[i];
            if (!c) continue;
            c->x = cy;
            c->width = mws[i];
            c->height = mws[i];
            if (mws[i] > 0) cy += mws[i] + d->spacing;
        }
        d->last_ix = ix;
        d->last_iy = iy;
        d->last_iw = iw;
        d->last_ih = ih;
        if (out_ix) *out_ix = ix;
        if (out_iy) *out_iy = iy;
        if (out_iw) *out_iw = iw;
        if (out_ih) *out_ih = ih;
        if (mws != stack_mw) free(mws);
        return true;
    }

    int ix = dx + d->margin_x;
    int iy = cross_pad;
    int iw = outer_w - 2 * d->margin_x;
    if (iw < 0) iw = 0;
    int ih = cross_size;
    int avail = iw - 2 * d->padding;
    if (avail < 0) avail = 0;

    if (total_content > avail && vis_sum > 0) {
        int usable = avail - gaps;
        if (usable < 0) usable = 0;
        for (int i = 0; i < d->nchildren; i++) {
            if (mws[i] <= 0) continue;
            int scaled = usable * mws[i] / vis_sum;
            if (scaled < 1 && usable > 0) scaled = 1;
            mws[i] = scaled;
        }
    }

    int cx = ix + d->padding;
    for (int i = 0; i < d->nchildren; i++) {
        Widget *c = d->children[i];
        if (!c) continue;
        c->x = cx;
        c->width = mws[i];
        c->height = ih;
        if (mws[i] > 0) cx += mws[i] + d->spacing;
    }

    d->last_ix = ix;
    d->last_iy = iy;
    d->last_iw = iw;
    d->last_ih = ih;
    if (out_ix) *out_ix = ix;
    if (out_iy) *out_iy = iy;
    if (out_iw) *out_iw = iw;
    if (out_ih) *out_ih = ih;
    if (mws != stack_mw) free(mws);
    return true;
}

static void pill_draw_child_hover(const Widget *pill, const Widget *c,
                                  cairo_t *cr, int cx, int cy, int cw, int ch) {
    const PillData *d = pill->data;
    const BarCfg *bcfg = bar_bcfg(pill->bar);
    if (!d || !bcfg || !c || d->hovered_child != c || c->opacity <= 0) return;
    bool hover_on = bcfg->hover_set ? bcfg->hover : true;
    if (!hover_on || !c->ops) return;
    bool interactive = c->ops->click || c->ops->dropdown_size ||
                       c->ops->scroll || c->ops->press;
    if (!interactive) return;

    double hr, hg, hb, ha;
    if (!parse_color(bcfg->hover_bg, &hr, &hg, &hb, &ha)) return;
    int mx = bcfg->hover_margin_x;
    int my = bcfg->hover_margin_y;
    int rx = cx + mx;
    int ry = cy + my;
    int rw = cw - 2 * mx;
    int rh = ch - 2 * my;
    if (rw < 1) { rx = cx; rw = cw; }
    if (rh < 1) { ry = cy; rh = ch; }
    int rad = bcfg->hover_radius > 0 ? bcfg->hover_radius : 0;

    cairo_save(cr);
    cairo_set_source_rgba(cr, hr, hg, hb, ha);
    draw_rounded_rect(cr, rx, ry, rw, rh, rad);
    cairo_fill(cr);
    cairo_restore(cr);
}

static void pill_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    PillData *d = w->data;
    if (!d || d->nchildren <= 0) return;

    int thick = w->upright ? w->width : h;
    int ix = 0, iy = 0, iw = 0, ih = 0;
    if (!pill_layout_children(w, x, y, w->width, thick, &ix, &iy, &iw, &ih))
        return;
    if (iw <= 0 || ih <= 0) return;

    int bg_op = widget_eff_bg_opacity(w);
    draw_widget_bg(cr, d->background, bg_op, ix, iy, iw, ih, d->round);

    cairo_save(cr);
    draw_rounded_rect(cr, ix, iy, iw, ih, d->round);
    cairo_clip(cr);

    for (int i = 0; i < d->nchildren; i++) {
        Widget *c = d->children[i];
        if (!c || c->width <= 0 || c->opacity <= 0) continue;

        if (w->upright) {
            int extent = c->width;
            pill_draw_child_hover(w, c, cr, ix, c->x, iw, extent);
            if (c->ops && c->ops->draw) {
                cairo_save(cr);
                cairo_rectangle(cr, ix, c->x, iw, extent);
                cairo_clip(cr);
                if (c->opacity < 100) cairo_push_group(cr);
                int saved_w = c->width;
                c->width = iw;
                c->ops->draw(c, cr, ix, c->x, extent);
                c->width = saved_w;
                if (c->opacity < 100) {
                    cairo_pop_group_to_source(cr);
                    cairo_paint_with_alpha(cr, opacity_to_alpha(c->opacity));
                }
                cairo_restore(cr);
            }
        } else {
            pill_draw_child_hover(w, c, cr, c->x, iy, c->width, ih);
            if (c->ops && c->ops->draw) {
                cairo_save(cr);
                cairo_rectangle(cr, c->x, iy, c->width, ih);
                cairo_clip(cr);
                if (c->opacity < 100) cairo_push_group(cr);
                c->ops->draw(c, cr, c->x, iy, ih);
                if (c->opacity < 100) {
                    cairo_pop_group_to_source(cr);
                    cairo_paint_with_alpha(cr, opacity_to_alpha(c->opacity));
                }
                cairo_restore(cr);
            }
        }
    }

    cairo_restore(cr);

    if (d->border_width > 0 && bg_op != 0) {
        draw_rounded_rect_stroke(cr, ix, iy, iw, ih, d->round,
                                 d->border_width, d->border_color,
                                 OPACITY_UNSET);
    }
}

static void pill_child_local(const Widget *pill, const Widget *c,
                             int wx, int wy, int *out_cx, int *out_cy,
                             int *out_cw, int *out_ch) {
    const PillData *d = pill->data;
    if (pill->upright) {
        int lx = wx;
        int ly = pill->x + wy;
        if (out_cx) *out_cx = lx - d->last_ix;
        if (out_cy) *out_cy = ly - c->x;
        if (out_cw) *out_cw = d->last_iw;
        if (out_ch) *out_ch = c->width;
    } else {
        int lx = pill->x + wx;
        int ly = wy;
        if (out_cx) *out_cx = lx - c->x;
        if (out_cy) *out_cy = ly - d->last_iy;
        if (out_cw) *out_cw = c->width;
        if (out_ch) *out_ch = d->last_ih;
    }
}

static Widget *pill_find_child(Widget *w, int wx, int wy,
                               int *out_cx, int *out_cy) {
    PillData *d = w->data;
    if (!d || d->nchildren <= 0) return NULL;
    for (int i = 0; i < d->nchildren; i++) {
        Widget *c = d->children[i];
        if (!c || c->width <= 0) continue;
        int cx = 0, cy = 0, cw = 0, ch = 0;
        pill_child_local(w, c, wx, wy, &cx, &cy, &cw, &ch);
        if (cx >= 0 && cx < cw && cy >= 0 && cy < ch) {
            if (out_cx) *out_cx = cx;
            if (out_cy) *out_cy = cy;
            return c;
        }
    }
    return NULL;
}

static bool pill_press(Widget *w, uint32_t button, int wx, int wy) {
    PillData *d = w->data;
    int cx = 0, cy = 0;
    Widget *c = pill_find_child(w, wx, wy, &cx, &cy);
    if (!c || !c->ops || !c->ops->press) return false;
    if (c->ops->press(c, button, cx, cy)) {
        d->grab_child = c;
        d->grab_button = button;
        return true;
    }
    return false;
}

static bool pill_click(Widget *w, uint32_t button, int wx, int wy) {
    int cx = 0, cy = 0;
    Widget *c = pill_find_child(w, wx, wy, &cx, &cy);
    if (!c || !c->ops || !c->ops->click) return false;
    return c->ops->click(c, button, cx, cy);
}

static void pill_drag_motion(Widget *w, int wx, int wy) {
    PillData *d = w->data;
    if (!d || !d->grab_child || !d->grab_child->ops ||
        !d->grab_child->ops->drag_motion)
        return;
    int cx = 0, cy = 0;
    pill_child_local(w, d->grab_child, wx, wy, &cx, &cy, NULL, NULL);
    d->grab_child->ops->drag_motion(d->grab_child, cx, cy);
}

static void pill_release(Widget *w, uint32_t button, int wx, int wy, bool inside) {
    PillData *d = w->data;
    if (!d || !d->grab_child || button != d->grab_button) return;
    Widget *c = d->grab_child;
    d->grab_child = NULL;
    d->grab_button = 0;
    int cx = 0, cy = 0, cw = 0, ch = 0;
    pill_child_local(w, c, wx, wy, &cx, &cy, &cw, &ch);
    bool ch_inside = inside && cx >= 0 && cx < cw && cy >= 0 && cy < ch;
    if (c->ops && c->ops->release)
        c->ops->release(c, button, cx, cy, ch_inside);
    if (!inside && d->hovered_child) {
        Widget *prev = d->hovered_child;
        d->hovered_child = NULL;
        prev->hovered = false;
        if (prev->ops && prev->ops->hover_leave) prev->ops->hover_leave(prev);
    }
}

static void pill_scroll(Widget *w, int axis, int delta) {
    PillData *d = w->data;
    if (!d || !d->hovered_child || !d->hovered_child->ops ||
        !d->hovered_child->ops->scroll)
        return;
    d->hovered_child->ops->scroll(d->hovered_child, axis, delta);
}

static void pill_hover_enter(Widget *w, int wx, int wy) {
    PillData *d = w->data;
    int cx = 0, cy = 0;
    Widget *c = pill_find_child(w, wx, wy, &cx, &cy);
    d->hovered_child = c;
    if (c) {
        c->hovered = true;
        if (c->ops && c->ops->hover_enter) c->ops->hover_enter(c, cx, cy);
    }
}

static void pill_motion(Widget *w, int wx, int wy) {
    PillData *d = w->data;
    int cx = 0, cy = 0;
    Widget *c = pill_find_child(w, wx, wy, &cx, &cy);
    if (c != d->hovered_child) {
        if (d->hovered_child) {
            Widget *prev = d->hovered_child;
            prev->hovered = false;
            if (prev->ops && prev->ops->hover_leave) prev->ops->hover_leave(prev);
        }
        d->hovered_child = c;
        if (c) {
            c->hovered = true;
            if (c->ops && c->ops->hover_enter) c->ops->hover_enter(c, cx, cy);
        }
        bar_redraw(w->bar);
    }
    if (c && c->ops && c->ops->motion) c->ops->motion(c, cx, cy);
}

static void pill_hover_leave(Widget *w) {
    PillData *d = w->data;
    if (!d || !d->hovered_child) return;
    Widget *prev = d->hovered_child;
    d->hovered_child = NULL;
    prev->hovered = false;
    if (prev->ops && prev->ops->hover_leave) prev->ops->hover_leave(prev);
}

static WidgetCursor pill_cursor(Widget *w, int wx, int wy) {
    PillData *d = w->data;
    if (!d) return WIDGET_CURSOR_DEFAULT;
    if (d->grab_child) {
        if (d->grab_child->ops && d->grab_child->ops->cursor) {
            int cx = 0, cy = 0;
            pill_child_local(w, d->grab_child, wx, wy, &cx, &cy, NULL, NULL);
            return d->grab_child->ops->cursor(d->grab_child, cx, cy);
        }
        return WIDGET_CURSOR_DEFAULT;
    }
    int cx = 0, cy = 0;
    Widget *c = pill_find_child(w, wx, wy, &cx, &cy);
    if (c && c->ops && c->ops->cursor)
        return c->ops->cursor(c, cx, cy);
    return WIDGET_CURSOR_DEFAULT;
}

static bool pill_tooltip(Widget *w, int wx, int wy, char *buf, size_t cap,
                         bool *is_markup) {
    if (is_markup) *is_markup = false;
    int cx = 0, cy = 0;
    Widget *c = pill_find_child(w, wx, wy, &cx, &cy);
    if (!c || !c->ops || !c->ops->tooltip) return false;
    return c->ops->tooltip(c, cx, cy, buf, cap, is_markup);
}

static Widget *pill_hit_child(Widget *w, int wx, int wy) {
    return pill_find_child(w, wx, wy, NULL, NULL);
}

static bool pill_owns_widget(Widget *w, const Widget *target) {
    PillData *d = w ? w->data : NULL;
    if (!d || !target) return false;
    for (int i = 0; i < d->nchildren; i++) {
        if (d->children[i] == target) return true;
    }
    return false;
}

static int pill_child_count(const Widget *w) {
    const PillData *d = w ? w->data : NULL;
    return d ? d->nchildren : 0;
}

static Widget *pill_child_at(const Widget *w, int idx) {
    const PillData *d = w ? w->data : NULL;
    if (!d || idx < 0 || idx >= d->nchildren) return NULL;
    return d->children[idx];
}

static void pill_init(Widget *w) {
    PillData *d = w->data;
    const Config *cfg = bar_config(w->bar);
    const PillCfg *pc = config_find_pill(cfg, w->name);
    if (!d || !pc || pc->nwidgets <= 0) return;

    d->children = calloc((size_t)pc->nwidgets, sizeof(*d->children));
    if (!d->children) return;

    uint32_t topics = 0;
    long long min_tick = 0;
    for (int i = 0; i < pc->nwidgets; i++) {
        const char *ch_name = pc->widgets[i];
        if (!ch_name || !ch_name[0]) continue;
        if (strncmp(ch_name, "pill-", 5) == 0) {
            log_warn("pill: [%s] refusing nested pill '%s'\n", w->name, ch_name);
            continue;
        }
        Widget *c = widget_create(ch_name, w->bar);
        if (!c) continue;
        d->children[d->nchildren++] = c;
        topics |= c->topics;
        if (c->next_tick && (!min_tick || c->next_tick < min_tick))
            min_tick = c->next_tick;
    }
    w->topics |= topics;
    w->next_tick = min_tick;
}

static void pill_destroy(Widget *w) {
    PillData *d = w->data;
    if (!d) return;
    d->hovered_child = NULL;
    d->grab_child = NULL;
    for (int i = 0; i < d->nchildren; i++)
        widget_free(d->children[i]);
    free(d->children);
    free(d);
    w->data = NULL;
}

static const struct WidgetOps g_pill_ops = {
    .init        = pill_init,
    .measure     = pill_measure,
    .draw        = pill_draw,
    .click       = pill_click,
    .press       = pill_press,
    .drag_motion = pill_drag_motion,
    .release     = pill_release,
    .scroll      = pill_scroll,
    .hover_enter = pill_hover_enter,
    .motion      = pill_motion,
    .hover_leave = pill_hover_leave,
    .cursor      = pill_cursor,
    .tooltip     = pill_tooltip,
    .hit_child   = pill_hit_child,
    .owns_widget = pill_owns_widget,
    .child_count = pill_child_count,
    .child_at    = pill_child_at,
    .destroy     = pill_destroy,
};

Widget *pill_widget_create(Bar *bar, const Config *cfg, const char *name) {
    const PillCfg *pc = config_find_pill(cfg, name);
    if (!pc) {
        log_warn("pill: unknown pill section '%s' ignored\n",
                 name ? name : "(null)");
        return NULL;
    }
    Widget *w = calloc(1, sizeof(*w));
    PillData *d = calloc(1, sizeof(*d));
    if (!w || !d) {
        free(w);
        free(d);
        return NULL;
    }
    snprintf(w->name, sizeof(w->name), "%s", name);
    w->bar = bar;
    w->data = d;
    w->ops = &g_pill_ops;

    snprintf(d->background, sizeof(d->background), "%s", pc->background);
    snprintf(d->border_color, sizeof(d->border_color), "%s", pc->border_color);
    d->border_width = pc->border_width;
    d->round = pc->round;
    d->padding = pc->padding;
    d->spacing = pc->spacing;
    d->margin_x = pc->margin_x;
    d->margin_y = pc->margin_y;
    return w;
}
