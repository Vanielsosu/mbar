/* tray.c widget — StatusNotifierItem icons and dbusmenu drop-downs. */

#include "core/statebus.h"
#include "core/vec.h"
#include "icon.h"
#include "log.h"
#include <ctype.h>
#include <inttypes.h>
#include <linux/input.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <wayland-client-protocol.h>

#include "render.h"
#include "tray.h"
#include "wayland.h"
#include "widget_int.h"

#define TW_DD_HEADER_H   30
#define TW_DD_CARD_PAD_Y 4
#define TW_DD_ROW_H      DD_ROW_H
#define TW_DD_SEP_H      DD_SEP_H
#define TW_DD_MIN_W      220
#define TW_DD_MAX_W      420
#define TW_DD_HOVER_BACK 1000
#define DD_MAX_ROWS      24
#define TW_DRAG_THRESHOLD_PX 6

typedef struct {
    bool is_toggle;
    int item_idx;      /* backend index when !is_toggle */
    uint64_t item_id;  /* stable tray item ID when !is_toggle */
    int vis_item_pos;  /* 0..nvis_items-1 when !is_toggle, -1 for toggle */
} TraySlot;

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
    /* inline collapsible mode */
    bool collapsible;
    bool collapsed;
    bool hide_empty;
    bool toggle_at_end;
    char collapse_icon[64];
    char expand_icon[64];
    char *pinned;
    /* per-widget session-only ordering (never mutates global T.items) */
    uint64_t *order_ids;
    int order_count;
    int order_cap;
    /* scratch visible slot list rebuilt on measure/draw/hit-test */
    TraySlot *slots;
    int slots_cap;
    /* pointer press/drag state */
    bool press_active;
    bool dragging;
    uint64_t press_item_id;
    uint64_t drag_item_id;
    int press_x;
    int press_y;
    int drag_x;
    int drag_y;
    int drag_drop_vis;         /* 0..nvis_items insertion boundary, -1 = none */
    /* dbusmenu drop-down state */
    bool dd_open;
    uint64_t owner_id;         /* stable tray item ID the menu belongs to */
    int parent_ids[4];         /* submenu stack; parent_ids[0] is the root (0) */
    int depth;
    int nrows;
    TrayMenuRow rows[DD_MAX_ROWS];
    int width;
    int hover_slot;            /* visible slot under the pointer, -1 = none */
    int dd_hover;              /* dbusmenu row under the pointer, -1 = none */
} TrayWidgetData;

static int tw_slot_size(const TrayWidgetData *d) {
    return d->icon_size < 16 ? 16 : d->icon_size;
}

/* Number of icon columns in an upright row of width `row_w`. */
static int tw_cols(int row_w, const TrayWidgetData *d, int sz) {
    int cols = (row_w - 2 * d->padding + d->spacing) / (sz + d->spacing);
    return cols < 1 ? 1 : cols;
}

static int tw_upright_rows(int nvis_items, int cols, bool has_toggle) {
    int item_rows = nvis_items > 0 ? (nvis_items + cols - 1) / cols : 0;
    return has_toggle ? 1 + item_rows : item_rows;
}

static bool str_icontains(const char *hay, const char *needle, size_t nlen) {
    if (!hay || !needle || nlen == 0) return false;
    size_t hlen = strlen(hay);
    if (nlen > hlen) return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        while (j < nlen &&
               tolower((unsigned char)hay[i + j]) ==
                   tolower((unsigned char)needle[j])) {
            j++;
        }
        if (j == nlen) return true;
    }
    return false;
}

static bool tw_is_pinned(const TrayWidgetData *d, int idx, uint64_t id) {
    if (!d->pinned || !d->pinned[0]) return false;
    const char *title = tray_item_title(idx);
    char idbuf[32];
    const char *hay = title;
    if (!hay || !hay[0]) {
        snprintf(idbuf, sizeof(idbuf), "%" PRIu64, id);
        hay = idbuf;
    }
    const char *p = d->pinned;
    while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (end > start && isspace((unsigned char)end[-1])) end--;
        if (end > start && str_icontains(hay, start, (size_t)(end - start)))
            return true;
    }
    return false;
}

static bool tw_ensure_order_cap(TrayWidgetData *d, int need) {
    return VEC_GROW(d->order_ids, d->order_cap, need, 8);
}

static bool tw_ensure_slots_cap(TrayWidgetData *d, int need) {
    return VEC_GROW(d->slots, d->slots_cap, need, 8);
}

/* Reconcile per-widget order_ids against current backend items without
 * mutating global tray order. */
static void tw_reconcile_order(TrayWidgetData *d) {
    int n = tray_item_count();
    if (n <= 0) {
        d->order_count = 0;
        return;
    }
    /* Prune removed IDs (and any duplicate entries). */
    int kept = 0;
    for (int i = 0; i < d->order_count; i++) {
        uint64_t id = d->order_ids[i];
        if (id == 0 || tray_item_index_by_id(id) < 0) continue;
        bool dup = false;
        for (int j = 0; j < kept; j++) {
            if (d->order_ids[j] == id) { dup = true; break; }
        }
        if (!dup) d->order_ids[kept++] = id;
    }
    d->order_count = kept;

    if (!tw_ensure_order_cap(d, d->order_count + n)) return;
    for (int i = 0; i < n; i++) {
        uint64_t id = tray_item_id(i);
        if (id == 0) continue;
        bool found = false;
        for (int j = 0; j < d->order_count; j++) {
            if (d->order_ids[j] == id) { found = true; break; }
        }
        if (!found) d->order_ids[d->order_count++] = id;
    }
}

