/* bar.h — one panel bar per (BarCfg, output). */
#ifndef MP_BAR_H
#define MP_BAR_H

#include <stdbool.h>
#include <stdint.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "config.h"
#include "platform/backend.h"

typedef struct Bar Bar;
typedef struct Widget Widget;
typedef struct Wl Wl;
typedef struct WlSurface WlSurface;
typedef struct StateBus StateBus;

typedef struct {
    const char *monitor_name;
    /* Dynamic per-bar state copies (grown on demand; freed in bar_destroy). */
    IpcMonitor *monitors;
    int monitor_count;
    int monitors_cap;
    IpcClient *clients;
    int client_count;
    int clients_cap;
    long long now_ms;
} BarState;

/* Host actions exposed to a bar's unused-space context menu and Quick
 * settings submenu. All callbacks are optional and run on the main loop. */
typedef struct {
    void (*reload)(void *ud);
    const char *(*theme)(void *ud);
    void (*set_theme)(void *ud, const char *theme);
    bool (*wallpaper_enabled)(void *ud);
    void (*set_wallpaper_enabled)(void *ud, bool enabled);
    const char *(*config_path)(void *ud);
} BarPanelOps;

Bar *bar_create(const Config *cfg, const BarCfg *bcfg, const char *output,
                CompositorBackend *backend, Wl *wl, StateBus *bus);
void bar_set_panel_ops(Bar *bar, const BarPanelOps *ops, void *ud);
void bar_destroy(Bar *bar);

/* Apply a shared compositor state snapshot (from watch streams); marks the bar
 * dirty only when the relevant data actually changed. */
void bar_apply_state(Bar *bar, const IpcMonitor *monitors, int monitor_count,
                     const IpcClient *clients, int client_count, long long now_ms);

/* Apply the compositor's current keyboard layout to every keyboard widget on
 * the bar (fed by the "watch keyboardlayout" stream or the fallback poll). */
void bar_apply_keyboard_layout(Bar *bar, const char *layout);

/* True when `w` is the bar widget currently under the pointer. */
bool bar_widget_hovered(Bar *bar, Widget *w);

/* IPC refresh (fallback polling path) + widget ticks + autohide state machine. */
void bar_refresh(Bar *bar, long long now_ms);
void bar_tick(Bar *bar, long long now_ms);

/* Render into the compositor if dirty (no-op while unconfigured or when the
 * compositor still holds both buffers). */
void bar_render_if_dirty(Bar *bar);

/* Horizontal start for the centred section of a bar. `left_end` is the first
 * x free after the left section (including its trailing gap) and `right_start`
 * is the last x free before the right section (including its leading gap); a
 * centre section of width `total` is centred in `width` when it fits in
 * [left_end, right_start], otherwise clamped deterministically so it never
 * moves left of the left section or beyond the bar's right edge (the left
 * section wins when both constraints cannot hold). */
static inline int bar_center_start(int width, int total, int left_end,
                                   int right_start) {
    int cx = (width - total) / 2;
    int hi = right_start - total;
    if (left_end <= hi) {
        if (cx < left_end) cx = left_end;
        if (cx > hi) cx = hi;
        return cx;
    }
    /* Not enough room: keep it at max(left_end, min(cx, width - total)). */
    int max_cx = width - total;
    if (cx > max_cx) cx = max_cx;
    if (cx < left_end) cx = left_end;
    return cx;
}

/* Inner edge-line layout for a bar of height `bar_h`: up to two full-width
 * strips of `width` px (clamped to 1..8, and never thicker than the bar)
 * along the top edge (y = 0) and/or the bottom edge (y = bar_h - width).
 * With both enabled and a bar shorter than 2*width the strips overlap
 * deterministically (bottom is painted last). Pure so tests can cover the
 * placement without Wayland. */
typedef struct {
    bool top;
    int top_y, top_h;
    bool bottom;
    int bottom_y, bottom_h;
} BarBorderLayout;

static inline BarBorderLayout bar_border_layout(int bar_h, bool show_top,
                                                bool show_bottom, int width) {
    BarBorderLayout l = {0};
    if (width < 1) width = 1;
    if (width > 8) width = 8;
    if (bar_h <= 0) return l;
    if (width > bar_h) width = bar_h;
    if (show_top) {
        l.top = true;
        l.top_y = 0;
        l.top_h = width;
    }
    if (show_bottom) {
        l.bottom = true;
        l.bottom_h = width;
        l.bottom_y = bar_h - width;
        if (l.bottom_y < 0) l.bottom_y = 0;
    }
    return l;
}

