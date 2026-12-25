/* notifications.c widget — bell counter with a history drop-down. */

#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/statebus.h"
#include "icon.h"
#include "notify.h"
#include "render.h"
#include "widget_int.h"

#define DD_W 380
#define DD_HEADER 42
#define DD_ITEM_H 58
#define DD_CLEAR_X(w) ((w) - 96)
#define DD_DND_X(w)   ((w) - 168)
#define DD_DND_W      62

typedef struct {
    int padding;
    int radius;
    int icon_size;
    int spacing;
    char icon[64];
    char fg[32];
    char bg[32];
    char muted_fg[32];
    char badge_fg[32];
    int hover_idx; /* history row under the pointer in the drop-down, -1 */
} NotifWidgetData;

static int nw_unread(void) {
    Notify *n = notify_global();
    return n ? notify_unread(n) : 0;
}

static bool nw_dnd(void) {
    return notify_get_dnd(notify_global());
}

/* Rows shown in the drop-down: configured [notifications] max_items (clamped
 * by notify_max_items) and never more than the stored history. */
static int nw_max_rows(Notify *n, int total) {
    int rows = n ? notify_max_items(n) : 0;
    if (rows < 1) rows = 1;
    return total < rows ? total : rows;
}

static void nw_count_text(int unread, char *buf, size_t len) {
    snprintf(buf, len, "%d", unread > 99 ? 99 : unread);
}

static int nw_measure(Widget *w, int h) {
    (void)h;
    NotifWidgetData *d = w->data;
    if (w->upright)
        return bar_upright_row_height(bar_bcfg(w->bar));
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    if (icon_named(d->icon, sz)) {
        int unread = nw_unread();
        int total = sz;
        if (unread > 0) {
            char buf[16];
            nw_count_text(unread, buf, sizeof(buf));
            PangoLayout *layout = bar_layout(w->bar);
            pango_layout_set_font_description(layout, bar_font(w->bar));
            pango_layout_set_width(layout, -1);
            pango_layout_set_text(layout, buf, -1);
            int tw = 0;
            pango_layout_get_pixel_size(layout, &tw, NULL);
            total += d->spacing + tw;
        }
        return total + d->padding * 2;
    }
    return sz + d->padding * 2;
}

static void nw_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    NotifWidgetData *d = w->data;
    int unread = nw_unread();
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    int cx = x + d->padding;
    int cy = y + (h - sz) / 2;
    double r, g, b, a;

    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, h,
                   d->radius);

    if (icon_named(d->icon, sz)) {
        bool dnd = nw_dnd();
        const char *fg = (!dnd && unread > 0) ? d->fg : d->muted_fg;
        icon_draw(cr, d->icon, sz, cx, cy, fg);
        if (unread > 0) {
            char buf[16];
            nw_count_text(unread, buf, sizeof(buf));
            PangoLayout *layout = bar_layout(w->bar);
            pango_layout_set_font_description(layout, bar_font(w->bar));
            pango_layout_set_width(layout, -1);
            pango_layout_set_text(layout, buf, -1);
            int tw = 0;
            pango_layout_get_pixel_size(layout, &tw, NULL);
            draw_text(cr, layout, buf, cx + sz + d->spacing, y,
                      tw + 8, h, dnd ? d->muted_fg : d->badge_fg, false);
        }
        return;
    }

    if (unread > 0) {
        bool dnd = nw_dnd();
        const char *circle_col = dnd ? "#3a3a3a" : "#e06c75";
        const char *num_col = dnd ? d->muted_fg : "#201b14";
        if (parse_color(circle_col, &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, cx, cy, sz, sz, sz / 2.0);
            cairo_fill(cr);
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", unread > 99 ? 99 : unread);
        draw_text(cr, bar_layout(w->bar), buf, cx, cy, sz, sz, num_col, true);
    } else {
        if (parse_color("#3a3a3a", &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, cx, cy, sz, sz, sz / 2.0);
            cairo_fill(cr);
        }
        draw_text(cr, bar_layout(w->bar), "n", cx, cy, sz, sz, "#a0a0a0", true);
    }
}

static bool nw_click(Widget *w, uint32_t button, int x, int y) {
    (void)x; (void)y;
    if (button == BTN_RIGHT) {
        notify_toggle_dnd(notify_global());
        bar_redraw(w->bar);
        return true;
    }
    if (button != BTN_LEFT) return false;
    bar_dropdown_toggle(w->bar, w);
    return true;
}

static void nw_tick(Widget *w, long long now_ms) {
    w->next_tick = now_ms + 30000;
    if (bar_dropdown_is_open(w->bar) && bar_dropdown_owner(w->bar) == w)
        bar_redraw(w->bar);
}

