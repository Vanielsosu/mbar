/* taglist.c — tag indicators with occupancy badges. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "core/statebus.h"
#include "icon.h"
#include "render.h"
#include "widget_int.h"

#define TL_MAX_TAGS 64
#define TL_DD_PAD 10
#define TL_DD_HDR_H 22
#define TL_DD_MIN_H 22

typedef struct {
    int tag_width;
    int padding;
    int radius;
    char active_bg[32], inactive_bg[32], urgent_bg[32];
    char active_fg[32], inactive_fg[32], urgent_fg[32], occupied_fg[32];
    /* Explicit subset of tag numbers (1-based), in display order.
     * NULL / n_tags == 0 means "all tags 1..tag_num". */
    int *tags;
    int n_tags;
    int hover_tag; /* tag number under the pointer, -1 = none */
    /* Optional active-tag indicators (both off by default so the default
     * look is unchanged). */
    bool underline;            /* short rounded bar at the bottom of active */
    int underline_height;      /* bar thickness, 1..6 */
    char underline_color[32];  /* defaults to active_bg */
    bool border;               /* 1px rounded outline around the active tag */
    char border_color[32];
    /* Active pill inset (bar-level defaults, overridable per widget). */
    int pill_margin_x, pill_margin_y;
    /* Tag preview on hover (off by default). */
    bool preview_hover;
    int preview_delay_ms;
    int preview_autohide_delay_ms;
    int preview_width;
    int dd_tag;              /* 1-based tag currently shown in drop-down, 0 = none */
    int dd_hover_client_id;  /* client hovered inside minimap, 0 = none */
    int hover_preview_tag;   /* pending tag for delayed hover open, 0 = none */
    long long hover_at;
} TaglistData;

static bool tl_str_ieq(const char *a, const char *b) {
    return strcasecmp(a, b) == 0;
}

static const IpcMonitor *bar_monitor(Bar *bar) {
    const BarState *st = bar_state(bar);
    const char *name = st->monitor_name;
    for (int i = 0; i < st->monitor_count; i++)
        if (strcmp(st->monitors[i].name, name) == 0) return &st->monitors[i];
    return st->monitor_count ? &st->monitors[0] : NULL;
}

static int tag_count(Bar *bar) {
    const IpcMonitor *m = bar_monitor(bar);
    if (m && m->tag_num > 0) return m->tag_num;
    /* Backwards compatibility: a digits-only "tags" option is a count. */
    const char *s = widget_opt_str(bar_config(bar), "taglist", "tags", "");
    if (s && *s) {
        bool digits = true;
        for (const char *p = s; *p; p++)
            if (*p < '0' || *p > '9') { digits = false; break; }
        if (digits) {
            long v = strtol(s, NULL, 10);
            if (v > 0) return (int)(v > TL_MAX_TAGS ? TL_MAX_TAGS : v);
        }
    }
    return 9;
}

/* Fill out[] with the tag numbers to display, in display order; returns the
 * count. Out-of-range subset entries are ignored; an empty (or absent) subset
 * falls back to all tags 1..tag_count. */
static int display_tags(Bar *bar, TaglistData *d, int *out, int max) {
    int total = tag_count(bar);
    if (total > max) total = max;
    int n = 0;
    if (d->tags) {
        for (int i = 0; i < d->n_tags && n < max; i++) {
            int t = d->tags[i];
            if (t >= 1 && t <= total) out[n++] = t;
        }
        if (n > 0) return n;
    }
    for (int i = 1; i <= total; i++) out[n++] = i;
    return n;
}

static bool tag_active(const IpcMonitor *m, int tag) {
    if (!m) return false;
    for (int i = 0; i < m->active_tag_count; i++)
        if (m->active_tags[i] == tag) return true;
    return false;
}

/* Tags are 1-based; monitor->tags[] is a 0-based array, so match on .index. */
static bool tag_urgent(const IpcMonitor *m, int tag) {
    if (!m) return false;
    for (int i = 0; i < m->tag_count && i < 32; i++)
        if (m->tags[i].index == tag) return m->tags[i].is_urgent;
    return false;
}

/* Only clients on this bar's monitor count towards occupancy. */
static bool tag_occupied(Bar *bar, int tag) {
    const BarState *st = bar_state(bar);
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (c->monitor[0] && st->monitor_name[0] &&
            strcmp(c->monitor, st->monitor_name) != 0)
            continue;
        for (int t = 0; t < c->tag_count; t++)
            if (c->tags[t] == tag) return true;
    }
    return false;
}

