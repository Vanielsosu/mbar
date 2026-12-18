/* taglist.c — tag indicators with occupancy badges. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/statebus.h"
#include "render.h"
#include "widget_int.h"

#define TL_MAX_TAGS 64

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
} TaglistData;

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
    return n * (d->tag_width + d->padding);
}

static void tl_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    (void)y;
    TaglistData *d = w->data;
    Bar *bar = w->bar;
    const IpcMonitor *m = bar_monitor(bar);
    PangoLayout *layout = bar_layout(bar);
    int tags[TL_MAX_TAGS];
    int n = display_tags(bar, d, tags, TL_MAX_TAGS);
    int rect_h = h - 8;
    if (rect_h < 8) rect_h = 8;

    for (int i = 0; i < n; i++) {
        int tag = tags[i];
        bool active = tag_active(m, tag);
        bool urgent = tag_urgent(m, tag);
        bool occupied = tag_occupied(bar, tag);
        int bx = x + i * (d->tag_width + d->padding);
        int by = y + (h - rect_h) / 2;
        /* Pill geometry: the tag rect inset by the pill margins. */
        int dx = bx + d->pill_margin_x;
        int dw = d->tag_width - 2 * d->pill_margin_x;
        if (dw < 1) dw = 1;
        int dh = rect_h - 2 * d->pill_margin_y;
        if (dh < 4) dh = 4;
        int dy = by + d->pill_margin_y;

        const char *bg = active ? d->active_bg
                        : urgent ? d->urgent_bg : d->inactive_bg;
        const char *fg = active ? d->active_fg
                        : urgent ? d->urgent_fg : d->inactive_fg;
        double r, g, b, a;
        if (parse_color(bg, &r, &g, &b, &a)) {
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
                cairo_arc(cr, bx + d->tag_width / 2.0, by + rect_h - 4, 2.0,
                          0, 2 * 3.14159265358979);
                cairo_fill(cr);
            }
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", tag);
        draw_text(cr, layout, buf, bx, by, d->tag_width, rect_h, fg, true);
    }
}

static bool tl_click(Widget *w, uint32_t button, int x, int y) {
    (void)y;
    if (button != BTN_LEFT && button != BTN_RIGHT) return false;
    TaglistData *d = w->data;
    int step = d->tag_width + d->padding;
    if (step <= 0) return false;
    int tags[TL_MAX_TAGS];
    int n = display_tags(w->bar, d, tags, TL_MAX_TAGS);
    int idx = x / step;
    if (idx < 0 || idx >= n) return false;
    const char *fn = (button == BTN_LEFT) ? "view" : "toggleview";
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "%s,%d", fn, tags[idx]);
    backend_dispatch(bar_backend(w->bar), cmd);
    bar_redraw(w->bar);
    return true;
}

/* Tag number under widget-local x, or -1 when over the gap/outside. Mirrors
 * the slot formula in tl_draw/tl_click: slot i starts at
 * i * (tag_width + padding) and is tag_width wide. */
static int tl_tag_at(Widget *w, int x) {
    TaglistData *d = w->data;
    int step = d->tag_width + d->padding;
    if (step <= 0 || x < 0) return -1;
    int tags[TL_MAX_TAGS];
    int n = display_tags(w->bar, d, tags, TL_MAX_TAGS);
    int idx = x / step;
    if (idx < 0 || idx >= n) return -1;
    if (x - idx * step >= d->tag_width) return -1; /* gap between tags */
    return tags[idx];
}

static void tl_motion(Widget *w, int x, int y) {
    (void)y;
    TaglistData *d = w->data;
    int tag = tl_tag_at(w, x);
    if (tag == d->hover_tag) return;
    d->hover_tag = tag;
    bar_redraw(w->bar);
}

static void tl_hover_leave(Widget *w) {
    TaglistData *d = w->data;
    if (d->hover_tag == -1) return;
    d->hover_tag = -1;
    bar_redraw(w->bar);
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

    static const struct WidgetOps ops = {
        .measure = tl_measure,
        .draw = tl_draw,
        .click = tl_click,
        .scroll = tl_scroll,
        .motion = tl_motion,
        .hover_leave = tl_hover_leave,
        .destroy = tl_destroy,
        .topics = STATEBUS_TOPIC_MONITORS,
    };
    w->ops = &ops;
    return w;
}
