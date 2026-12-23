/* tray.c widget — StatusNotifierItem icons and dbusmenu drop-downs. */

#include "core/statebus.h"
#include "log.h"
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

#include "render.h"
#include "tray.h"
#include "widget_int.h"

#define DD_HEADER 30
#define DD_ROW_H 26
#define DD_MAX_ROWS 24

/* Debug logging: only when MBAR_DEBUG is set in the environment. */
static void tw_dbg(const char *fmt, ...) {
    if (!getenv("MBAR_DEBUG")) return;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    log_warn("[trayw] %s", msg);
}

typedef struct {
    int padding;
    int spacing;
    int radius;
    int icon_size;
    char bg[32];
    /* dbusmenu drop-down state */
    bool dd_open;
    uint64_t owner_id;         /* stable tray item ID the menu belongs to */
    int parent_ids[4];         /* submenu stack; parent_ids[0] is the root (0) */
    int depth;
    int nrows;
    TrayMenuRow rows[DD_MAX_ROWS];
    int width;
    int hover_idx;             /* tray slot under the pointer, -1 = none */
    int dd_hover;              /* dbusmenu row under the pointer, -1 = none */
} TrayWidgetData;

/* Number of icon columns in an upright row of width `row_w`. */
static int tw_cols(int row_w, const TrayWidgetData *d, int sz) {
    int cols = (row_w - 2 * d->padding + d->spacing) / (sz + d->spacing);
    return cols < 1 ? 1 : cols;
}

static int tw_measure(Widget *w, int h) {
    TrayWidgetData *d = w->data;
    int n = tray_item_count();
    if (n <= 0) return 0;
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    if (w->upright) {
        int row_h = bar_upright_row_height(bar_bcfg(w->bar));
        int cols = tw_cols(h, d, sz);
        int rows = (n + cols - 1) / cols;
        return rows * row_h;
    }
    return n * sz + (n - 1) * d->spacing + d->padding * 2;
}

static void draw_fallback(Widget *w, cairo_t *cr, int x, int y, int sz,
                          const char *title) {
    double r, g, b, a;
    if (parse_color("#4a4a4a", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, sz, sz, 4);
        cairo_fill(cr);
    }
    char ch[2] = { title && title[0] ? title[0] : '?', 0 };
    draw_text(cr, bar_layout(w->bar), ch, x, y, sz, sz, "#e6e6e6", true);
}

static void tw_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    TrayWidgetData *d = w->data;
    int n = tray_item_count();
    if (n <= 0) return;
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    if (d->hover_idx >= n) d->hover_idx = -1;
    bool up = w->upright;
    int row_h = up ? bar_upright_row_height(bar_bcfg(w->bar)) : h;
    int cols = up ? tw_cols(w->width, d, sz) : n;
    int bg_h = up ? ((n + cols - 1) / cols) * row_h : h;
    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, bg_h,
                   d->radius);
    for (int i = 0; i < n; i++) {
        int cx, cy;
        if (up) {
            int col = i % cols;
            int row = i / cols;
            cx = x + d->padding + col * (sz + d->spacing);
            cy = y + row * row_h + (row_h - sz) / 2;
        } else {
            cx = x + d->padding + i * (sz + d->spacing);
            cy = y + (h - sz) / 2;
        }
        /* Subtle hover background behind the slot's icon. */
        if (i == d->hover_idx) {
            cairo_set_source_rgba(cr, 1, 1, 1, 0.09);
            draw_rounded_rect(cr, cx, cy, sz, sz, 4);
            cairo_fill(cr);
        }
        cairo_surface_t *icon = tray_item_icon(i, sz);
        if (icon) {
            /* Fit and centre the icon in its sz x sz slot: the surface may not
             * be exactly sz x sz. */
            render_icon_fit(cr, icon, cx, cy, sz, sz);
        } else {
            draw_fallback(w, cr, cx, cy, sz, tray_item_title(i));
        }
    }
}

/* Hit-test one tray slot. Horizontal: item i occupies
 * [padding + i*(sz+spacing), +sz]. Upright: icons wrap into a grid of
 * `tw_cols(row_w)` columns, each row `row_h` tall. Gaps/outside return -1. */
static int tw_item_at(TrayWidgetData *d, Widget *w, int x, int y) {
    int n = tray_item_count();
    if (n <= 0) return -1;
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    int stride = sz + d->spacing;
    if (stride <= 0) return -1;
    if (w->upright) {
        int row_h = bar_upright_row_height(bar_bcfg(w->bar));
        if (row_h <= 0 || y < 0) return -1;
        int cols = tw_cols(bar_width(w->bar), d, sz);
        int row = y / row_h;
        int rel = x - d->padding;
        if (rel < 0) return -1;
        int col = rel / stride;
        if (col < 0 || col >= cols) return -1;
        if (rel - col * stride >= sz) return -1; /* horizontal gap */
        int idx = row * cols + col;
        if (idx < 0 || idx >= n) return -1;
        return idx;
    }
    if (x < d->padding) return -1;
    int rel = x - d->padding;
    int idx = rel / stride;
    if (idx < 0 || idx >= n) return -1;
    if (rel - idx * stride >= sz) return -1; /* gap between icons */
    return idx;
}