static int tl_measure(Widget *w, int h) {
    (void)h;
    TaglistData *d = w->data;
    int tags[TL_MAX_TAGS];
    int n = display_tags(w->bar, d, tags, TL_MAX_TAGS);
    if (w->upright) {
        int row_h = bar_upright_row_height(bar_bcfg(w->bar));
        return n > 0 ? n * row_h + (n - 1) * d->padding : 0;
    }
    return n > 0 ? n * d->tag_width + (n - 1) * d->padding : 0;
}

static void tl_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    TaglistData *d = w->data;
    Bar *bar = w->bar;
    const IpcMonitor *m = bar_monitor(bar);
    PangoLayout *layout = bar_layout(bar);
    int tags[TL_MAX_TAGS];
    int n = display_tags(bar, d, tags, TL_MAX_TAGS);
    bool up = w->upright;
    int row_h = up ? bar_upright_row_height(bar_bcfg(bar)) : h;

    for (int i = 0; i < n; i++) {
        int tag = tags[i];
        bool active = tag_active(m, tag);
        bool urgent = tag_urgent(m, tag);
        bool occupied = tag_occupied(bar, tag);
        int sw = up ? w->width : d->tag_width;
        int sh = up ? row_h : h;
        int bx = up ? x : x + i * (d->tag_width + d->padding);
        int by = up ? y + i * (row_h + d->padding)
                    : y + (h - (sh - 8 < 8 ? 8 : sh - 8)) / 2;
        int rect_h = sh - 8;
        if (rect_h < 8) rect_h = 8;
        /* Pill geometry: the tag rect inset by the pill margins. */
        int dx = bx + d->pill_margin_x;
        int dw = sw - 2 * d->pill_margin_x;
        if (dw < 1) dw = 1;
        int dh = rect_h - 2 * d->pill_margin_y;
        if (dh < 4) dh = 4;
        int dy = by + d->pill_margin_y;

        const char *bg = active ? d->active_bg
                        : urgent ? d->urgent_bg : d->inactive_bg;
        const char *fg = active ? d->active_fg
                        : urgent ? d->urgent_fg : d->inactive_fg;
        double r, g, b, a;
        if (parse_color_bg(bg, widget_eff_bg_opacity(w), &r, &g, &b, &a) &&
            a > 0.0) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, dx, dy, dw, dh, d->radius);
            cairo_fill(cr);
        }
        /* Hover highlight on a non-active tag (brighter fill + outline). */
        if (!active && tag == d->hover_tag) {
            draw_rounded_rect(cr, dx, dy, dw, dh, d->radius);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.28);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
        /* Optional 1px outline around the active tag, stroked after its fill
         * and hover highlight. */
        if (active && d->border &&
            parse_color(d->border_color, &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            cairo_set_line_width(cr, 1.0);
            draw_rounded_rect(cr, dx + 0.5, dy + 0.5, dw - 1, dh - 1,
                              d->radius);
            cairo_stroke(cr);
        }
        /* Optional rounded underline near the bottom of the active tag's
         * pill (width = pill width - 8). */
        if (active && d->underline &&
            parse_color(d->underline_color, &r, &g, &b, &a)) {
            int uw = dw - 8;
            if (uw < 1) uw = dw > 1 ? dw - 1 : dw;
            int ux = dx + (dw - uw) / 2;
            int uy = dy + dh - d->underline_height - 2;
            if (uy < dy) uy = dy;
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, ux, uy, uw, d->underline_height,
                              d->underline_height / 2.0);
            cairo_fill(cr);
        }
        if (occupied) {
            if (parse_color(d->occupied_fg, &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                cairo_arc(cr, bx + sw / 2.0, by + rect_h - 4, 2.0,
                          0, 2 * 3.14159265358979);
                cairo_fill(cr);
            }
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", tag);
        draw_text(cr, layout, buf, bx, by, sw, rect_h, fg, true);
    }
}

static int tl_tag_at(Widget *w, int x, int y);

static bool tl_click(Widget *w, uint32_t button, int x, int y) {
    if (button != BTN_LEFT && button != BTN_RIGHT) return false;
    if (bar_dropdown_is_open(w->bar) && bar_dropdown_owner(w->bar) == w)
        bar_dropdown_close(w->bar);
    int tag = tl_tag_at(w, x, y);
    if (tag <= 0) return false;
    const char *fn = (button == BTN_LEFT) ? "view" : "toggleview";
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "%s,%d", fn, tag);
    backend_dispatch(bar_backend(w->bar), cmd);
    bar_redraw(w->bar);
    return true;
}

/* Tag number under widget-local coordinates, or -1 when over the gap or
 * outside. Mirrors the slot formula in tl_draw. Upright rows are
 * `row_h` tall with `padding` between them. */