/* Build the visible slot list (optional toggle + ordered visible items). */
static int tw_build_slots(TrayWidgetData *d, int *out_nvis_items,
                          int *out_toggle_slot) {
    tw_reconcile_order(d);
    int total = tray_item_count();
    bool show_toggle = d->collapsible && (total > 0 || !d->hide_empty);
    int max_slots = d->order_count + (show_toggle ? 1 : 0);
    if (max_slots <= 0 || !tw_ensure_slots_cap(d, max_slots)) {
        if (out_nvis_items) *out_nvis_items = 0;
        if (out_toggle_slot) *out_toggle_slot = -1;
        return 0;
    }
    int count = 0;
    int nvis_items = 0;
    int toggle_slot = -1;

    if (show_toggle && !d->toggle_at_end) {
        d->slots[count].is_toggle = true;
        d->slots[count].item_idx = -1;
        d->slots[count].item_id = 0;
        d->slots[count].vis_item_pos = -1;
        toggle_slot = count++;
    }

    bool filter_pinned = d->collapsible && d->collapsed;
    for (int i = 0; i < d->order_count; i++) {
        uint64_t id = d->order_ids[i];
        int idx = tray_item_index_by_id(id);
        if (idx < 0) continue;
        if (filter_pinned && !tw_is_pinned(d, idx, id)) continue;
        d->slots[count].is_toggle = false;
        d->slots[count].item_idx = idx;
        d->slots[count].item_id = id;
        d->slots[count].vis_item_pos = nvis_items++;
        count++;
    }

    if (show_toggle && d->toggle_at_end) {
        d->slots[count].is_toggle = true;
        d->slots[count].item_idx = -1;
        d->slots[count].item_id = 0;
        d->slots[count].vis_item_pos = -1;
        toggle_slot = count++;
    }

    if (out_nvis_items) *out_nvis_items = nvis_items;
    if (out_toggle_slot) *out_toggle_slot = toggle_slot;
    return count;
}

static void tw_clear_drag(TrayWidgetData *d) {
    d->press_active = false;
    d->dragging = false;
    d->press_item_id = 0;
    d->drag_item_id = 0;
    d->drag_drop_vis = -1;
}

static int tw_find_item_vis(const TrayWidgetData *d, int nslots, uint64_t id) {
    if (id == 0) return -1;
    for (int s = 0; s < nslots; s++) {
        if (!d->slots[s].is_toggle && d->slots[s].item_id == id)
            return d->slots[s].vis_item_pos;
    }
    return -1;
}

static uint64_t tw_vis_item_id(const TrayWidgetData *d, int nslots, int vis) {
    for (int s = 0; s < nslots; s++) {
        if (!d->slots[s].is_toggle && d->slots[s].vis_item_pos == vis)
            return d->slots[s].item_id;
    }
    return 0;
}

static void tw_slot_rect(const TrayWidgetData *d, const Widget *w,
                         int origin_x, int origin_y, int h, int cross_w,
                         int nvis_items, int toggle_slot, int slot_idx,
                         int *out_x, int *out_y) {
    int sz = tw_slot_size(d);
    if (!w->upright) {
        *out_x = origin_x + d->padding + slot_idx * (sz + d->spacing);
        *out_y = origin_y + (h - sz) / 2;
        return;
    }
    int row_h = bar_upright_row_height(bar_bcfg(w->bar));
    int cols = tw_cols(cross_w, d, sz);
    bool has_toggle = toggle_slot >= 0;
    int item_rows = nvis_items > 0 ? (nvis_items + cols - 1) / cols : 0;
    if (d->slots[slot_idx].is_toggle) {
        int trow = d->toggle_at_end ? item_rows : 0;
        *out_x = origin_x + (cross_w - sz) / 2;
        *out_y = origin_y + trow * row_h + (row_h - sz) / 2;
        return;
    }
    int item_row_off = (has_toggle && !d->toggle_at_end) ? 1 : 0;
    int vis = d->slots[slot_idx].vis_item_pos;
    int row = item_row_off + vis / cols;
    int col = vis % cols;
    *out_x = origin_x + d->padding + col * (sz + d->spacing);
    *out_y = origin_y + row * row_h + (row_h - sz) / 2;
}

