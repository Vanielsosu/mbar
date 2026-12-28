/* notifications.c widget — bell counter with a history drop-down. */

#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wayland-client-protocol.h>

#include "core/statebus.h"
#include "icon.h"
#include "notify.h"
#include "render.h"
#include "wayland.h"
#include "widget_int.h"

#define NW_DD_W          380
#define NW_DD_HDR_H      44
#define NW_DD_BTN_H      26
#define NW_DD_BTN_GAP    6
#define NW_DD_DND_W      54
#define NW_DD_CLEAR_W    72
#define NW_DD_CARD_PAD_Y 6
#define NW_DD_ITEM_H     60
#define NW_DD_EMPTY_H    44

#define NW_HOVER_NONE    (-1)
#define NW_HOVER_DND     1000
#define NW_HOVER_CLEAR   1001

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

typedef struct {
    int card_x, card_w;
    int hdr_y, hdr_h;
    int dnd_x, dnd_y, dnd_w, dnd_h;
    int clr_x, clr_y, clr_w, clr_h;
    int list_y, list_h;
    int rows_y;
    int count;
} NwDdGeom;

static void nw_dd_geom(int width, Notify *n, NwDdGeom *g) {
    memset(g, 0, sizeof(*g));
    if (width <= 0) width = NW_DD_W;
    int total = n ? notify_count(n) : 0;
    g->count = nw_max_rows(n, total);

    g->card_x = DD_PAD;
    g->card_w = width - DD_PAD * 2;
    g->hdr_y = DD_PAD;
    g->hdr_h = NW_DD_HDR_H;

    int btn_y = g->hdr_y + (g->hdr_h - NW_DD_BTN_H) / 2;
    g->clr_w = NW_DD_CLEAR_W;
    g->clr_h = NW_DD_BTN_H;
    g->clr_x = g->card_x + g->card_w - DD_CARD_PAD - g->clr_w;
    g->clr_y = btn_y;

    g->dnd_w = NW_DD_DND_W;
    g->dnd_h = NW_DD_BTN_H;
    g->dnd_x = g->clr_x - NW_DD_BTN_GAP - g->dnd_w;
    g->dnd_y = btn_y;

    g->list_y = g->hdr_y + g->hdr_h + DD_CARD_GAP;
    g->rows_y = g->list_y + NW_DD_CARD_PAD_Y;
    int inner_h = g->count > 0 ? g->count * NW_DD_ITEM_H : NW_DD_EMPTY_H;
    g->list_h = NW_DD_CARD_PAD_Y * 2 + inner_h;
}