static void tw_motion(Widget *w, int x, int y) {
    TrayWidgetData *d = w->data;
    int idx = tw_item_at(d, w, x, y);
    if (idx == d->hover_idx) return;
    d->hover_idx = idx;
    bar_redraw(w->bar);
}

static void tw_hover_leave(Widget *w) {
    TrayWidgetData *d = w->data;
    if (d->hover_idx == -1) return;
    d->hover_idx = -1;
    bar_redraw(w->bar);
}

/* Load the dbusmenu rows for `parent_id` (0 = root) of tray item `idx`. */
static bool load_menu(TrayWidgetData *d, int idx, int parent_id) {
    uint64_t id = tray_item_id(idx);
    if (id == 0) return false;
    int n = tray_menu_fetch(idx, parent_id, d->rows, DD_MAX_ROWS);
    tw_dbg("load_menu idx=%d parent=%d -> %d rows", idx, parent_id, n);
    if (n < 0) return false;
    d->nrows = n;
    d->owner_id = id;
    d->dd_hover = -1; /* rows changed: forget the old hover row */
    d->width = 200;
    /* Width follows the longest label, clamped. */
    for (int i = 0; i < n; i++) {
        int len = (int)strlen(d->rows[i].label);
        int wpx = 24 + len * 8 + 24;
        if (wpx > d->width) d->width = wpx;
    }
    if (d->width > 420) d->width = 420;
    return true;
}

static void open_menu(Widget *w, int idx) {
    TrayWidgetData *d = w->data;
    d->depth = 0;
    d->parent_ids[0] = 0;
    if (!load_menu(d, idx, 0)) return;
    int sz = d->icon_size < 16 ? 16 : d->icon_size;
    int anchor_x;
    if (w->upright) {
        int row_h = bar_upright_row_height(bar_bcfg(w->bar));
        int cols = tw_cols(bar_width(w->bar), d, sz);
        anchor_x = w->x + (idx / cols) * row_h;
    } else {
        anchor_x = w->x + d->padding + idx * (sz + d->spacing);
    }
    if (bar_dropdown_is_open(w->bar)) bar_dropdown_close(w->bar);
    d->dd_open = true;
    bar_dropdown_open_at(w->bar, w, anchor_x);
}

static void dd_on_close(Widget *w) {
    TrayWidgetData *d = w->data;
    d->dd_open = false;
    d->owner_id = 0;
    d->nrows = 0;
    d->depth = 0;
    d->dd_hover = -1;
}

static void close_menu(Widget *w) {
    bar_dropdown_close(w->bar);
    dd_on_close(w);
}

static bool tw_click(Widget *w, uint32_t button, int x, int y) {
    TrayWidgetData *d = w->data;
    int idx = tw_item_at(d, w, x, y);
    tw_dbg("click x=%d idx=%d btn=%u", x, idx, button);
    if (idx < 0) return false;
    int kind = tray_item_menu_kind(idx);
    tw_dbg("kind=%d", kind);
    if (kind == TRAY_MENU_DBUS) {
        open_menu(w, idx);
        return true;
    }
    if (button == BTN_LEFT) {
        if (kind == TRAY_MENU_ACTIVATE || kind == TRAY_MENU_CONTEXT)
            tray_item_activate(idx);
        return true;
    }
    if (button == BTN_RIGHT) {
        if (kind == TRAY_MENU_CONTEXT) tray_item_menu(idx);
        return true;
    }
    return false;
}

/* ---------------- drop-down ---------------- */

static void dd_size(Widget *w, int *width, int *height) {
    TrayWidgetData *d = w->data;
    *width = d->width > 0 ? d->width : 200;
    *height = DD_HEADER + d->nrows * DD_ROW_H + 8;
    if (*height < DD_HEADER + DD_ROW_H) *height = DD_HEADER + DD_ROW_H;
}

/* Menu row index under drop-down-local y, or -1 for the header / outside the
 * rows. Mirrors the row geometry used by dd_draw() (rows start at
 * DD_HEADER + 2, each DD_ROW_H tall) and is shared with dd_click and
 * dd_motion. */
static int dd_row_at(TrayWidgetData *d, int y) {
    if (!d->dd_open || y < DD_HEADER) return -1;
    int k = (y - DD_HEADER - 2) / DD_ROW_H;
    if (k < 0 || k >= d->nrows) return -1;
    return k;
}