static int tw_measure(Widget *w, int h) {
    TrayWidgetData *d = w->data;
    int nvis_items = 0, toggle_slot = -1;
    int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
    if (nslots <= 0) return 0;
    int sz = tw_slot_size(d);
    if (w->upright) {
        int row_h = bar_upright_row_height(bar_bcfg(w->bar));
        int cols = tw_cols(h, d, sz);
        int rows = tw_upright_rows(nvis_items, cols, toggle_slot >= 0);
        return rows * row_h;
    }
    return nslots * sz + (nslots - 1) * d->spacing + d->padding * 2;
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

static void draw_toggle(Widget *w, const TrayWidgetData *d, cairo_t *cr,
                        int cx, int cy, int sz) {
    const char *icon_name = d->collapsed ? d->expand_icon : d->collapse_icon;
    if (icon_name[0]) {
        if (icon_draw(cr, icon_name, sz, cx, cy, "#e6e6e6")) return;
        cairo_surface_t *sur = icon_lookup(icon_name, sz);
        if (sur) {
            render_icon_fit(cr, sur, cx, cy, sz, sz);
            return;
        }
    }
    const char *glyph;
    if (d->collapsed)
        glyph = w->upright ? "\xE2\x96\xB4" : "\xE2\x97\x82"; /* ▴ / ◂ */
    else
        glyph = w->upright ? "\xE2\x96\xBE" : "\xE2\x96\xB8"; /* ▾ / ▸ */
    draw_text(cr, bar_layout(w->bar), glyph, cx, cy, sz, sz, "#e6e6e6", true);
}

static void tw_draw_drop_bar(Widget *w, const TrayWidgetData *d, cairo_t *cr,
                             int x, int y, int h, int cross_w, int bg_h,
                             int nvis_items, int toggle_slot, int src_vis) {
    if (!d->dragging || nvis_items <= 0) return;
    int drop = d->drag_drop_vis;
    if (drop < 0 || drop > nvis_items) return;
    if (drop == src_vis || drop == src_vis + 1) return;

    double r, g, b, a;
    if (!parse_color("#83e0f2ff", &r, &g, &b, &a)) {
        r = 0.51; g = 0.88; b = 0.95; a = 1.0;
    }
    cairo_set_source_rgba(cr, r, g, b, a);

    int sz = tw_slot_size(d);
    if (!w->upright) {
        int first = (toggle_slot == 0) ? 1 : 0;
        int bx;
        if (drop == 0) {
            bx = x + d->padding + first * (sz + d->spacing) - d->spacing / 2 - 1;
        } else if (drop == nvis_items) {
            int last = first + nvis_items - 1;
            bx = x + d->padding + last * (sz + d->spacing) + sz +
                 d->spacing / 2 - 1;
        } else {
            int right = first + drop;
            int sx_left = x + d->padding + (right - 1) * (sz + d->spacing);
            int sx_right = x + d->padding + right * (sz + d->spacing);
            bx = (sx_left + sz + sx_right) / 2 - 1;
        }
        if (bx < x + 1) bx = x + 1;
        if (bx > x + cross_w - 3) bx = x + cross_w - 3;
        int bh = sz + 4;
        if (bh > h - 2) bh = h - 2;
        if (bh < 2) bh = 2;
        int by = y + (h - bh) / 2;
        draw_rounded_rect(cr, bx, by, 2, bh, 1);
        cairo_fill(cr);
        return;
    }

    int row_h = bar_upright_row_height(bar_bcfg(w->bar));
    int cols = tw_cols(cross_w, d, sz);
    int item_row_off = (toggle_slot >= 0 && !d->toggle_at_end) ? 1 : 0;
    if (cols == 1) {
        int by = y + (item_row_off + drop) * row_h - 1;
        if (by < y + 1) by = y + 1;
        if (by > y + bg_h - 3) by = y + bg_h - 3;
        int bx = x + d->padding;
        int bw = cross_w - 2 * d->padding;
        if (bw < 2) { bx = x + 1; bw = cross_w - 2; }
        if (bw < 2) bw = 2;
        draw_rounded_rect(cr, bx, by, bw, 2, 1);
        cairo_fill(cr);
        return;
    }

    int row, bx;
    if (drop < nvis_items) {
        row = item_row_off + drop / cols;
        int col = drop % cols;
        int off = col > 0 ? d->spacing / 2 : d->padding / 2;
        bx = x + d->padding + col * (sz + d->spacing) - off - 1;
    } else {
        int last = nvis_items - 1;
        row = item_row_off + last / cols;
        int col = last % cols;
        bx = x + d->padding + col * (sz + d->spacing) + sz + d->spacing / 2 - 1;
    }
    if (bx < x + 1) bx = x + 1;
    if (bx > x + cross_w - 3) bx = x + cross_w - 3;
    int bh = sz + 4;
    if (bh > row_h - 2) bh = row_h - 2;
    if (bh < 2) bh = 2;
    int by = y + row * row_h + (row_h - bh) / 2;
    draw_rounded_rect(cr, bx, by, 2, bh, 1);
    cairo_fill(cr);
}

static void tw_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    TrayWidgetData *d = w->data;
    int nvis_items = 0, toggle_slot = -1;
    int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
    if (nslots <= 0) return;

    int src_vis = -1;
    if (d->dragging) {
        src_vis = tw_find_item_vis(d, nslots, d->drag_item_id);
        if (src_vis < 0) tw_clear_drag(d);
    }

    int sz = tw_slot_size(d);
    if (d->hover_slot >= nslots) d->hover_slot = -1;
    bool up = w->upright;
    int row_h = up ? bar_upright_row_height(bar_bcfg(w->bar)) : h;
    int cols = up ? tw_cols(w->width, d, sz) : nslots;
    int bg_h = up ? tw_upright_rows(nvis_items, cols, toggle_slot >= 0) * row_h : h;
    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, bg_h,
                   d->radius);

    int item_rows = (up && nvis_items > 0) ? (nvis_items + cols - 1) / cols : 0;
    for (int s = 0; s < nslots; s++) {
        TraySlot *slot = &d->slots[s];
        int cx = 0, cy = 0;
        tw_slot_rect(d, w, x, y, h, w->width, nvis_items, toggle_slot, s,
                     &cx, &cy);
        bool is_dragged = d->dragging && !slot->is_toggle &&
                          slot->item_id == d->drag_item_id;
        if (is_dragged) {
            cairo_set_source_rgba(cr, 1, 1, 1, 0.14);
            draw_rounded_rect(cr, cx, cy, sz, sz, 4);
            cairo_fill(cr);
        } else if (s == d->hover_slot && !d->dragging) {
            cairo_set_source_rgba(cr, 1, 1, 1, slot->is_toggle ? 0.12 : 0.09);
            if (up && slot->is_toggle && w->width - 2 * d->padding >= sz) {
                int trow = d->toggle_at_end ? item_rows : 0;
                int hy = y + trow * row_h + 2;
                int hh = row_h - 4;
                if (hh < 1) { hy = cy; hh = sz; }
                draw_rounded_rect(cr, x + d->padding, hy,
                                  w->width - 2 * d->padding, hh, 4);
            } else {
                draw_rounded_rect(cr, cx, cy, sz, sz, 4);
            }
            cairo_fill(cr);
        }

        if (slot->is_toggle) {
            draw_toggle(w, d, cr, cx, cy, sz);
            continue;
        }

        if (is_dragged) cairo_push_group(cr);
        cairo_surface_t *icon = tray_item_icon(slot->item_idx, sz);
        if (icon) {
            /* Fit and centre the icon in its sz x sz slot: the surface may not
             * be exactly sz x sz. */
            render_icon_fit(cr, icon, cx, cy, sz, sz);
        } else {
            draw_fallback(w, cr, cx, cy, sz, tray_item_title(slot->item_idx));
        }
        if (is_dragged) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, 0.45);
        }
    }

    tw_draw_drop_bar(w, d, cr, x, y, h, w->width, bg_h, nvis_items,
                     toggle_slot, src_vis);
}