static int tl_tag_at(Widget *w, int x, int y) {
    TaglistData *d = w->data;
    bool up = w->upright;
    int step, slot, pos;
    if (up) {
        step = bar_upright_row_height(bar_bcfg(w->bar)) + d->padding;
        slot = bar_upright_row_height(bar_bcfg(w->bar));
        pos = y;
    } else {
        step = d->tag_width + d->padding;
        slot = d->tag_width;
        pos = x;
    }
    if (step <= 0 || pos < 0) return -1;
    int tags[TL_MAX_TAGS];
    int n = display_tags(w->bar, d, tags, TL_MAX_TAGS);
    int idx = pos / step;
    if (idx < 0 || idx >= n) return -1;
    if (pos - idx * step >= slot) return -1; /* gap between tags */
    return tags[idx];
}

/* Bar-space anchor (logical-axis start) of `tag`; falls back to w->x. */
static int tl_tag_x(Widget *w, int tag) {
    TaglistData *d = w->data;
    int step = w->upright
                   ? bar_upright_row_height(bar_bcfg(w->bar)) + d->padding
                   : d->tag_width + d->padding;
    int tags[TL_MAX_TAGS];
    int n = display_tags(w->bar, d, tags, TL_MAX_TAGS);
    for (int i = 0; i < n; i++)
        if (tags[i] == tag) return w->x + i * step;
    return w->x;
}

/* ------------------------------------------------------------------ */
/* Tag preview drop-down (workspace geometry minimap + window icons)   */
/* ------------------------------------------------------------------ */

static bool client_on_tag(Bar *bar, const IpcClient *c, int tag) {
    const BarState *st = bar_state(bar);
    if (c->monitor[0] && st->monitor_name[0] &&
        strcmp(c->monitor, st->monitor_name) != 0)
        return false;
    for (int t = 0; t < c->tag_count; t++)
        if (c->tags[t] == tag) return true;
    return false;
}

static const char *tag_layout_name(const IpcMonitor *m, int tag) {
    if (!m) return NULL;
    for (int i = 0; i < m->tag_count && i < 32; i++) {
        if (m->tags[i].index == tag && m->tags[i].layout[0])
            return m->tags[i].layout;
    }
    return NULL;
}

/* Compute the minimap geometry box inside a drop-down of size (dd_w, dd_h). */
static void tl_preview_map_box(Bar *bar, int dd_w, int *map_x, int *map_y,
                               int *map_w, int *map_h) {
    const IpcMonitor *m = bar_monitor(bar);
    int mon_w = (m && m->width > 0) ? m->width : 1920;
    int mon_h = (m && m->height > 0) ? m->height : 1080;
    int mw = dd_w - 2 * TL_DD_PAD;
    if (mw < 40) mw = 40;
    int mh = (int)((double)mw * (double)mon_h / (double)mon_w + 0.5);
    if (mh < 60) mh = 60;
    if (mh > 360) mh = 360;
    if (map_x) *map_x = TL_DD_PAD;
    if (map_y) *map_y = TL_DD_PAD + TL_DD_HDR_H + 6;
    if (map_w) *map_w = mw;
    if (map_h) *map_h = mh;
}

/* Map a client onto the minimap box. When a client has no compositor geometry
 * yet (width/height <= 0), place it in a simple fallback grid so its icon is
 * still visible. */
static TagPreviewRect tl_client_rect(const IpcMonitor *m, const IpcClient *c,
                                     int fallback_idx, int fallback_total,
                                     int map_x, int map_y, int map_w, int map_h) {
    int mon_x = m ? m->x : 0;
    int mon_y = m ? m->y : 0;
    int mon_w = (m && m->width > 0) ? m->width : 1920;
    int mon_h = (m && m->height > 0) ? m->height : 1080;
    if (c->width > 0 && c->height > 0) {
        return tag_preview_map_rect(mon_x, mon_y, mon_w, mon_h,
                                    c->x, c->y, c->width, c->height,
                                    map_x, map_y, map_w, map_h);
    }
    if (fallback_total < 1) fallback_total = 1;
    int cols = 1;
    while (cols * cols < fallback_total) cols++;
    int rows = (fallback_total + cols - 1) / cols;
    int col = fallback_idx % cols;
    int row = fallback_idx / cols;
    int cell_w = map_w / cols;
    int cell_h = map_h / rows;
    TagPreviewRect r;
    r.x = map_x + col * cell_w + 2;
    r.y = map_y + row * cell_h + 2;
    r.w = cell_w > 4 ? cell_w - 4 : cell_w;
    r.h = cell_h > 4 ? cell_h - 4 : cell_h;
    return r;
}

