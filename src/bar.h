/* bar.h — one panel bar per (BarCfg, output). */
#ifndef MP_BAR_H
#define MP_BAR_H

#include <stdbool.h>
#include <stdint.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "config.h"
#include "ipc.h"

typedef struct Bar Bar;
typedef struct Widget Widget;
typedef struct Wl Wl;
typedef struct WlSurface WlSurface;

typedef struct {
    const char *monitor_name;
    IpcMonitor monitors[8];
    int monitor_count;
    IpcClient clients[64];
    int client_count;
    long long now_ms;
} BarState;

Bar *bar_create(const Config *cfg, const BarCfg *bcfg, const char *output,
                Ipc *ipc, Wl *wl);
void bar_destroy(Bar *bar);

/* Apply a shared compositor state snapshot (from watch streams); marks the bar
 * dirty only when the relevant data actually changed. */
void bar_apply_state(Bar *bar, const IpcMonitor *monitors, int monitor_count,
                     const IpcClient *clients, int client_count, long long now_ms);

/* IPC refresh (fallback polling path) + widget ticks + autohide state machine. */
void bar_refresh(Bar *bar, long long now_ms);
void bar_tick(Bar *bar, long long now_ms);

/* Render into the compositor if dirty (no-op while unconfigured or when the
 * compositor still holds both buffers). */
void bar_render_if_dirty(Bar *bar);

void bar_request_redraw(Bar *bar);
bool bar_configured(Bar *bar);
int bar_width(Bar *bar);
int bar_height(Bar *bar);

/* Next widget timer deadline (0 when none); main loop uses this for poll(). */
long long bar_next_deadline(Bar *bar, long long now_ms);

/* State accessors (widget_int.h wraps these for widgets). */
const BarState *bar_state(Bar *bar);
const Config *bar_config(Bar *bar);
Ipc *bar_ipc(Bar *bar);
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