/* Hit-test one visible slot (toggle or tray icon). Horizontal: slot s occupies
 * [padding + s*(sz+spacing), +sz]. Upright: optional toggle row at start/end,
 * items wrapped into a grid of `tw_cols(row_w)` columns, each row `row_h` tall.
 * Gaps/outside return -1. */
static int tw_slot_at(const TrayWidgetData *d, Widget *w, int x, int y,
                      int nslots, int nvis_items, int toggle_slot) {
    if (nslots <= 0) return -1;
    int sz = tw_slot_size(d);
    int stride = sz + d->spacing;
    if (stride <= 0) return -1;
    if (w->upright) {
        int cross_w = bar_width(w->bar);
        int row_h = bar_upright_row_height(bar_bcfg(w->bar));
        if (row_h <= 0 || y < 0 || x < 0 || x >= cross_w) return -1;
        int cols = tw_cols(cross_w, d, sz);
        int item_rows = nvis_items > 0 ? (nvis_items + cols - 1) / cols : 0;
        int row = y / row_h;
        if (toggle_slot >= 0) {
            int trow = d->toggle_at_end ? item_rows : 0;
            if (row == trow) return toggle_slot;
            int item_row_off = d->toggle_at_end ? 0 : 1;
            if (row < item_row_off || row >= item_row_off + item_rows) return -1;
            int rel = x - d->padding;
            if (rel < 0) return -1;
            int col = rel / stride;
            if (col < 0 || col >= cols) return -1;
            if (rel - col * stride >= sz) return -1; /* horizontal gap */
            int vis = (row - item_row_off) * cols + col;
            if (vis < 0 || vis >= nvis_items) return -1;
            return (d->toggle_at_end ? 0 : 1) + vis;
        }
        if (row < 0 || row >= item_rows) return -1;
        int rel = x - d->padding;
        if (rel < 0) return -1;
        int col = rel / stride;
        if (col < 0 || col >= cols) return -1;
        if (rel - col * stride >= sz) return -1; /* horizontal gap */
        int vis = row * cols + col;
        if (vis < 0 || vis >= nvis_items) return -1;
        return vis;
    }
    if (x < d->padding) return -1;
    int rel = x - d->padding;
    int slot = rel / stride;
    if (slot < 0 || slot >= nslots) return -1;
    if (rel - slot * stride >= sz) return -1; /* gap between slots */
    return slot;
}

/* Insertion index (0..nvis_items) among currently visible item slots. */
static int tw_drop_vis_at(const TrayWidgetData *d, Widget *w, int x, int y,
                          int nvis_items, int toggle_slot) {
    if (nvis_items <= 0) return 0;
    int sz = tw_slot_size(d);
    if (!w->upright) {
        int first = (toggle_slot == 0) ? 1 : 0;
        for (int v = 0; v < nvis_items; v++) {
            int sx = d->padding + (first + v) * (sz + d->spacing);
            if (x < sx + sz / 2) return v;
        }
        return nvis_items;
    }

    int cross_w = bar_width(w->bar);
    int row_h = bar_upright_row_height(bar_bcfg(w->bar));
    if (row_h <= 0) return 0;
    int cols = tw_cols(cross_w, d, sz);
    int item_row_off = (toggle_slot >= 0 && !d->toggle_at_end) ? 1 : 0;
    int item_rows = (nvis_items + cols - 1) / cols;
    if (y < item_row_off * row_h) return 0;
    if (y >= (item_row_off + item_rows) * row_h) return nvis_items;
    int row = (y - item_row_off * row_h) / row_h;
    if (cols == 1) {
        int row_mid = (item_row_off + row) * row_h + row_h / 2;
        return y < row_mid ? row : row + 1;
    }
    int row_start = row * cols;
    int row_end = row_start + cols;
    if (row_end > nvis_items) row_end = nvis_items;
    for (int v = row_start; v < row_end; v++) {
        int col = v - row_start;
        int sx = d->padding + col * (sz + d->spacing);
        if (x < sx + sz / 2) return v;
    }
    return row_end;
}

/* Reorder `drag_id` inside `d->order_ids` to visible insertion boundary
 * `drop_vis` while preserving relative positions of hidden (unpinned) items. */
static bool tw_move_item_to_vis_drop(TrayWidgetData *d, uint64_t drag_id,
                                     int drop_vis, int nslots, int nvis_items) {
    if (drag_id == 0 || nvis_items <= 1) return false;
    if (drop_vis < 0 || drop_vis > nvis_items) return false;
    int src_vis = tw_find_item_vis(d, nslots, drag_id);
    if (src_vis < 0) return false;
    if (drop_vis == src_vis || drop_vis == src_vis + 1) return false;

    bool insert_before = drop_vis < nvis_items;
    uint64_t anchor_id = insert_before
                             ? tw_vis_item_id(d, nslots, drop_vis)
                             : tw_vis_item_id(d, nslots, nvis_items - 1);
    if (anchor_id == 0 || anchor_id == drag_id) return false;

    int src_pos = -1;
    for (int i = 0; i < d->order_count; i++) {
        if (d->order_ids[i] == drag_id) { src_pos = i; break; }
    }
    if (src_pos < 0) return false;

    for (int i = src_pos; i < d->order_count - 1; i++)
        d->order_ids[i] = d->order_ids[i + 1];
    d->order_count--;

    int anchor_pos = -1;
    for (int i = 0; i < d->order_count; i++) {
        if (d->order_ids[i] == anchor_id) { anchor_pos = i; break; }
    }
    if (anchor_pos < 0) {
        d->order_ids[d->order_count++] = drag_id;
        return false;
    }

    int ins_pos = insert_before ? anchor_pos : anchor_pos + 1;
    for (int i = d->order_count; i > ins_pos; i--)
        d->order_ids[i] = d->order_ids[i - 1];
    d->order_ids[ins_pos] = drag_id;
    d->order_count++;
    return true;
}

static void tw_motion(Widget *w, int x, int y) {
    TrayWidgetData *d = w->data;
    int nvis_items = 0, toggle_slot = -1;
    int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
    int slot = tw_slot_at(d, w, x, y, nslots, nvis_items, toggle_slot);
    if (slot == d->hover_slot) return;
    d->hover_slot = slot;
    bar_redraw(w->bar);
}