/* Z-order bucket for minimap drawing/hit-testing:
 * 0 = tiled non-focused, 1 = floating non-focused, 2 = focused. */
static int tl_client_layer(const IpcClient *c) {
    if (c->is_focused) return 2;
    if (c->is_floating) return 1;
    return 0;
}

static void tl_dropdown_size(Widget *w, int *width, int *height) {
    TaglistData *d = w->data;
    if (d->dd_tag <= 0) {
        *width = 0;
        *height = 0;
        return;
    }
    int mw = 0, mh = 0;
    tl_preview_map_box(w->bar, d->preview_width, NULL, NULL, &mw, &mh);
    const BarState *st = bar_state(w->bar);
    bool has_min = false;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (client_on_tag(w->bar, c, d->dd_tag) && c->is_minimized) {
            has_min = true;
            break;
        }
    }
    *width = d->preview_width;
    *height = TL_DD_PAD + TL_DD_HDR_H + 6 + mh +
              (has_min ? (6 + TL_DD_MIN_H) : 0) + TL_DD_PAD;
}

static void tl_dropdown_draw(Widget *w, cairo_t *cr, int width, int height) {
    TaglistData *d = w->data;
    Bar *bar = w->bar;
    if (d->dd_tag <= 0) return;
    const BarState *st = bar_state(bar);
    const IpcMonitor *m = bar_monitor(bar);
    PangoLayout *layout = bar_dd_layout(bar);
    double r, g, b, a;

    /* Background + subtle border. */
    int dd_bg_op = bar_dd_bg_opacity(bar, w);
    if (parse_color_bg("#1d1a16f5", dd_bg_op, &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 6);
        cairo_fill(cr);
    }
    if (dd_bg_op != 0) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
        cairo_set_line_width(cr, 1.0);
        draw_rounded_rect(cr, 0.5, 0.5, width - 1, height - 1, 6);
        cairo_stroke(cr);
    }

    /* Count clients on this tag. */
    int total_clients = 0;
    int visible_clients = 0;
    int min_clients = 0;
    int fallback_total = 0;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!client_on_tag(bar, c, d->dd_tag)) continue;
        total_clients++;
        if (c->is_minimized) {
            min_clients++;
        } else {
            visible_clients++;
            if (c->width <= 0 || c->height <= 0) fallback_total++;
        }
    }

    /* Header row: "Tag N [· layout]" on left, window count on right. */
    bool active = tag_active(m, d->dd_tag);
    bool urgent = tag_urgent(m, d->dd_tag);
    const char *hdr_fg = active ? d->active_bg
                       : urgent ? d->urgent_bg : "#e0e0e0";
    const char *lay = tag_layout_name(m, d->dd_tag);
    char hdr[64];
    if (lay)
        snprintf(hdr, sizeof(hdr), "Tag %d · %s", d->dd_tag, lay);
    else
        snprintf(hdr, sizeof(hdr), "Tag %d", d->dd_tag);

    char cnt[32];
    if (total_clients == 0)
        snprintf(cnt, sizeof(cnt), "empty");
    else if (total_clients == 1)
        snprintf(cnt, sizeof(cnt), "1 window");
    else
        snprintf(cnt, sizeof(cnt), "%d windows", total_clients);

    int hdr_w = width - 2 * TL_DD_PAD;
    int cnt_w = 84;
    if (cnt_w > hdr_w / 2) cnt_w = hdr_w / 2;
    draw_text(cr, layout, hdr, TL_DD_PAD, TL_DD_PAD, hdr_w - cnt_w - 4,
              TL_DD_HDR_H, hdr_fg, false);
    draw_text(cr, layout, cnt, width - TL_DD_PAD - cnt_w, TL_DD_PAD, cnt_w,
              TL_DD_HDR_H, "#8a8a8a", true);

    /* Monitor geometry minimap canvas. */
    int map_x = 0, map_y = 0, map_w = 0, map_h = 0;
    tl_preview_map_box(bar, width, &map_x, &map_y, &map_w, &map_h);

    if (parse_color_bg("#141210ff", dd_bg_op, &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, map_x, map_y, map_w, map_h, 4);
        cairo_fill(cr);
    }
    cairo_set_source_rgba(cr, 1, 1, 1, 0.16);
    cairo_set_line_width(cr, 1.0);
    draw_rounded_rect(cr, map_x + 0.5, map_y + 0.5, map_w - 1, map_h - 1, 4);
    cairo_stroke(cr);

    if (visible_clients == 0) {
        draw_text(cr, layout, min_clients ? "All minimized" : "Empty",
                  map_x, map_y, map_w, map_h, "#6a6a6a", true);
    } else {
        cairo_save(cr);
        draw_rounded_rect(cr, map_x + 1, map_y + 1, map_w - 2, map_h - 2, 3);
        cairo_clip(cr);

        for (int pass = 0; pass < 3; pass++) {
            int fb_idx = 0;
            for (int i = 0; i < st->client_count; i++) {
                const IpcClient *c = &st->clients[i];
                if (!client_on_tag(bar, c, d->dd_tag) || c->is_minimized)
                    continue;
                int my_fb = fb_idx;
                if (c->width <= 0 || c->height <= 0) fb_idx++;
                if (tl_client_layer(c) != pass) continue;

                TagPreviewRect rc = tl_client_rect(m, c, my_fb, fallback_total,
                                                   map_x, map_y, map_w, map_h);
                if (rc.w <= 0 || rc.h <= 0) continue;

                bool hovered = (c->id == d->dd_hover_client_id);
                const char *fill_col = "#ffffff18";
                const char *stroke_col = "#ffffff44";
                double line_w = 1.0;
                if (hovered) {
                    fill_col = "#83e0f23c";
                    stroke_col = "#83e0f2ee";
                    line_w = 1.5;
                } else if (c->is_focused) {
                    fill_col = "#83e0f228";
                    stroke_col = "#83e0f2cc";
                    line_w = 1.5;
                } else if (c->is_urgent) {
                    fill_col = "#e06c7538";
                    stroke_col = "#e06c75cc";
                    line_w = 1.5;
                }

                double rad = (rc.w >= 10 && rc.h >= 10) ? 3.0 : 1.0;
                if (parse_color(fill_col, &r, &g, &b, &a)) {
                    cairo_set_source_rgba(cr, r, g, b, a);
                    draw_rounded_rect(cr, rc.x, rc.y, rc.w, rc.h, rad);
                    cairo_fill(cr);
                }
                if (parse_color(stroke_col, &r, &g, &b, &a)) {
                    cairo_set_source_rgba(cr, r, g, b, a);
                    cairo_set_line_width(cr, line_w);
                    draw_rounded_rect(cr, rc.x + 0.5, rc.y + 0.5,
                                      rc.w - 1, rc.h - 1, rad);
                    cairo_stroke(cr);
                }

                /* Centered window icon scaled to fit the geometry box. */
                if (rc.w >= 10 && rc.h >= 10) {
                    int isz = (rc.w < rc.h ? rc.w : rc.h) - 6;
                    if (isz > 24) isz = 24;
                    if (isz < 10) isz = 10;
                    if (isz > rc.w - 2) isz = rc.w - 2;
                    if (isz > rc.h - 2) isz = rc.h - 2;
                    cairo_surface_t *icon =
                        icon_lookup_app(c->appid, c->title, isz, "app");
                    if (icon && isz > 0) {
                        render_icon_fit(cr, icon,
                                        rc.x + (rc.w - isz) / 2.0,
                                        rc.y + (rc.h - isz) / 2.0,
                                        isz, isz);
                    }
                }
            }
        }
        cairo_restore(cr);
    }

    /* Optional minimized-windows strip at the bottom. */
    if (min_clients > 0) {
        int my = map_y + map_h + 6;
        draw_text(cr, layout, "min:", TL_DD_PAD, my, 32, TL_DD_MIN_H,
                  "#8a8a8a", false);
        int ix = TL_DD_PAD + 34;
        int isz = 16;
        for (int i = 0; i < st->client_count; i++) {
            const IpcClient *c = &st->clients[i];
            if (!client_on_tag(bar, c, d->dd_tag) || !c->is_minimized)
                continue;
            if (ix + isz > width - TL_DD_PAD) break;
            cairo_surface_t *icon =
                icon_lookup_app(c->appid, c->title, isz, "app");
            if (icon) {
                cairo_save(cr);
                render_icon_fit(cr, icon, ix, my + (TL_DD_MIN_H - isz) / 2.0,
                                isz, isz);
                cairo_restore(cr);
            }
            ix += isz + 4;
        }
    }
}