static void dd_size(Widget *w, int *width, int *height) {
    (void)w;
    NwDdGeom g;
    nw_dd_geom(NW_DD_W, notify_global(), &g);
    *width = NW_DD_W;
    *height = g.list_y + g.list_h + DD_PAD;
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

/* Drop-down hit target under local (x, y): NW_HOVER_DND, NW_HOVER_CLEAR,
 * history row index 0..count-1, or NW_HOVER_NONE. Shared by dd_draw,
 * dd_click, nw_dd_hover_id and nw_dd_motion. */
static int nw_dd_hit(Widget *w, int x, int y) {
    if (x < 0 || y < 0) return NW_HOVER_NONE;
    int dd_w = bar_dropdown_width(w->bar);
    int dd_h = bar_dropdown_height(w->bar);
    if (dd_w <= 0) dd_w = NW_DD_W;
    if (x >= dd_w || (dd_h > 0 && y >= dd_h)) return NW_HOVER_NONE;

    NwDdGeom g;
    nw_dd_geom(dd_w, notify_global(), &g);
    if (x >= g.dnd_x && x < g.dnd_x + g.dnd_w &&
        y >= g.dnd_y && y < g.dnd_y + g.dnd_h)
        return NW_HOVER_DND;
    if (x >= g.clr_x && x < g.clr_x + g.clr_w &&
        y >= g.clr_y && y < g.clr_y + g.clr_h)
        return NW_HOVER_CLEAR;
    if (g.count > 0 &&
        x >= g.card_x + 4 && x < g.card_x + g.card_w - 4 &&
        y >= g.rows_y && y < g.rows_y + g.count * NW_DD_ITEM_H) {
        int k = (y - g.rows_y) / NW_DD_ITEM_H;
        if (k >= 0 && k < g.count) return k;
    }
    return NW_HOVER_NONE;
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
    pango_layout_set_height(layout, -1);
    pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
}

static void dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    NotifWidgetData *d = w->data;
    Notify *n = notify_global();
    PangoLayout *layout = bar_dd_layout(w->bar);
    double r, g, b, a;

    dd_draw_popup_bg(cr, width, height, bar_dd_bg_opacity(w->bar, w));
    pango_layout_set_font_description(layout, bar_font(w->bar));

    NwDdGeom gm;
    nw_dd_geom(width, n, &gm);

    /* Header card with title, DND toggle and Clear all button. */
    dd_draw_card(cr, gm.card_x, gm.hdr_y, gm.card_w, gm.hdr_h);
    int title_w = gm.dnd_x - (gm.card_x + DD_CARD_PAD) - 8;
    if (title_w > 0) {
        draw_text(cr, layout, "Notifications",
                  gm.card_x + DD_CARD_PAD, gm.hdr_y, title_w, gm.hdr_h,
                  "@dd_text", false);
    }
    bool dnd = notify_get_dnd(n);
    dd_draw_button(cr, layout, gm.dnd_x, gm.dnd_y, gm.dnd_w, gm.dnd_h,
                   "DND", dnd, dnd, d->hover_idx == NW_HOVER_DND);
    dd_draw_button(cr, layout, gm.clr_x, gm.clr_y, gm.clr_w, gm.clr_h,
                   "Clear all", false, false, d->hover_idx == NW_HOVER_CLEAR);

    /* History card. */
    dd_draw_card(cr, gm.card_x, gm.list_y, gm.card_w, gm.list_h);
    int total = n ? notify_count(n) : 0;
    if (gm.count <= 0 || total == 0) {
        draw_text(cr, layout, "No notifications",
                  gm.card_x + DD_CARD_PAD, gm.rows_y,
                  gm.card_w - DD_CARD_PAD * 2, NW_DD_EMPTY_H,
                  "@dd_text_dim", true);
        return;
    }
    int y = gm.rows_y;
    for (int k = 0; k < gm.count; k++) {
        const Notification *nt = notify_get(n, total - 1 - k);
        if (!nt) {
            y += NW_DD_ITEM_H;
            continue;
        }
        if (k == d->hover_idx && gm.card_w > 8) {
            dd_draw_hover_rect(cr, gm.card_x + 4, y + 2,
                               gm.card_w - 8, NW_DD_ITEM_H - 4, 6.0);
        }
        const char *uc = nt->urgency == 2 ? "@danger"
                       : nt->urgency == 0 ? "@dd_text_dim" : "@accent";
        if (parse_color(uc, &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, gm.card_x + 8, y + 8,
                              3, NW_DD_ITEM_H - 16, 1.5);
            cairo_fill(cr);
        }
        cairo_surface_t *icon = notify_notification_icon(n, nt);
        int tx = gm.card_x + 19; /* indented when an icon is present */
        if (icon) {
            int ix = gm.card_x + 17;
            int iy = y + (NW_DD_ITEM_H - 28) / 2;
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
            tx = gm.card_x + 51;
        }
        int content_r = gm.card_x + gm.card_w - DD_CARD_PAD;
        char age[16];
        fmt_age(nt->time_ms, age, sizeof(age));
        draw_text(cr, layout, age, content_r - 44, y + 4, 44, 20,
                  "@dd_text_dim", false);
        draw_text(cr, layout, nt->summary[0] ? nt->summary : nt->app_name,
                  tx, y + 4, content_r - 48 - tx, 22, "@dd_text", false);
        draw_wrapped(cr, layout, bar_font(w->bar), nt->body,
                     tx, y + 26, content_r - tx, 2, 15, "@dd_text_dim");
        if (k < gm.count - 1) {
            dd_draw_sep(cr, gm.card_x + DD_CARD_PAD, y + NW_DD_ITEM_H - 1,
                        gm.card_w - DD_CARD_PAD * 2);
        }
        y += NW_DD_ITEM_H;
    }
}

static bool dd_click(Widget *w, uint32_t button, int x, int y) {
    (void)button;
    NotifWidgetData *d = w->data;
    Notify *n = notify_global();
    if (!n) return false;
    int hit = nw_dd_hit(w, x, y);
    if (hit == NW_HOVER_CLEAR) {
        notify_clear(n);
        d->hover_idx = NW_HOVER_NONE;
        bar_redraw(w->bar);
        bar_dropdown_refresh_size(w->bar);
        return true;
    }
    if (hit == NW_HOVER_DND) {
        notify_toggle_dnd(n);
        bar_redraw(w->bar);
        return true;
    }
    if (hit < 0) return true;
    int total = notify_count(n);
    int count = nw_max_rows(n, total);
    if (hit >= count) return true;
    const Notification *nt = notify_get(n, total - 1 - hit);
    if (nt) notify_dismiss(n, nt->id);
    d->hover_idx = NW_HOVER_NONE;
    bar_redraw(w->bar);
    bar_dropdown_refresh_size(w->bar);
    return true;
}