static void tw_hover_leave(Widget *w) {
    TrayWidgetData *d = w->data;
    if (d->hover_slot == -1) return;
    d->hover_slot = -1;
    bar_redraw(w->bar);
}

static WidgetCursor tw_cursor(Widget *w, int x, int y) {
    TrayWidgetData *d = w->data;
    if (d->dragging) return WIDGET_CURSOR_GRABBING;
    int nvis_items = 0, toggle_slot = -1;
    int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
    int slot = tw_slot_at(d, w, x, y, nslots, nvis_items, toggle_slot);
    if (slot < 0) return WIDGET_CURSOR_DEFAULT;
    return d->slots[slot].is_toggle ? WIDGET_CURSOR_POINTER : WIDGET_CURSOR_GRAB;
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
    d->width = TW_DD_MIN_W;
    /* Fallback width follows the longest label, clamped; dd_size() measures
     * with Pango when a layout is available. */
    for (int i = 0; i < n; i++) {
        int len = (int)strlen(d->rows[i].label);
        int wpx = (DD_PAD + DD_CARD_PAD) * 2 + len * 8 +
                  (d->rows[i].submenu ? 24 : 0);
        if (wpx > d->width) d->width = wpx;
    }
    if (d->width > TW_DD_MAX_W) d->width = TW_DD_MAX_W;
    return true;
}

