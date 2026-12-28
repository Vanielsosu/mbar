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
#include "wayland.h"
#include "widget.h"

typedef struct MenuRow MenuRow;
struct wl_buffer;

typedef struct {
    int x, y, w, h;
} BarRect;

typedef struct {
    struct wl_buffer *buf;
    bool full_sync;
    BarRect dirty;
} BarShmSlot;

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
    Widget *hover_anim_w;      /* widget whose hover pill is fading in/out */
    double hover_alpha;        /* current hover pill alpha 0..1 */
    double hover_from;         /* hover animation start alpha */
    double hover_to;           /* hover animation target alpha */
    long long hover_anim_start;/* 0 = settled */
    Widget *grab_widget; /* widget holding an active pointer button grab */
    uint32_t grab_button;
    WlCursorShape last_cursor;
    bool ptr_inside;  /* pointer is currently over the bar surface */
    int ptr_x, ptr_y; /* last pointer position in bar coordinates */

    cairo_surface_t *cs;
    cairo_t *cr;
    PangoLayout *layout;
    PangoFontDescription *font;
    PangoFontDescription *icon_font;
    int width, height;
    bool configured;
    bool dirty;          /* any repaint pending */
    bool dirty_all;      /* full repaint (layout/geometry/configure/autohide) */
    uint32_t dirty_topics; /* state topics whose widgets need repainting */
    bool *dirty_widgets; /* per-widget partial dirty flags (len widgets_cap) */
    bool has_dirty_widgets; /* true when any dirty_widgets[i] is set */
    int dmg_x, dmg_y, dmg_w, dmg_h; /* damage of the pending partial frame */
    BarShmSlot shm_slots[2]; /* double-buffer SHM sync tracking */

    /* drop-down (owned by bar_dropdown.c) */
    struct {
        WlSurface *surface;
        cairo_surface_t *cs;
        cairo_t *cr;
        PangoLayout *layout;
        Widget *owner;
        int anchor_x;
        int w, h;         /* visible popup content width & height */
        int surf_w, surf_h; /* allocated Wayland layer surface & Cairo canvas size */
        int content_y;    /* vertical draw/input offset inside canvas */
        bool anchor_top;  /* true = content sits at y=0; false = bottom-aligned */
        bool input_region_dirty;
        bool open;
        bool configured; /* a buffer may only be attached after first configure */
        long long close_at;
        int autohide_delay_ms;
        int px, py;      /* last pointer position in drop-down-local coords */
        bool ptr_inside; /* pointer is currently over the drop-down surface */
        int hover_row;   /* cached hover target id for motion dedup (-1 none) */
        bool dirty;      /* pending drop-down redraw */
        bool motion_dirty; /* true when dirty came only from pointer motion */
        bool frame_pending; /* waiting for compositor wl_surface.frame */
        bool pointer_grab; /* true while a slider/control drag is held */
        long long last_draw_ms; /* timestamp of last drop-down commit */
        long long next_tick_ms; /* next dropdown_tick deadline (0 = none) */
        uint32_t repeat_key;
        uint32_t repeat_sym;
        uint32_t repeat_mods;
        char repeat_utf8[32];
        long long repeat_next_ms;
        bool keyboard_exclusive;
        bool anim_open;
        long long anim_start;
        double anim_alpha;
    } dd;

    /* hover tooltip (owned by bar_tooltip.c) */
    struct {
        WlSurface *surface;
        cairo_surface_t *cs;
        cairo_t *cr;
        PangoLayout *layout;
        Widget *owner;
        int anchor_x;
        int local_x, local_y;
        int w, h;
        long long show_at;
        bool open;
        bool configured;
        bool dirty;
        bool markup;
        bool anim_open;
        long long anim_start;
        double anim_alpha;
        char text[1024];
    } tip;

    /* auto-hide state machine (bar_autohide.c) + optional slide animation */
    BarAutohide ah;
    bool manual_hidden; /* hidden via --ctl bar hide */
    bool ah_animating;
    bool ah_hiding;
    long long ah_anim_start;
    int ah_from_x, ah_from_y;
    int ah_to_x, ah_to_y;
    int ah_cur_x, ah_cur_y;

    /* unused-space context menu + Quick settings submenu (bar.c) */
    Widget menu_widget;
    struct {
        bool settings_view;
        int hover_idx;
        MenuRow *rows;   /* cached rows built on open / view switch / toggle */
        int nrows;
    } menu;
    BarPanelOps panel_ops;
    void *panel_ops_ud;
};

/* bar.c internals shared with bar_dropdown.c */
void bar_state_changed(Bar *bar, uint32_t topics);
bool bar_draw_topics(Bar *bar);
void bar_dd_draw(Bar *bar);
void bar_dd_destroy(Bar *bar);
void bar_dd_tick(Bar *bar, long long now_ms);
bool bar_dd_busy(const Bar *bar);

/* bar_tooltip.c internals */
void bar_tip_arm(Bar *bar, Widget *w, int anchor_x, int wx, int wy,
                 long long now_ms);
void bar_tip_hide(Bar *bar);
void bar_tip_tick(Bar *bar, long long now_ms);
void bar_tip_draw_if_dirty(Bar *bar);
long long bar_tip_next_deadline(const Bar *bar, long long now_ms);
void bar_tip_destroy(Bar *bar);

#endif