/* Hit-test a client inside the tag preview minimap (reverse z-order so top
 * windows win). Returns client id or 0 when no window was hit. */
static int tl_dropdown_client_at(Widget *w, int x, int y) {
    TaglistData *d = w->data;
    Bar *bar = w->bar;
    if (d->dd_tag <= 0 || x < 0 || y < 0) return 0;
    int dd_w = bar_dropdown_width(bar);
    if (dd_w <= 0) dd_w = d->preview_width;
    int map_x = 0, map_y = 0, map_w = 0, map_h = 0;
    tl_preview_map_box(bar, dd_w, &map_x, &map_y, &map_w, &map_h);
    if (x < map_x || x >= map_x + map_w || y < map_y || y >= map_y + map_h)
        return 0;

    const BarState *st = bar_state(bar);
    const IpcMonitor *m = bar_monitor(bar);
    int fallback_total = 0;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (client_on_tag(bar, c, d->dd_tag) && !c->is_minimized &&
            (c->width <= 0 || c->height <= 0))
            fallback_total++;
    }

    for (int pass = 2; pass >= 0; pass--) {
        int fb_idx = 0;
        for (int i = 0; i < st->client_count; i++) {
            const IpcClient *c = &st->clients[i];
            if (!client_on_tag(bar, c, d->dd_tag) || c->is_minimized) continue;
            int my_fb = fb_idx;
            if (c->width <= 0 || c->height <= 0) fb_idx++;
            if (tl_client_layer(c) != pass) continue;
            TagPreviewRect rc = tl_client_rect(m, c, my_fb, fallback_total,
                                               map_x, map_y, map_w, map_h);
            if (x >= rc.x && x < rc.x + rc.w && y >= rc.y && y < rc.y + rc.h)
                return c->id;
        }
    }
    return 0;
}