static int nw_dd_hover_id(Widget *w, int x, int y) {
    return nw_dd_hit(w, x, y);
}

static void nw_dd_motion(Widget *w, int x, int y) {
    NotifWidgetData *d = w->data;
    d->hover_idx = nw_dd_hit(w, x, y);
}

static int nw_dd_target_at(int pos, int count) {
    if (pos == 0) return NW_HOVER_DND;
    if (pos == 1) return NW_HOVER_CLEAR;
    int row = pos - 2;
    if (row >= 0 && row < count) return row;
    return NW_HOVER_NONE;
}

static int nw_dd_pos_of(int hover_idx, int count) {
    if (hover_idx == NW_HOVER_DND) return 0;
    if (hover_idx == NW_HOVER_CLEAR) return 1;
    if (hover_idx >= 0 && hover_idx < count) return 2 + hover_idx;
    return -1;
}

static bool nw_dd_key(Widget *w, uint32_t key, uint32_t state,
                      const char *utf8, uint32_t sym, uint32_t mods) {
    (void)utf8; (void)sym;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return false;
    if (key == KEY_ESC) return false;
    if (mods & (WL_MOD_CTRL | WL_MOD_ALT | WL_MOD_SUPER)) return false;
    NotifWidgetData *d = w->data;
    Notify *n = notify_global();
    if (!d || !n) return false;

    if (key == KEY_D) {
        notify_toggle_dnd(n);
        bar_redraw(w->bar);
        return true;
    }

    int total = notify_count(n);
    int count = nw_max_rows(n, total);
    int ntargets = 2 + count;

    int step = 0;
    if (key == KEY_DOWN || key == KEY_J) {
        step = 1;
    } else if (key == KEY_UP || key == KEY_K) {
        step = -1;
    } else if (key == KEY_TAB) {
        step = (mods & WL_MOD_SHIFT) ? -1 : 1;
    }

    if (step != 0) {
        int pos = nw_dd_pos_of(d->hover_idx, count);
        if (pos < 0)
            pos = (step > 0) ? 0 : (ntargets - 1);
        else
            pos = (pos + step + ntargets) % ntargets;
        d->hover_idx = nw_dd_target_at(pos, count);
        return true;
    }

    if (key == KEY_ENTER || key == KEY_KPENTER || key == KEY_SPACE) {
        if (d->hover_idx == NW_HOVER_DND) {
            notify_toggle_dnd(n);
            bar_redraw(w->bar);
            return true;
        }
        if (d->hover_idx == NW_HOVER_CLEAR) {
            notify_clear(n);
            d->hover_idx = NW_HOVER_NONE;
            bar_redraw(w->bar);
            bar_dropdown_refresh_size(w->bar);
            return true;
        }
        if (d->hover_idx >= 0 && d->hover_idx < count) {
            const Notification *nt = notify_get(n, total - 1 - d->hover_idx);
            if (nt) notify_dismiss(n, nt->id);
            int new_total = notify_count(n);
            int new_count = nw_max_rows(n, new_total);
            if (new_count <= 0)
                d->hover_idx = NW_HOVER_NONE;
            else if (d->hover_idx >= new_count)
                d->hover_idx = new_count - 1;
            bar_redraw(w->bar);
            bar_dropdown_refresh_size(w->bar);
            return true;
        }
        return false;
    }

    return false;
}

static bool nw_tooltip(Widget *w, int x, int y, char *buf, size_t cap,
                       bool *is_markup) {
    (void)w; (void)x; (void)y;
    if (!buf || cap == 0) return false;
    if (is_markup) *is_markup = false;
    int count = nw_unread();
    bool dnd = nw_dnd();
    snprintf(buf, cap, "Notifications: %d\nDo Not Disturb: %s",
             count, dnd ? "On" : "Off");
    return buf[0] != '\0';
}

static void nw_dd_close(Widget *w) {
    NotifWidgetData *d = w->data;
    if (d) d->hover_idx = NW_HOVER_NONE;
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
        .dropdown_key = nw_dd_key,
        .dropdown_hover_id = nw_dd_hover_id,
        .dropdown_close = nw_dd_close,
        .tooltip = nw_tooltip,
        .destroy = nw_destroy,
        .dynamic_dropdown_height = true,
        .topics = STATEBUS_TOPIC_NOTIFY,
    };
    w->ops = &ops;
    return w;
}