static void dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    TrayWidgetData *d = w->data;
    PangoLayout *layout = bar_dd_layout(w->bar);
    double r, g, b, a;

    if (parse_color_bg("#1d1a16f5", bar_dd_bg_opacity(w->bar, w),
                       &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 10);
        cairo_fill(cr);
    }
    /* Header: app title, plus a back arrow when inside a submenu. */
    int owner_idx = tray_item_index_by_id(d->owner_id);
    const char *title = owner_idx >= 0 ? tray_item_title(owner_idx) : "";
    if (d->depth > 0) {
        draw_text(cr, layout, "< Back", 10, 4, 70, 24, "#83e0f2", false);
        draw_text(cr, layout, title, 84, 4, width - 96, 24, "#9a9a9a", false);
    } else {
        draw_text(cr, layout, title[0] ? title : "Menu", 12, 4, width - 24,
                  24, "#9a9a9a", false);
    }
    if (parse_color("#333333ff", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        cairo_rectangle(cr, 10, DD_HEADER - 1, width - 20, 1);
        cairo_fill(cr);
    }

    int y = DD_HEADER + 2;
    for (int i = 0; i < d->nrows; i++) {
        TrayMenuRow *row = &d->rows[i];
        if (row->separator) {
            if (parse_color("#333333ff", &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                cairo_rectangle(cr, 12, y + DD_ROW_H / 2, width - 24, 1);
                cairo_fill(cr);
            }
            y += DD_ROW_H;
            continue;
        }
        if (i == d->dd_hover && row->enabled && width > 16 &&
            parse_color("#ffffff1a", &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, 6, y + 1, width - 12, DD_ROW_H - 2, 6);
            cairo_fill(cr);
        }
        const char *color = row->enabled ? "#e0e0e0" : "#6a6a6a";
        draw_text(cr, layout, row->label, 14, y, width - 44, DD_ROW_H - 2,
                  color, false);
        if (row->submenu)
            draw_text(cr, layout, ">", width - 24, y, 18, DD_ROW_H - 2,
                      "#83e0f2", false);
        y += DD_ROW_H;
    }
}

static bool dd_click(Widget *w, uint32_t button, int x, int y) {
    (void)button;
    (void)x;
    TrayWidgetData *d = w->data;
    if (!d->dd_open) return false;
    int owner_idx = tray_item_index_by_id(d->owner_id);
    if (owner_idx < 0) {
        close_menu(w);
        return true;
    }
    if (y < DD_HEADER) {
        /* Header: back out of a submenu, or close the menu. */
        d->dd_hover = -1;
        if (d->depth > 0) {
            d->depth--;
            load_menu(d, owner_idx, d->parent_ids[d->depth]);
            bar_redraw(w->bar);
        } else {
            close_menu(w);
        }
        return true;
    }
    int k = dd_row_at(d, y);
    if (k < 0 || k >= d->nrows) return true;
    TrayMenuRow *row = &d->rows[k];
    if (row->separator || !row->enabled) return true;
    if (row->submenu) {
        if (d->depth + 1 < 4) {
            d->parent_ids[d->depth + 1] = row->id;
            d->depth++;
            if (!load_menu(d, owner_idx, row->id)) d->depth--;
            d->dd_hover = -1;
            bar_redraw(w->bar);
        }
        return true;
    }
    tray_menu_activate(owner_idx, row->id);
    close_menu(w);
    return true;
}

static void dd_motion(Widget *w, int x, int y) {
    (void)x;
    TrayWidgetData *d = w->data;
    int row = -1;
    if (d->dd_open && y >= 0) {
        int k = dd_row_at(d, y);
        if (k >= 0 && !d->rows[k].separator && d->rows[k].enabled) row = k;
    }
    d->dd_hover = row;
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
    d->radius = widget_opt_int(cfg, "tray", "radius", 4);
    d->icon_size = widget_opt_int(cfg, "tray", "icon_size", 16);
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "tray", "bg", ""));
    /* Tell the tray backend which pixmap size to prefer when an item offers
     * several IconPixmap variants. */
    tray_set_icon_size(d->icon_size < 16 ? 16 : d->icon_size);
    d->owner_id = 0;
    d->hover_idx = -1;
    d->dd_hover = -1;
    static const struct WidgetOps ops = {
        .measure = tw_measure,
        .draw = tw_draw,
        .click = tw_click,
        .motion = tw_motion,
        .hover_leave = tw_hover_leave,
        .dropdown_size = dd_size,
        .dropdown_draw = dd_draw,
        .dropdown_click = dd_click,
        .dropdown_motion = dd_motion,
        .dropdown_close = dd_on_close,
        .destroy = tw_destroy,
        .multi_item_dropdown = true,
        .topics = STATEBUS_TOPIC_TRAY,
    };
    w->ops = &ops;
    return w;
}