static void tl_dropdown_motion(Widget *w, int x, int y) {
    TaglistData *d = w->data;
    d->dd_hover_client_id = tl_dropdown_client_at(w, x, y);
}

static bool tl_dropdown_click(Widget *w, uint32_t button, int x, int y) {
    TaglistData *d = w->data;
    Bar *bar = w->bar;
    if (button != BTN_LEFT || d->dd_tag <= 0) return false;
    int tag = d->dd_tag;
    int cid = tl_dropdown_client_at(w, x, y);
    char cmd[80];
    snprintf(cmd, sizeof(cmd), "view,%d", tag);
    backend_dispatch(bar_backend(bar), cmd);
    if (cid > 0) {
        snprintf(cmd, sizeof(cmd), "focusid client,%d", cid);
        backend_dispatch(bar_backend(bar), cmd);
    }
    bar_dropdown_close(bar);
    bar_redraw(bar);
    return true;
}

static void tl_dropdown_close(Widget *w) {
    TaglistData *d = w->data;
    d->dd_tag = 0;
    d->dd_hover_client_id = 0;
}

static void tl_open_preview(Widget *w, int tag) {
    TaglistData *d = w->data;
    Bar *bar = w->bar;
    if (tag <= 0) return;
    int anchor_x = tl_tag_x(w, tag);
    if (bar_dropdown_is_open(bar)) bar_dropdown_close(bar);
    d->dd_tag = tag;
    d->dd_hover_client_id = 0;
    bar_dropdown_open_hover_at(bar, w, anchor_x);
    bar_dropdown_set_autohide_delay(bar, d->preview_autohide_delay_ms);
}

static void tl_update_hover_preview(Widget *w, int tag) {
    TaglistData *d = w->data;
    Bar *bar = w->bar;
    if (!d->preview_hover) return;
    bool dd_ours = bar_dropdown_is_open(bar) && bar_dropdown_owner(bar) == w;

    if (tag <= 0) {
        d->hover_preview_tag = 0;
        d->hover_at = 0;
        w->next_tick = 0;
        if (dd_ours)
            bar_dropdown_defer_close(bar, d->preview_autohide_delay_ms);
        return;
    }

    if (dd_ours) {
        if (d->dd_tag == tag) {
            bar_dropdown_cancel_close(bar);
            d->hover_preview_tag = 0;
            d->hover_at = 0;
            w->next_tick = 0;
            return;
        }
        /* Cursor moved to another tag while preview is open: switch immediately. */
        d->hover_preview_tag = 0;
        d->hover_at = 0;
        w->next_tick = 0;
        tl_open_preview(w, tag);
        return;
    }

    if (d->hover_preview_tag == tag) return;
    if (d->preview_delay_ms <= 0) {
        d->hover_preview_tag = 0;
        d->hover_at = 0;
        w->next_tick = 0;
        tl_open_preview(w, tag);
        return;
    }
    d->hover_preview_tag = tag;
    d->hover_at = render_now_ms() + d->preview_delay_ms;
    w->next_tick = d->hover_at;
}

static void tl_hover_enter(Widget *w, int x, int y) {
    int tag = tl_tag_at(w, x, y);
    tl_update_hover_preview(w, tag);
}

static void tl_motion(Widget *w, int x, int y) {
    TaglistData *d = w->data;
    int tag = tl_tag_at(w, x, y);
    if (tag != d->hover_tag) {
        d->hover_tag = tag;
        bar_redraw(w->bar);
    }
    tl_update_hover_preview(w, tag);
}