static void open_menu(Widget *w, int idx, int slot_idx, int toggle_slot) {
    TrayWidgetData *d = w->data;
    d->depth = 0;
    d->parent_ids[0] = 0;
    if (!load_menu(d, idx, 0)) return;
    int sz = tw_slot_size(d);
    int anchor_x;
    if (w->upright) {
        int row_h = bar_upright_row_height(bar_bcfg(w->bar));
        int cols = tw_cols(bar_width(w->bar), d, sz);
        int item_row_off = (toggle_slot >= 0 && !d->toggle_at_end) ? 1 : 0;
        int vis = d->slots[slot_idx].vis_item_pos;
        int row = item_row_off + (vis >= 0 ? vis / cols : 0);
        anchor_x = w->x + row * row_h;
    } else {
        anchor_x = w->x + d->padding + slot_idx * (sz + d->spacing);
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

static bool tw_activate_item(Widget *w, uint32_t button, int idx, int slot_idx,
                             int toggle_slot) {
    int kind = tray_item_menu_kind(idx);
    tw_dbg("activate idx=%d slot=%d btn=%u kind=%d", idx, slot_idx, button, kind);
    if (kind == TRAY_MENU_DBUS) {
        open_menu(w, idx, slot_idx, toggle_slot);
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

static bool tw_press(Widget *w, uint32_t button, int x, int y) {
    TrayWidgetData *d = w->data;
    if (button != BTN_LEFT) return false;
    int nvis_items = 0, toggle_slot = -1;
    int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
    int slot = tw_slot_at(d, w, x, y, nslots, nvis_items, toggle_slot);
    if (slot < 0 || d->slots[slot].is_toggle) return false;
    d->press_active = true;
    d->dragging = false;
    d->press_item_id = d->slots[slot].item_id;
    d->drag_item_id = 0;
    d->press_x = x;
    d->press_y = y;
    d->drag_x = x;
    d->drag_y = y;
    d->drag_drop_vis = -1;
    return true;
}

static void tw_drag_motion(Widget *w, int x, int y) {
    TrayWidgetData *d = w->data;
    if (!d->press_active) return;
    d->drag_x = x;
    d->drag_y = y;
    bool was_dragging = d->dragging;
    if (!was_dragging) {
        int dx = x - d->press_x;
        int dy = y - d->press_y;
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        if ((dx > dy ? dx : dy) < TW_DRAG_THRESHOLD_PX) return;
        if (tray_item_index_by_id(d->press_item_id) < 0) {
            tw_clear_drag(d);
            return;
        }
        d->dragging = true;
        d->drag_item_id = d->press_item_id;
        if (d->dd_open) close_menu(w);
    }

    int nvis_items = 0, toggle_slot = -1;
    int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
    if (tw_find_item_vis(d, nslots, d->drag_item_id) < 0) {
        tw_clear_drag(d);
        bar_redraw(w->bar);
        return;
    }
    int drop_vis = tw_drop_vis_at(d, w, x, y, nvis_items, toggle_slot);
    if (!was_dragging || drop_vis != d->drag_drop_vis) {
        d->drag_drop_vis = drop_vis;
        bar_redraw(w->bar);
    }
}

static void tw_release(Widget *w, uint32_t button, int x, int y, bool inside) {
    TrayWidgetData *d = w->data;
    if (button != BTN_LEFT) return;
    bool was_active = d->press_active;
    bool was_dragging = d->dragging;
    uint64_t press_id = d->press_item_id;
    uint64_t drag_id = d->drag_item_id;
    int drop_vis = d->drag_drop_vis;
    tw_clear_drag(d);

    if (was_dragging) {
        int nvis_items = 0, toggle_slot = -1;
        int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
        if (drop_vis < 0 || drop_vis > nvis_items)
            drop_vis = tw_drop_vis_at(d, w, x, y, nvis_items, toggle_slot);
        tw_move_item_to_vis_drop(d, drag_id, drop_vis, nslots, nvis_items);
        d->hover_slot = -1;
        bar_redraw(w->bar);
        return;
    }

    if (inside && was_active) {
        int nvis_items = 0, toggle_slot = -1;
        int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
        int idx = tray_item_index_by_id(press_id);
        if (idx >= 0) {
            for (int s = 0; s < nslots; s++) {
                if (!d->slots[s].is_toggle && d->slots[s].item_id == press_id) {
                    tw_activate_item(w, BTN_LEFT, idx, s, toggle_slot);
                    break;
                }
            }
        }
    }
}

static bool tw_click(Widget *w, uint32_t button, int x, int y) {
    TrayWidgetData *d = w->data;
    int nvis_items = 0, toggle_slot = -1;
    int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
    int slot = tw_slot_at(d, w, x, y, nslots, nvis_items, toggle_slot);
    tw_dbg("click x=%d y=%d slot=%d btn=%u", x, y, slot, button);
    if (slot < 0) return false;
    if (d->slots[slot].is_toggle) {
        if (button != BTN_LEFT) return false;
        d->collapsed = !d->collapsed;
        d->hover_slot = -1;
        if (d->collapsed && d->dd_open) {
            int nvis2 = 0, tog2 = -1;
            int ns2 = tw_build_slots(d, &nvis2, &tog2);
            if (tw_find_item_vis(d, ns2, d->owner_id) < 0) close_menu(w);
        }
        bar_redraw(w->bar);
        return true;
    }
    return tw_activate_item(w, button, d->slots[slot].item_idx, slot,
                            toggle_slot);
}

/* ---------------- drop-down ---------------- */

static int tw_dd_measure_text(Widget *w, const char *text) {
    PangoLayout *layout = bar_dd_layout(w->bar);
    if (!layout) layout = bar_layout(w->bar);
    if (!layout || !text || !text[0]) return 0;
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, text, -1);
    int tw = 0;
    pango_layout_get_pixel_size(layout, &tw, NULL);
    return tw;
}

static void tw_dd_geom(const TrayWidgetData *d, int *header_y,
                       int *card_y, int *card_h) {
    int hy = DD_PAD;
    int cy = hy + TW_DD_HEADER_H + DD_CARD_GAP;
    int rows_h = 0;
    if (d && d->nrows > 0) {
        for (int i = 0; i < d->nrows; i++)
            rows_h += d->rows[i].separator ? TW_DD_SEP_H : TW_DD_ROW_H;
    } else {
        rows_h = TW_DD_ROW_H;
    }
    int ch = TW_DD_CARD_PAD_Y * 2 + rows_h;
    if (header_y) *header_y = hy;
    if (card_y) *card_y = cy;
    if (card_h) *card_h = ch;
}

static void dd_size(Widget *w, int *width, int *height) {
    TrayWidgetData *d = w->data;
    int owner_idx = tray_item_index_by_id(d->owner_id);
    const char *title = owner_idx >= 0 ? tray_item_title(owner_idx) : "";
    int max_w = tw_dd_measure_text(w, title[0] ? title : "Menu");
    if (d->depth > 0) max_w += 72;
    for (int i = 0; i < d->nrows; i++) {
        if (d->rows[i].separator) continue;
        int rw = tw_dd_measure_text(w, d->rows[i].label);
        if (d->rows[i].submenu) rw += 24;
        if (rw > max_w) max_w = rw;
    }
    int dw = max_w > 0 ? max_w + (DD_PAD + DD_CARD_PAD) * 2
                       : (d->width > 0 ? d->width : TW_DD_MIN_W);
    if (dw < TW_DD_MIN_W) dw = TW_DD_MIN_W;
    if (dw > TW_DD_MAX_W) dw = TW_DD_MAX_W;
    d->width = dw;

    int header_y = 0, card_y = 0, card_h = 0;
    tw_dd_geom(d, &header_y, &card_y, &card_h);
    *width = dw;
    *height = card_y + card_h + DD_PAD;
}

/* Menu row index under drop-down-local (x, y), or -1 for the header /
 * separators / outside the items card. Shared by dd_click and tw_dd_hit. */
static int dd_row_at(const TrayWidgetData *d, int dd_w, int x, int y) {
    if (!d || !d->dd_open || d->nrows <= 0 || x < 0 || y < 0) return -1;
    int header_y = 0, card_y = 0, card_h = 0;
    tw_dd_geom(d, &header_y, &card_y, &card_h);
    if (dd_w > 0 && (x < DD_PAD + 4 || x >= dd_w - DD_PAD - 4)) return -1;
    int ry = card_y + TW_DD_CARD_PAD_Y;
    for (int i = 0; i < d->nrows; i++) {
        int rh = d->rows[i].separator ? TW_DD_SEP_H : TW_DD_ROW_H;
        if (y >= ry && y < ry + rh)
            return d->rows[i].separator ? -1 : i;
        ry += rh;
    }
    return -1;
}

static int tw_dd_hit(const TrayWidgetData *d, int dd_w, int x, int y) {
    if (!d || !d->dd_open || x < 0 || y < 0) return -1;
    int header_y = 0, card_y = 0, card_h = 0;
    tw_dd_geom(d, &header_y, &card_y, &card_h);
    if (dd_w <= 0) dd_w = d->width > 0 ? d->width : TW_DD_MIN_W;
    if (x < DD_PAD || x >= dd_w - DD_PAD) return -1;
    if (y >= header_y && y < header_y + TW_DD_HEADER_H)
        return d->depth > 0 ? TW_DD_HOVER_BACK : -1;
    int k = dd_row_at(d, dd_w, x, y);
    if (k >= 0 && !d->rows[k].separator && d->rows[k].enabled)
        return k;
    return -1;
}

static void dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    TrayWidgetData *d = w->data;
    PangoLayout *layout = bar_dd_layout(w->bar);
    dd_draw_popup_bg(cr, width, height, bar_dd_bg_opacity(w->bar, w));
    pango_layout_set_font_description(layout, bar_font(w->bar));

    int header_y = 0, card_y = 0, card_h = 0;
    tw_dd_geom(d, &header_y, &card_y, &card_h);
    int cw = width - DD_PAD * 2;
    if (cw <= 0) return;

    /* Header card: app title, plus a back affordance inside a submenu. */
    dd_draw_card(cr, DD_PAD, header_y, cw, TW_DD_HEADER_H);
    int owner_idx = tray_item_index_by_id(d->owner_id);
    const char *title = owner_idx >= 0 ? tray_item_title(owner_idx) : "";
    if (d->depth > 0) {
        if (d->dd_hover == TW_DD_HOVER_BACK && cw > 6) {
            dd_draw_hover_rect(cr, DD_PAD + 3, header_y + 3,
                               cw - 6, TW_DD_HEADER_H - 6, 6.0);
        }
        draw_text(cr, layout, "\xe2\x80\xb9 Back",
                  DD_PAD + DD_CARD_PAD, header_y, 64, TW_DD_HEADER_H,
                  "@accent", false);
        draw_text(cr, layout, title[0] ? title : "Menu",
                  DD_PAD + DD_CARD_PAD + 68, header_y,
                  cw - DD_CARD_PAD * 2 - 68, TW_DD_HEADER_H,
                  "@dd_header", false);
    } else {
        draw_text(cr, layout, title[0] ? title : "Menu",
                  DD_PAD + DD_CARD_PAD, header_y,
                  cw - DD_CARD_PAD * 2, TW_DD_HEADER_H,
                  "@dd_header", false);
    }

    /* Menu items card. */
    dd_draw_card(cr, DD_PAD, card_y, cw, card_h);
    int y = card_y + TW_DD_CARD_PAD_Y;
    if (d->nrows <= 0) {
        draw_text(cr, layout, "No items",
                  DD_PAD + DD_CARD_PAD, y, cw - DD_CARD_PAD * 2, TW_DD_ROW_H,
                  "@dd_text_dim", true);
        return;
    }
    for (int i = 0; i < d->nrows; i++) {
        TrayMenuRow *row = &d->rows[i];
        if (row->separator) {
            dd_draw_sep(cr, DD_PAD + DD_CARD_PAD, y + TW_DD_SEP_H / 2,
                        cw - DD_CARD_PAD * 2);
            y += TW_DD_SEP_H;
            continue;
        }
        if (i == d->dd_hover && row->enabled && cw > 8) {
            dd_draw_hover_rect(cr, DD_PAD + 4, y + 1,
                               cw - 8, TW_DD_ROW_H - 2, 6.0);
        }
        const char *color = row->enabled ? "@dd_text" : "@dd_text_dim";
        int label_w = cw - DD_CARD_PAD * 2 - (row->submenu ? 18 : 0);
        if (label_w < 16) label_w = 16;
        draw_text(cr, layout, row->label, DD_PAD + DD_CARD_PAD, y,
                  label_w, TW_DD_ROW_H, color, false);
        if (row->submenu) {
            draw_text(cr, layout, "\xe2\x96\xb8",
                      width - DD_PAD - DD_CARD_PAD - 14, y,
                      16, TW_DD_ROW_H,
                      row->enabled ? "@accent" : "@dd_text_dim", false);
        }
        y += TW_DD_ROW_H;
    }
}

static bool tw_dd_step_hover(TrayWidgetData *d, int dir) {
    if (!d || d->nrows <= 0) return false;
    int cur = d->dd_hover;
    if (cur < 0 || cur >= d->nrows) {
        int start = dir > 0 ? 0 : d->nrows - 1;
        for (int step = 0; step < d->nrows; step++) {
            int idx = (start + dir * step + d->nrows) % d->nrows;
            if (!d->rows[idx].separator && d->rows[idx].enabled) {
                d->dd_hover = idx;
                return true;
            }
        }
        return false;
    }
    for (int step = 1; step <= d->nrows; step++) {
        int idx = (cur + dir * step + d->nrows) % d->nrows;
        if (!d->rows[idx].separator && d->rows[idx].enabled) {
            d->dd_hover = idx;
            return true;
        }
    }
    return false;
}

static bool tw_dd_go_back(Widget *w) {
    TrayWidgetData *d = w->data;
    if (!d || d->depth <= 0) return false;
    int owner_idx = tray_item_index_by_id(d->owner_id);
    if (owner_idx < 0) {
        close_menu(w);
        return true;
    }
    d->dd_hover = -1;
    d->depth--;
    load_menu(d, owner_idx, d->parent_ids[d->depth]);
    bar_dropdown_refresh_size(w->bar);
    return true;
}

static bool tw_dd_activate_row(Widget *w, int k, bool submenu_only,
                               bool focus_first_sub) {
    TrayWidgetData *d = w->data;
    int owner_idx = tray_item_index_by_id(d->owner_id);
    if (owner_idx < 0) {
        close_menu(w);
        return true;
    }
    if (k < 0 || k >= d->nrows) return false;
    TrayMenuRow *row = &d->rows[k];
    if (row->separator || !row->enabled) return false;
    if (row->submenu) {
        if (d->depth + 1 < 4) {
            d->parent_ids[d->depth + 1] = row->id;
            d->depth++;
            if (!load_menu(d, owner_idx, row->id)) {
                d->depth--;
            } else {
                d->dd_hover = -1;
                if (focus_first_sub) tw_dd_step_hover(d, 1);
            }
            bar_dropdown_refresh_size(w->bar);
        }
        return true;
    }
    if (submenu_only) return false;
    tray_menu_activate(owner_idx, row->id);
    close_menu(w);
    return true;
}

static bool dd_click(Widget *w, uint32_t button, int x, int y) {
    (void)button;
    TrayWidgetData *d = w->data;
    if (!d->dd_open) return false;
    int owner_idx = tray_item_index_by_id(d->owner_id);
    if (owner_idx < 0) {
        close_menu(w);
        return true;
    }
    int dd_w = bar_dropdown_width(w->bar);
    if (dd_w <= 0) dd_w = d->width > 0 ? d->width : TW_DD_MIN_W;
    int header_y = 0, card_y = 0, card_h = 0;
    tw_dd_geom(d, &header_y, &card_y, &card_h);
    if (x >= DD_PAD && x < dd_w - DD_PAD &&
        y >= header_y && y < header_y + TW_DD_HEADER_H) {
        /* Header: back out of a submenu, or close the menu. */
        if (d->depth > 0)
            tw_dd_go_back(w);
        else
            close_menu(w);
        return true;
    }
    int k = dd_row_at(d, dd_w, x, y);
    if (k < 0 || k >= d->nrows) return true;
    tw_dd_activate_row(w, k, false, false);
    return true;
}

static bool dd_key(Widget *w, uint32_t key, uint32_t state,
                   const char *utf8, uint32_t sym, uint32_t mods) {
    (void)utf8; (void)sym;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return false;
    TrayWidgetData *d = w->data;
    if (!d || !d->dd_open) return false;
    if (mods & (WL_MOD_CTRL | WL_MOD_ALT | WL_MOD_SUPER)) return false;

    if (key == KEY_ESC) {
        if (d->depth > 0) return tw_dd_go_back(w);
        return false;
    }
    if (key == KEY_LEFT || key == KEY_BACKSPACE) {
        return tw_dd_go_back(w);
    }

    int step = 0;
    if (key == KEY_DOWN || key == KEY_J) {
        step = 1;
    } else if (key == KEY_UP || key == KEY_K) {
        step = -1;
    } else if (key == KEY_TAB) {
        step = (mods & WL_MOD_SHIFT) ? -1 : 1;
    }
    if (step != 0)
        return tw_dd_step_hover(d, step);

    if (key == KEY_RIGHT) {
        if (d->dd_hover >= 0 && d->dd_hover < d->nrows)
            return tw_dd_activate_row(w, d->dd_hover, true, true);
        return false;
    }

    if (key == KEY_ENTER || key == KEY_KPENTER || key == KEY_SPACE) {
        if (d->dd_hover == TW_DD_HOVER_BACK && d->depth > 0)
            return tw_dd_go_back(w);
        if (d->dd_hover >= 0 && d->dd_hover < d->nrows)
            return tw_dd_activate_row(w, d->dd_hover, false, true);
        return false;
    }

    return false;
}

static bool tw_tooltip(Widget *w, int x, int y, char *buf, size_t cap,
                       bool *is_markup) {
    if (!buf || cap == 0) return false;
    if (is_markup) *is_markup = false;
    TrayWidgetData *d = w ? w->data : NULL;
    if (!d || d->dragging) return false;
    int nvis_items = 0, toggle_slot = -1;
    int nslots = tw_build_slots(d, &nvis_items, &toggle_slot);
    int slot = tw_slot_at(d, w, x, y, nslots, nvis_items, toggle_slot);
    if (slot < 0) return false;
    if (d->slots[slot].is_toggle) {
        snprintf(buf, cap, "%s",
                 d->collapsed ? "Show hidden tray icons" : "Hide tray icons");
        return buf[0] != '\0';
    }
    const char *title = tray_item_title(d->slots[slot].item_idx);
    if (title && title[0]) {
        snprintf(buf, cap, "%s", title);
        return buf[0] != '\0';
    }
    if (d->slots[slot].item_id != 0) {
        snprintf(buf, cap, "Tray item #%" PRIu64, d->slots[slot].item_id);
        return buf[0] != '\0';
    }
    return false;
}

static int dd_hover_id(Widget *w, int x, int y) {
    TrayWidgetData *d = w->data;
    int dd_w = bar_dropdown_width(w->bar);
    int dd_h = bar_dropdown_height(w->bar);
    if ((dd_w > 0 && x >= dd_w) || (dd_h > 0 && y >= dd_h)) return -1;
    return tw_dd_hit(d, dd_w, x, y);
}

static void dd_motion(Widget *w, int x, int y) {
    TrayWidgetData *d = w->data;
    d->dd_hover = dd_hover_id(w, x, y);
}

static void tw_destroy(Widget *w) {
    TrayWidgetData *d = w->data;
    if (!d) return;
    free(d->order_ids);
    free(d->slots);
    free(d->pinned);
    free(d);
}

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
    const char *s = widget_opt_str(cfg, "tray", "bg", "");
    snprintf(d->bg, sizeof(d->bg), "%s", s ? s : "");
    d->collapsible = widget_opt_bool(cfg, "tray", "collapsible", false);
    d->collapsed = d->collapsible
                       ? widget_opt_bool(cfg, "tray", "collapsed", true)
                       : false;
    d->hide_empty = widget_opt_bool(cfg, "tray", "hide_empty", true);
    s = widget_opt_str(cfg, "tray", "toggle_position", "start");
    d->toggle_at_end = (s && strcasecmp(s, "end") == 0);
    s = widget_opt_str(cfg, "tray", "collapse_icon", "");
    snprintf(d->collapse_icon, sizeof(d->collapse_icon), "%s", s ? s : "");
    s = widget_opt_str(cfg, "tray", "expand_icon", "");
    snprintf(d->expand_icon, sizeof(d->expand_icon), "%s", s ? s : "");
    s = widget_opt_str(cfg, "tray", "pinned", "");
    d->pinned = (s && s[0]) ? strdup(s) : NULL;
    /* Tell the tray backend which pixmap size to prefer when an item offers
     * several IconPixmap variants. */
    tray_set_icon_size(tw_slot_size(d));
    d->owner_id = 0;
    d->drag_drop_vis = -1;
    d->hover_slot = -1;
    d->dd_hover = -1;
    static const struct WidgetOps ops = {
        .measure = tw_measure,
        .draw = tw_draw,
        .click = tw_click,
        .press = tw_press,
        .drag_motion = tw_drag_motion,
        .release = tw_release,
        .cursor = tw_cursor,
        .motion = tw_motion,
        .hover_leave = tw_hover_leave,
        .dropdown_size = dd_size,
        .dropdown_draw = dd_draw,
        .dropdown_click = dd_click,
        .dropdown_motion = dd_motion,
        .dropdown_key = dd_key,
        .dropdown_hover_id = dd_hover_id,
        .dropdown_close = dd_on_close,
        .tooltip = tw_tooltip,
        .destroy = tw_destroy,
        .multi_item_dropdown = true,
        .dynamic_dropdown_height = true,
        .topics = STATEBUS_TOPIC_TRAY,
    };
    w->ops = &ops;
    return w;
}