static void dd_size(Widget *w, int *width, int *height) {
    (void)w;
    Notify *n = notify_global();
    int count = n ? notify_count(n) : 0;
    count = nw_max_rows(n, count);
    *width = DD_W;
    *height = DD_HEADER + count * DD_ITEM_H + 12;
    if (*height < 90) *height = 90;
}

static void fmt_age(long long time_ms, char *buf, size_t len) {
    long long age = render_now_ms() - time_ms;
    if (age < 0) age = 0;
    long long s = age / 1000;
    if (s < 60) snprintf(buf, len, "now");
    else if (s < 3600) snprintf(buf, len, "%lldm", s / 60);
    else if (s < 86400) snprintf(buf, len, "%lldh", s / 3600);
    else snprintf(buf, len, "%lldd", s / 86400);
}

/* History row index under drop-down-local y, or -1 for the header / when y
 * is past the last item. Shared by dd_draw, dd_click and nw_dd_motion so the
 * highlight and the click always target the same row. */
static int nw_dd_row_at(Widget *w, int y) {
    (void)w;
    Notify *n = notify_global();
    if (!n || y < DD_HEADER) return -1;
    int count = nw_max_rows(n, notify_count(n));
    int k = (y - DD_HEADER) / DD_ITEM_H;
    if (k < 0 || k >= count) return -1;
    return k;
}

/* Wrap `text` to at most max_lines lines of max_w pixels, ellipsizing the
 * last visible line when it overflows. */
static void draw_wrapped(cairo_t *cr, PangoLayout *layout,
                         PangoFontDescription *font, const char *text, int x,
                         int y, int max_w, int max_lines, int line_h,
                         const char *color) {
    if (!cr || !layout || !text) return;
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, text, -1);
    pango_layout_set_width(layout, max_w * PANGO_SCALE);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    pango_layout_set_height(layout, max_lines * line_h * PANGO_SCALE);

    double r, g, b, a;
    if (parse_color(color, &r, &g, &b, &a))
        cairo_set_source_rgba(cr, r, g, b, a);
    else
        cairo_set_source_rgba(cr, 0.6, 0.6, 0.6, 1.0);

    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
}