static void tl_hover_leave(Widget *w) {
    TaglistData *d = w->data;
    if (d->hover_tag != -1) {
        d->hover_tag = -1;
        bar_redraw(w->bar);
    }
    d->hover_preview_tag = 0;
    d->hover_at = 0;
    w->next_tick = 0;
    if (d->preview_hover && bar_dropdown_is_open(w->bar) &&
        bar_dropdown_owner(w->bar) == w)
        bar_dropdown_defer_close(w->bar, d->preview_autohide_delay_ms);
}

static void tl_tick(Widget *w, long long now_ms) {
    TaglistData *d = w->data;
    if (!d->hover_preview_tag || now_ms < d->hover_at) {
        w->next_tick = d->hover_preview_tag ? d->hover_at : 0;
        return;
    }
    int tag = d->hover_preview_tag;
    d->hover_preview_tag = 0;
    d->hover_at = 0;
    w->next_tick = 0;
    if (bar_dropdown_is_open(w->bar) && bar_dropdown_owner(w->bar) == w &&
        d->dd_tag == tag)
        return;
    tl_open_preview(w, tag);
}

static void tl_scroll(Widget *w, int axis, int delta) {
    if (axis != 0 || delta == 0) return;
    TaglistData *d = w->data;
    Bar *bar = w->bar;
    const IpcMonitor *m = bar_monitor(bar);
    int tags[TL_MAX_TAGS];
    int n = display_tags(bar, d, tags, TL_MAX_TAGS);
    if (n <= 0) return;
    /* Step through the displayed subset, starting from the active tag's
     * display position (0 if the active tag is not in the subset). */
    int pos = 0;
    int cur = (m && m->active_tag_count > 0) ? m->active_tags[0] : 0;
    for (int i = 0; i < n; i++)
        if (tags[i] == cur) { pos = i; break; }
    int next = pos + (delta > 0 ? 1 : -1);
    if (next < 0) next = n - 1;
    if (next >= n) next = 0;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "view,%d", tags[next]);
    backend_dispatch(bar_backend(bar), cmd);
    bar_redraw(bar);
}

static void tl_destroy(Widget *w) {
    TaglistData *d = w->data;
    if (d) { free(d->tags); free(d); }
}

/* Parse the "tags" option into an explicit subset. Accepts comma- and/or
 * space-separated tag numbers ("1,2,5", "1 2 5", "1, 2, 5"). A digits-only
 * value such as "5" means "first 5 tags" (backwards compatibility). Empty or
 * invalid input leaves the subset unset (= all tags). */
static void parse_tags_option(const char *s, TaglistData *d) {
    if (!s || !*s) return;

    bool digits_only = true;
    for (const char *p = s; *p; p++)
        if (*p < '0' || *p > '9') { digits_only = false; break; }

    if (digits_only) {
        long v = strtol(s, NULL, 10);
        if (v < 1) return;
        int n = (int)(v > TL_MAX_TAGS ? TL_MAX_TAGS : v);
        int *list = calloc((size_t)n, sizeof(*list));
        if (!list) return;
        for (int i = 0; i < n; i++) list[i] = i + 1;
        d->tags = list;
        d->n_tags = n;
        return;
    }

    char *copy = strdup(s);
    if (!copy) return;
    for (char *p = copy; *p; p++)
        if (*p == ',') *p = ' ';
    int *list = calloc(TL_MAX_TAGS, sizeof(*list));
    if (list) {
        int n = 0;
        for (char *tok = strtok(copy, " \t"); tok; tok = strtok(NULL, " \t")) {
            bool ok = tok[0] != '\0';
            for (char *p = tok; *p; p++)
                if (*p < '0' || *p > '9') { ok = false; break; }
            if (!ok) continue;
            long v = strtol(tok, NULL, 10);
            if (v < 1 || v > 100000) continue;
            if (n >= TL_MAX_TAGS) break;
            list[n++] = (int)v;
        }
        if (n > 0) {
            d->tags = list;
            d->n_tags = n;
        } else {
            free(list);
        }
    }
    free(copy);
}