/* Pure autohide gate: hiding may only happen when no drop-down is open and
 * the pointer is not inside the drop-down surface. */
static inline bool bar_autohide_allowed(bool dropdown_open,
                                        bool pointer_in_dropdown) {
    return !dropdown_open && !pointer_in_dropdown;
}

/* Scaled window rectangle inside a tag preview minimap. Pure so tests can
 * cover geometry scaling without Wayland. */
typedef struct {
    int x, y, w, h;
} TagPreviewRect;

static inline TagPreviewRect tag_preview_map_rect(int mon_x, int mon_y,
                                                  int mon_w, int mon_h,
                                                  int cx, int cy,
                                                  int cw, int ch,
                                                  int map_x, int map_y,
                                                  int map_w, int map_h) {
    TagPreviewRect r = {map_x, map_y, 0, 0};
    if (map_w <= 0 || map_h <= 0 || cw <= 0 || ch <= 0) return r;
    if (mon_w <= 0) mon_w = 1920;
    if (mon_h <= 0) mon_h = 1080;

    double sx = (double)map_w / (double)mon_w;
    double sy = (double)map_h / (double)mon_h;
    double rx0 = (double)(cx - mon_x) * sx;
    double ry0 = (double)(cy - mon_y) * sy;
    double rx1 = (double)(cx - mon_x + cw) * sx;
    double ry1 = (double)(cy - mon_y + ch) * sy;

    if (rx0 < 0.0) rx0 = 0.0;
    if (ry0 < 0.0) ry0 = 0.0;
    if (rx1 > (double)map_w) rx1 = (double)map_w;
    if (ry1 > (double)map_h) ry1 = (double)map_h;
    if (rx0 > (double)map_w) rx0 = (double)map_w;
    if (ry0 > (double)map_h) ry0 = (double)map_h;

    int x0 = (int)(rx0 + 0.5);
    int y0 = (int)(ry0 + 0.5);
    int x1 = (int)(rx1 + 0.5);
    int y1 = (int)(ry1 + 0.5);
    int rw = x1 - x0;
    int rh = y1 - y0;

    /* Inset by 1px on each side so adjacent tiled windows stay distinct. */
    if (rw > 4) { x0 += 1; rw -= 2; }
    if (rh > 4) { y0 += 1; rh -= 2; }

    int min_w = map_w < 12 ? map_w : 12;
    int min_h = map_h < 12 ? map_h : 12;
    if (rw < min_w) {
        rw = min_w;
        if (x0 + rw > map_w) x0 = map_w - rw;
        if (x0 < 0) x0 = 0;
    }
    if (rh < min_h) {
        rh = min_h;
        if (y0 + rh > map_h) y0 = map_h - rh;
        if (y0 < 0) y0 = 0;
    }

    r.x = map_x + x0;
    r.y = map_y + y0;
    r.w = rw;
    r.h = rh;
    return r;
}

/* True when an autohide bar should hide at `now` (not hidden, autohide armed
 * and due, no open drop-down, pointer not inside the drop-down). */
bool bar_should_autohide(const Bar *bar, long long now);

/* Normalise a Wayland pointer-axis value into the widget scroll convention:
 * delta > 0 = scroll up, delta < 0 = scroll down. Wayland sends positive
 * values for scrolling down, so the sign is inverted. */
static inline int bar_scroll_delta(int32_t wayland_value) {
    return -wayland_value;
}

/* Map a physical surface point (sx, sy) into logical bar coordinates (lx, ly).
 * Vertical bars ("left"/"right") rotate logical horizontal space 90 degrees
 * clockwise onto the vertical surface (translate(surface_w, 0) + rotate(+pi/2)),
 * so lx runs top-to-bottom (sy) and ly runs right-to-left (surface_w - 1 - sx). */
static inline void bar_surface_to_logical(bool vertical, int surface_w,
                                          int sx, int sy, int *lx, int *ly) {
    if (!vertical) {
        if (lx) *lx = sx;
        if (ly) *ly = sy;
        return;
    }
    int y = surface_w - 1 - sx;
    if (y < 0) y = 0;
    if (surface_w > 0 && y >= surface_w) y = surface_w - 1;
    if (lx) *lx = sy;
    if (ly) *ly = y;
}