static void dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    NotifWidgetData *d = w->data;
    Notify *n = notify_global();
    PangoLayout *layout = bar_dd_layout(w->bar);
    double r, g, b, a;
    if (parse_color_bg("#201b14f2", bar_dd_bg_opacity(w->bar, w),
                       &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 10);
        cairo_fill(cr);
    }
    bool dnd = notify_get_dnd(n);
    draw_text(cr, layout, "Notifications", 12, 6, width - 188, 30,
              "#d4d4d4", false);
    int dnd_x = DD_DND_X(width);
    const char *dnd_bg = dnd ? "#e06c7533" : "#ffffff14";
    const char *dnd_fg = dnd ? "#e06c75" : "#9a9a9a";
    if (parse_color(dnd_bg, &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, dnd_x, 8, DD_DND_W, 26, 6);
        cairo_fill(cr);
    }
    draw_text(cr, layout, "DND", dnd_x, 8, DD_DND_W, 26, dnd_fg, true);
    draw_text(cr, layout, "Clear all", DD_CLEAR_X(width), 6, 84, 30,
              "#83e0f2", false);

    int total = n ? notify_count(n) : 0;
    if (total == 0) {
        draw_text(cr, layout, "No notifications", 12, DD_HEADER, width - 24, 30,
                  "#808080", true);
        return;
    }
    int count = nw_max_rows(n, total);
    int y = DD_HEADER;
    for (int k = 0; k < count; k++) {
        const Notification *nt = notify_get(n, total - 1 - k);
        if (!nt) continue;
        if (k == d->hover_idx && width > 16 &&
            parse_color("#ffffff1a", &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, 8, y + 2, width - 16, DD_ITEM_H - 4, 6);
            cairo_fill(cr);
        }
        const char *uc = nt->urgency == 2 ? "#e06c75"
                       : nt->urgency == 0 ? "#808080" : "#83e0f2";
        if (parse_color(uc, &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            cairo_rectangle(cr, 6, y + 4, 3, DD_ITEM_H - 10);
            cairo_fill(cr);
        }
        cairo_surface_t *icon = notify_notification_icon(n, nt);
        int tx = 16; /* text column: indented when an icon is present */
        if (icon) {
            int ix = 14;
            int iy = y + (DD_ITEM_H - 28) / 2;
            if (nt->icon_data != NULL) {
                /* Raw image-data avatars can be 64-256px: clip to a circle
                 * so they cannot cover the row text. */
                cairo_save(cr);
                cairo_arc(cr, ix + 14, iy + 14, 14, 0, 2 * M_PI);
                cairo_clip(cr);
                render_icon_fit(cr, icon, ix, iy, 28, 28);
                cairo_restore(cr);
            } else {
                render_icon_fit(cr, icon, ix, iy, 28, 28);
            }
            tx = 46;
        }
        char age[16];
        fmt_age(nt->time_ms, age, sizeof(age));
        draw_text(cr, layout, age, width - 60, y + 4, 48, 20, "#808080", false);
        draw_text(cr, layout, nt->summary[0] ? nt->summary : nt->app_name, tx,
                  y + 2, width - 60 - tx, 22, "#e0e0e0", false);
        draw_wrapped(cr, layout, bar_font(w->bar), nt->body, tx, y + 24,
                     width - tx - 12, 2, 15, "#9a9a9a");
        if (k < count - 1) {
            if (parse_color("#333333ff", &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                cairo_rectangle(cr, 12, y + DD_ITEM_H - 1, width - 24, 1);
                cairo_fill(cr);
            }
        }
        y += DD_ITEM_H;
    }
}

static bool dd_click(Widget *w, uint32_t button, int x, int y) {
    (void)button;
    NotifWidgetData *d = w->data;
    Notify *n = notify_global();
    if (!n) return false;
    int dd_w = bar_dropdown_width(w->bar);
    if (dd_w <= 0) dd_w = DD_W;
    if (y < DD_HEADER) {
        if (x >= DD_CLEAR_X(dd_w)) {
            notify_clear(n);
        } else if (x >= DD_DND_X(dd_w) && x < DD_DND_X(dd_w) + DD_DND_W) {
            notify_toggle_dnd(n);
        }
        d->hover_idx = -1;
        bar_redraw(w->bar);
        return true;
    }
    int k = nw_dd_row_at(w, y);
    if (k < 0) return true;
    int total = notify_count(n);
    int count = nw_max_rows(n, total);
    if (k >= count) return true;
    const Notification *nt = notify_get(n, total - 1 - k);
    if (nt) notify_dismiss(n, nt->id);
    d->hover_idx = -1;
    bar_redraw(w->bar);
    return true;
}

static void nw_dd_motion(Widget *w, int x, int y) {
    NotifWidgetData *d = w->data;
    int row = -1;
    if (x >= 0 && y >= 0) {
        int dd_w = bar_dropdown_width(w->bar);
        if (dd_w <= 0) dd_w = DD_W;
        int dd_h = bar_dropdown_height(w->bar);
        if (x < dd_w && (dd_h <= 0 || y < dd_h))
            row = nw_dd_row_at(w, y);
    }
    d->hover_idx = row;
}

static void nw_dd_close(Widget *w) {
    NotifWidgetData *d = w->data;
    if (d) d->hover_idx = -1;
}

static void nw_destroy(Widget *w) { free(w->data); }

Widget *notifications_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    NotifWidgetData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "notifications");
    w->bar = bar;
    w->data = d;
    d->padding = widget_opt_int(cfg, "notifications", "padding", 6);
    d->radius = widget_opt_int(cfg, "notifications", "radius", 4);
    d->icon_size = widget_opt_int(cfg, "notifications", "icon_size", 16);
    if (d->icon_size < 8) d->icon_size = 8;
    if (d->icon_size > 64) d->icon_size = 64;
    d->spacing = widget_opt_int(cfg, "notifications", "spacing", 3);
    const char *icon = widget_opt_str(cfg, "notifications", "icon", NULL);
    if (!icon || !icon[0])
        icon = cfg->notifications.icon[0] ? cfg->notifications.icon : "bell";
    snprintf(d->icon, sizeof(d->icon), "%s", icon);
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "notifications", "fg", "#ffffff"));
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "notifications", "bg", ""));
    snprintf(d->muted_fg, sizeof(d->muted_fg), "%s",
             widget_opt_str(cfg, "notifications", "muted_fg", "#a0a0a0"));
    snprintf(d->badge_fg, sizeof(d->badge_fg), "%s",
             widget_opt_str(cfg, "notifications", "badge_fg", "#e06c75"));
    d->hover_idx = -1;
    w->next_tick = render_now_ms() + 30000;
    static const struct WidgetOps ops = {
        .measure = nw_measure,
        .draw = nw_draw,
        .click = nw_click,
        .tick = nw_tick,
        .dropdown_size = dd_size,
        .dropdown_draw = dd_draw,
        .dropdown_click = dd_click,
        .dropdown_motion = nw_dd_motion,
        .dropdown_close = nw_dd_close,
        .destroy = nw_destroy,
        .topics = STATEBUS_TOPIC_NOTIFY,
    };
    w->ops = &ops;
    return w;
}
