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

Bar *bar_create(const Config *cfg, const BarCfg *bcfg, const char *output,
                CompositorBackend *backend, Wl *wl, StateBus *bus);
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

/* True when an autohide bar should hide at `now` (not hidden, autohide armed
 * and due, no open drop-down, pointer not inside the drop-down). */
bool bar_should_autohide(const Bar *bar, long long now);

/* Normalise a Wayland pointer-axis value into the widget scroll convention:
 * delta > 0 = scroll up, delta < 0 = scroll down. Wayland sends positive
 * values for scrolling down, so the sign is inverted. */
static inline int bar_scroll_delta(int32_t wayland_value) {
    return -wayland_value;
}

void bar_redraw(Bar *bar);
bool bar_configured(Bar *bar);
int bar_width(Bar *bar);
int bar_height(Bar *bar);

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

/* Drop-down support: open/close the bar's popup surface for a widget. */
void bar_dropdown_toggle(Bar *bar, Widget *owner);
void bar_dropdown_close(Bar *bar);
bool bar_dropdown_is_open(Bar *bar);
Widget *bar_dropdown_owner(Bar *bar);
int bar_dropdown_width(Bar *bar);
int bar_dropdown_height(Bar *bar);
void bar_dropdown_defer_close(Bar *bar, int delay_ms);

#endif
