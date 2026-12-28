/* widget.h — widget interface and registry. */
#ifndef MP_WIDGET_H
#define MP_WIDGET_H

#include <stdbool.h>
#include <stdint.h>

#include <cairo/cairo.h>

#include "config.h"

struct Bar;

/* Wide enough for "lua:" plus the 64-byte Lua widget name limit
 * (LUA_WIDGET_NAME_MAX), so widget names are never truncated. */
#define WIDGET_NAME_MAX 80

typedef enum WidgetCursor {
    WIDGET_CURSOR_DEFAULT = 0,
    WIDGET_CURSOR_POINTER,
    WIDGET_CURSOR_GRAB,
    WIDGET_CURSOR_GRABBING,
} WidgetCursor;

struct Widget {
    char name[WIDGET_NAME_MAX];
    struct Bar *bar;
    const struct WidgetOps *ops;
    void *data;
    int x;
    int width;
    int width_min;
    int height;
    int opacity;             /* 0..100 whole-widget opacity (default 100) */
    int bg_opacity;          /* OPACITY_UNSET or 0..100 widget background/pill opacity */
    int dropdown_opacity;    /* OPACITY_UNSET or 0..100 drop-down whole opacity */
    int dropdown_bg_opacity; /* OPACITY_UNSET or 0..100 drop-down background opacity */
    bool align_center;
    bool upright;          /* vertical bar with rotate=false: rows stack upright */
    bool hovered;          /* pointer is currently over this widget */
    long long next_tick;   /* 0 = no timer */
    uint32_t topics;       /* instance StateBus subscription mask (init from ops->topics) */
};

struct WidgetOps {
    void (*init)(struct Widget *w);
    int  (*measure)(struct Widget *w, int h);
    void (*draw)(struct Widget *w, cairo_t *cr, int x, int y, int h);
    bool (*click)(struct Widget *w, uint32_t button, int x, int y);
    void (*scroll)(struct Widget *w, int axis, int delta);
    void (*tick)(struct Widget *w, long long now_ms);
    /* Drop-down: size it, then draw/click it. */
    void (*dropdown_size)(struct Widget *w, int *width, int *height);
    void (*dropdown_draw)(struct Widget *w, cairo_t *cr, int width, int height);
    bool (*dropdown_click)(struct Widget *w, uint32_t button, int x, int y);
    /* Pointer motion inside the drop-down surface (drop-down-local coords;
     * x = y = -1 when the pointer leaves). Widgets update their hovered row
     * here; bar.c repaints the drop-down if it is still open. */
    void (*dropdown_motion)(struct Widget *w, int x, int y);
    void (*dropdown_release)(struct Widget *w, uint32_t button, int x, int y);
    void (*dropdown_scroll)(struct Widget *w, int axis, int delta);
    /* Return true if the key was handled (so ESC can clear search before closing). */
    bool (*dropdown_key)(struct Widget *w, uint32_t key, uint32_t state,
                         const char *utf8, uint32_t sym, uint32_t mods);
    /* Return true while dragging a slider or a text input has focus. */
    bool (*dropdown_busy)(struct Widget *w);
    /* Optional periodic tick invoked only while this widget's drop-down is open. */
    void (*dropdown_tick)(struct Widget *w, long long now_ms);
    /* Hit-target id for motion dedup (-1 = none, -2 = always forward motion). */
    int  (*dropdown_hover_id)(struct Widget *w, int x, int y);
    void (*dropdown_close)(struct Widget *w);
    /* Pointer hover inside the widget's own bar area (no button pressed). */
    void (*hover_enter)(struct Widget *w, int x, int y);
    /* Called for every pointer motion while inside the widget, with
     * coordinates local to the widget (x - w->x). */
    void (*motion)(struct Widget *w, int x, int y);
    void (*hover_leave)(struct Widget *w);
    /* Optional pointer press/drag/release callbacks. Returning true from
     * press() establishes a pointer grab on `w` until button release, routing
     * drag_motion() and release() to `w` even outside its bounds. */
    bool (*press)(struct Widget *w, uint32_t button, int x, int y);
    void (*drag_motion)(struct Widget *w, int x, int y);
    void (*release)(struct Widget *w, uint32_t button, int x, int y, bool inside);
    /* Optional pointer cursor shape query (widget-local coords). */
    WidgetCursor (*cursor)(struct Widget *w, int x, int y);
    /* Optional hover tooltip query (widget-local coords). Writes a UTF-8
     * tooltip string into `buf` (sets `*is_markup` if Pango markup should be
     * parsed) and returns true when a tooltip should be displayed. */
    bool (*tooltip)(struct Widget *w, int x, int y, char *buf, size_t cap,
                    bool *is_markup);
    /* Optional container hooks (NULL on leaf widgets; implemented by pill.c). */
    struct Widget *(*hit_child)(struct Widget *w, int x, int y);
    bool (*owns_widget)(struct Widget *w, const struct Widget *target);
    int  (*child_count)(const struct Widget *w);
    struct Widget *(*child_at)(const struct Widget *w, int idx);
    void (*destroy)(struct Widget *w);
    /* True for multi-item widgets (taskbar, taglist) that handle bar clicks
     * themselves even while their own drop-down is open (e.g. switching target
     * or focusing a window/tag instead of having bar_button swallow the click). */
    bool multi_item_dropdown;
    /* True for popups whose content height changes while open (Lua dropdowns,
     * notifications, tray submenus, panel menu): allocates a fixed-height
     * canvas with atomic wl_surface_set_input_region so expand/collapse never
     * triggers compositor layer-surface resize animations/blinking. */
    bool dynamic_dropdown_height;
    /* StateBus topics whose changes require repainting this widget. Bars
     * repaint only the subscribed widgets (and damage only their region)
     * when a matching topic is published; 0 means "not state-driven". */
    uint32_t topics;
};

struct Widget *widget_create(const char *name, struct Bar *bar);
void widget_free(struct Widget *w);

int  widget_opt_int(const Config *cfg, const char *type, const char *key, int dflt);
int  widget_opt_opacity(const Config *cfg, const char *type, const char *key, int dflt);
bool widget_opt_bool(const Config *cfg, const char *type, const char *key, bool dflt);
const char *widget_opt_str(const Config *cfg, const char *type, const char *key,
                           const char *dflt);

#endif