Widget *taglist_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    TaglistData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "taglist");
    w->bar = bar;
    w->data = d;
    w->width_min = 40;

    d->hover_tag = -1;
    d->tag_width = widget_opt_int(cfg, "taglist", "tag_width", 26);
    d->padding = widget_opt_int(cfg, "taglist", "spacing", 2);
    d->radius = widget_opt_int(cfg, "taglist", "radius", 4);
    parse_tags_option(widget_opt_str(cfg, "taglist", "tags", ""), d);
    snprintf(d->active_bg, sizeof(d->active_bg), "%s",
             widget_opt_str(cfg, "taglist", "active_bg", "#83e0f2"));
    snprintf(d->inactive_bg, sizeof(d->inactive_bg), "%s",
             widget_opt_str(cfg, "taglist", "inactive_bg", "#2a2a2a"));
    snprintf(d->urgent_bg, sizeof(d->urgent_bg), "%s",
             widget_opt_str(cfg, "taglist", "urgent_bg", "#e06c75"));
    snprintf(d->active_fg, sizeof(d->active_fg), "%s",
             widget_opt_str(cfg, "taglist", "active_fg", "#201b14"));
    snprintf(d->inactive_fg, sizeof(d->inactive_fg), "%s",
             widget_opt_str(cfg, "taglist", "inactive_fg", "#d4d4d4"));
    snprintf(d->urgent_fg, sizeof(d->urgent_fg), "%s",
             widget_opt_str(cfg, "taglist", "urgent_fg", "#201b14"));
    snprintf(d->occupied_fg, sizeof(d->occupied_fg), "%s",
             widget_opt_str(cfg, "taglist", "occupied_fg", "#83e0f2"));
    d->underline = widget_opt_bool(cfg, "taglist", "underline", false);
    d->underline_height = widget_opt_int(cfg, "taglist", "underline_height", 2);
    if (d->underline_height < 1) d->underline_height = 1;
    if (d->underline_height > 6) d->underline_height = 6;
    snprintf(d->underline_color, sizeof(d->underline_color), "%s",
             widget_opt_str(cfg, "taglist", "underline_color", d->active_bg));
    d->border = widget_opt_bool(cfg, "taglist", "border", false);
    snprintf(d->border_color, sizeof(d->border_color), "%s",
             widget_opt_str(cfg, "taglist", "border_color", "#ffffff30"));
    {
        const BarCfg *bc = bar_bcfg(bar);
        d->pill_margin_x = widget_opt_int(cfg, "taglist", "pill_margin_x",
                                          bc ? bc->pill_margin_x : 0);
        d->pill_margin_y = widget_opt_int(cfg, "taglist", "pill_margin_y",
                                          bc ? bc->pill_margin_y : 0);
        if (d->pill_margin_x < 0) d->pill_margin_x = 0;
        if (d->pill_margin_x > 31) d->pill_margin_x = 31;
        if (d->pill_margin_y < 0) d->pill_margin_y = 0;
        if (d->pill_margin_y > 31) d->pill_margin_y = 31;
    }
    const char *preview = widget_opt_str(cfg, "taglist", "preview", "false");
    d->preview_hover = tl_str_ieq(preview, "true") ||
                       tl_str_ieq(preview, "1") ||
                       tl_str_ieq(preview, "yes") ||
                       tl_str_ieq(preview, "hover") ||
                       tl_str_ieq(preview, "hover-open");
    d->preview_delay_ms = widget_opt_int(cfg, "taglist", "preview_delay_ms", 350);
    if (d->preview_delay_ms < 0) d->preview_delay_ms = 0;
    if (config_widget_opt(cfg, "taglist", "preview-autohide-delay"))
        d->preview_autohide_delay_ms =
            widget_opt_int(cfg, "taglist", "preview-autohide-delay", 300);
    else if (config_widget_opt(cfg, "taglist", "preview_autohide_delay_ms"))
        d->preview_autohide_delay_ms =
            widget_opt_int(cfg, "taglist", "preview_autohide_delay_ms", 300);
    else
        d->preview_autohide_delay_ms =
            widget_opt_int(cfg, "taglist", "preview_autohide_delay", 300);
    if (d->preview_autohide_delay_ms < 0) d->preview_autohide_delay_ms = 0;
    d->preview_width = widget_opt_int(cfg, "taglist", "preview_width", 240);
    if (d->preview_width < 140) d->preview_width = 140;
    if (d->preview_width > 640) d->preview_width = 640;

    static const struct WidgetOps ops = {
        .measure = tl_measure,
        .draw = tl_draw,
        .click = tl_click,
        .scroll = tl_scroll,
        .tick = tl_tick,
        .dropdown_size = tl_dropdown_size,
        .dropdown_draw = tl_dropdown_draw,
        .dropdown_click = tl_dropdown_click,
        .dropdown_motion = tl_dropdown_motion,
        .dropdown_close = tl_dropdown_close,
        .hover_enter = tl_hover_enter,
        .motion = tl_motion,
        .hover_leave = tl_hover_leave,
        .destroy = tl_destroy,
        .multi_item_dropdown = true,
        .topics = STATEBUS_TOPIC_MONITORS | STATEBUS_TOPIC_CLIENTS,
    };
    w->ops = &ops;
    return w;
}