/* Map a logical bar damage rectangle (lx, ly, lw, lh) back into physical
 * surface coordinates for wl_surface_damage_buffer(). */
static inline void bar_logical_to_surface_rect(bool vertical, int surface_w,
                                               int lx, int ly, int lw, int lh,
                                               int *sx, int *sy,
                                               int *sw, int *sh) {
    if (!vertical) {
        if (sx) *sx = lx;
        if (sy) *sy = ly;
        if (sw) *sw = lw;
        if (sh) *sh = lh;
        return;
    }
    if (sx) *sx = surface_w - (ly + lh);
    if (sy) *sy = lx;
    if (sw) *sw = lh;
    if (sh) *sh = lw;
}

/* Autohide off-screen margin for a hidden bar of thickness `thick`. Keeps a
 * 3px (or 1px for tiny bars) transparent input sliver at the anchored edge.
 * For floating bars with a positive edge margin `m`, wlr-layer-shell lets this
 * negative margin override `m` so the bar still hides down to `sliver`;
 * callers restore `(bcfg->margin_x, bcfg->margin_y)` on reveal. */
static inline void bar_autohide_hidden_margin(const char *position, int thick,
                                              int *margin_x, int *margin_y) {
    int sliver = thick > 4 ? 3 : 1;
    int offset = -(thick - sliver);
    if (bar_position_is_vertical(position)) {
        if (margin_x) *margin_x = offset;
        if (margin_y) *margin_y = 0;
    } else {
        if (margin_x) *margin_x = 0;
        if (margin_y) *margin_y = offset;
    }
}

/* Drop-down popup placement computed purely from bar position, bar surface
 * size, logical anchor along the bar, and requested popup dimensions. */
typedef struct {
    bool anchor_top;
    int anchor_x;    /* 0 = left, 1 = right */
    int margin_x;
    int margin_y;
    int w, h;        /* clamped popup dimensions; 0 when invalid */
} BarDropdownPlace;

static inline BarDropdownPlace bar_dropdown_place(const char *position,
                                                  int bar_w, int bar_h,
                                                  int anchor_pos,
                                                  int dd_w, int dd_h) {
    BarDropdownPlace p = {0};
    if (dd_w <= 0 || dd_h <= 0 || bar_w <= 0 || bar_h <= 0) return p;
    if (bar_position_is_vertical(position)) {
        int h = dd_h > bar_h ? bar_h : dd_h;
        int py = anchor_pos;
        if (py + h > bar_h - 4) py = bar_h - h - 4;
        if (py < 4) py = 4;
        p.anchor_top = true;
        p.anchor_x = (position && strcmp(position, "right") == 0) ? 1 : 0;
        p.margin_x = 2;
        p.margin_y = py;
        p.w = dd_w;
        p.h = h;
        return p;
    }
    int w = dd_w > bar_w ? bar_w : dd_w;
    int px = anchor_pos;
    if (px + w > bar_w - 4) px = bar_w - w - 4;
    if (px < 4) px = 4;
    p.anchor_top = !(position && strcmp(position, "bottom") == 0);
    p.anchor_x = 0;
    p.margin_x = px;
    p.margin_y = 2;
    p.w = w;
    p.h = dd_h;
    return p;
}

/* Drop-down placement accounting for floating bar outer margins and whether
 * the bar reserves an exclusive zone. When `bar_exclusive` is true, the bar's
 * effective exclusive zone already clears `bar_thick + outer_margin`, so only
 * the along-bar margin is offset to stay aligned with the bar's widgets. */
static inline BarDropdownPlace bar_dropdown_place_margined(const char *position,
                                                           int bar_w, int bar_h,
                                                           int bar_mx, int bar_my,
                                                           bool bar_exclusive,
                                                           int anchor_pos,
                                                           int dd_w, int dd_h) {
    BarDropdownPlace p = bar_dropdown_place(position, bar_w, bar_h,
                                            anchor_pos, dd_w, dd_h);
    if (p.w <= 0 || p.h <= 0) return p;
    if (bar_mx < 0) bar_mx = 0;
    if (bar_my < 0) bar_my = 0;
    if (bar_position_is_vertical(position)) {
        p.margin_y += bar_my;
        if (!bar_exclusive) p.margin_x = bar_mx + bar_w + 2;
    } else {
        p.margin_x += bar_mx;
        if (!bar_exclusive) p.margin_y = bar_my + bar_h + 2;
    }
    return p;
}

