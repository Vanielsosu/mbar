/* bar_internal.h — shared state between bar.c, bar_layout.c and
 * bar_dropdown.c.  Not part of the widget API. */
#ifndef MP_BAR_INTERNAL_H
#define MP_BAR_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "bar.h"
#include "bar_autohide.h"
#include "bar_layout.h"
#include "core/statebus.h"
#include "widget.h"

struct Bar {
    const Config *cfg;
    BarCfg bcfg;
    char output_name[64];

    Wl *wl;
    WlSurface *surface;
    CompositorBackend *backend;
    StateBus *bus;
    int state_sub;
    BarState state;
    char monitor_name[64];

    Widget **widgets; /* left, centre, right */
    int nwidgets;
    int widgets_cap;
    int nleft;
    int ncenter;
    BarLayout lay;    /* computed geometry + hit-test boxes */
    Widget *hover;    /* widget under the pointer, for hover drop-downs */
    bool ptr_inside;  /* pointer is currently over the bar surface */
    int ptr_x, ptr_y; /* last pointer position in bar coordinates */

    cairo_surface_t *cs;
    cairo_t *cr;
    PangoLayout *layout;
    PangoFontDescription *font;
    PangoFontDescription *icon_font;
    int width, height;
    bool configured;
    bool dirty;       /* any repaint pending */
    bool dirty_all;   /* full repaint (layout/geometry/hover change) */
    uint32_t dirty_topics; /* state topics whose widgets need repainting */
    int dmg_x, dmg_y, dmg_w, dmg_h; /* damage of the pending partial frame */

    /* drop-down (owned by bar_dropdown.c) */
    struct {
        WlSurface *surface;
        cairo_surface_t *cs;
        cairo_t *cr;
        PangoLayout *layout;
        Widget *owner;
        int anchor_x;
        int w, h;
        bool open;
        bool configured; /* a buffer may only be attached after first configure */
        long long close_at;
        int autohide_delay_ms;
        int px, py;      /* last pointer position in drop-down-local coords */
        bool ptr_inside; /* pointer is currently over the drop-down surface */
    } dd;

    /* auto-hide state machine (bar_autohide.c) */
    BarAutohide ah;

    /* unused-space context menu + Quick settings submenu (bar.c) */
    Widget menu_widget;
    struct {
        bool settings_view;
        int hover_idx;
    } menu;
    BarPanelOps panel_ops;
    void *panel_ops_ud;
};

/* bar.c internals shared with bar_dropdown.c */
void bar_state_changed(Bar *bar, uint32_t topics);
bool bar_draw_topics(Bar *bar);
void bar_dd_draw(Bar *bar);
void bar_dd_destroy(Bar *bar);

#endif