void bar_redraw(Bar *bar);
bool bar_configured(Bar *bar);
int bar_width(Bar *bar);
int bar_height(Bar *bar);
const char *bar_output_name(const Bar *bar);
bool bar_is_hidden(const Bar *bar);
void bar_set_hidden(Bar *bar, bool hidden);
int bar_dd_opacity(Bar *bar, const Widget *owner);
int bar_dd_bg_opacity(Bar *bar, const Widget *owner);

/* Next widget timer deadline (0 when none); main loop uses this for poll(). */
long long bar_next_deadline(Bar *bar, long long now_ms);

/* State accessors (widget_int.h wraps these for widgets). */
const BarState *bar_state(Bar *bar);
const Config *bar_config(Bar *bar);
const BarCfg *bar_bcfg(Bar *bar);
CompositorBackend *bar_backend(Bar *bar);
Wl *bar_wl(Bar *bar);
WlSurface *bar_surface(Bar *bar);
cairo_t *bar_cairo(Bar *bar);
PangoLayout *bar_layout(Bar *bar);
PangoLayout *bar_dd_layout(Bar *bar);
PangoFontDescription *bar_font(Bar *bar);
PangoFontDescription *bar_icon_font(Bar *bar);
struct Widget **bar_widgets(Bar *bar, int *count);

/* Shared grouped-card drop-down layout tokens (src/bar_dropdown.c). */
#define DD_POPUP_RADIUS   12
#define DD_PAD            10
#define DD_CARD_GAP       8
#define DD_CARD_PAD       10
#define DD_CARD_PAD_Y     8
#define DD_CARD_RADIUS    8
#define DD_CARD_HEADER_H  22
#define DD_ROW_H          28
#define DD_SEP_H          9

/* Drop-down support: open/close the bar's popup surface for a widget. */
void bar_dropdown_toggle(Bar *bar, Widget *owner);
void bar_dropdown_open_at(Bar *bar, Widget *owner, int anchor_x);
/* Like bar_dropdown_open_at(), for hover previews (does not steal keyboard focus). */
void bar_dropdown_open_hover_at(Bar *bar, Widget *owner, int anchor_x);
void bar_dropdown_resize(Bar *bar, int w, int h);
void bar_dropdown_refresh_size(Bar *bar);
void bar_dropdown_close(Bar *bar);
void bar_dropdown_redraw(Bar *bar);
bool bar_dropdown_is_open(Bar *bar);
Widget *bar_dropdown_owner(Bar *bar);
int bar_dropdown_width(Bar *bar);
int bar_dropdown_height(Bar *bar);
int bar_dropdown_max_height(Bar *bar);
void bar_dropdown_defer_close(Bar *bar, int delay_ms);
void bar_dropdown_cancel_close(Bar *bar);
void bar_dropdown_set_autohide_delay(Bar *bar, int delay_ms);
void bar_dropdown_set_next_tick(Bar *bar, long long when_ms);
void bar_dropdown_cancel_repeat(Bar *bar);

/* Shared grouped-card drawing helpers (use @tokens from src/theme.c). */
void dd_draw_popup_bg(cairo_t *cr, int width, int height, int bg_opacity);
void dd_draw_card(cairo_t *cr, double x, double y, double w, double h);
void dd_draw_card_title(cairo_t *cr, PangoLayout *layout, const char *title,
                        int x, int y, int w);
void dd_draw_hover_rect(cairo_t *cr, double x, double y, double w, double h,
                        double radius);
void dd_draw_sep(cairo_t *cr, double x, double y, double w);
void dd_draw_scrollbar(cairo_t *cr, double x, double y, double h,
                       int scroll_y, int content_h, int view_h);
void dd_draw_slider(cairo_t *cr, double x, double y, double w, double h,
                    double value, double min_v, double max_v,
                    double mark_v, bool warn_above, bool hover, bool active);
void dd_draw_button(cairo_t *cr, PangoLayout *layout,
                    double x, double y, double w, double h,
                    const char *label, bool active, bool danger, bool hover);

#endif
