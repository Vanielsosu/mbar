/* bar_dropdown.c — layer-shell popup lifecycle for a bar drop-down.
 *
 * Owns the drop-down surface, its cairo/pango targets and the pointer/key
 * callbacks; widget code only implements dropdown_size/draw/click/motion/
 * close hooks and bar.c calls bar_dd_draw() when repainting the bar. */

#include "bar_internal.h"

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client-protocol.h>

#include "bar.h"
#include "render.h"
#include "wayland.h"
#include "widgets/widget_int.h"

PangoLayout *bar_dd_layout(Bar *bar) {
    if (bar && bar->dd.layout) return bar->dd.layout;
    return bar ? bar->layout : NULL;
}

Widget *bar_dropdown_owner(Bar *bar) { return bar ? bar->dd.owner : NULL; }
int bar_dropdown_width(Bar *bar) { return bar ? bar->dd.w : 0; }
int bar_dropdown_height(Bar *bar) { return bar ? bar->dd.h : 0; }

void bar_dropdown_defer_close(Bar *bar, int delay_ms) {
    if (!bar || !bar->dd.open) return;
    if (delay_ms < 0) delay_ms = 0;
    bar->dd.close_at = render_now_ms() + delay_ms;
}

void bar_dropdown_cancel_close(Bar *bar) {
    if (!bar || !bar->dd.open) return;
    bar->dd.close_at = 0;
}

void bar_dropdown_set_autohide_delay(Bar *bar, int delay_ms) {
    if (!bar) return;
    if (delay_ms < 0) delay_ms = 0;
    bar->dd.autohide_delay_ms = delay_ms;
}

static void dd_configure(WlSurface *s, int32_t w, int32_t h, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (w <= 0 || h <= 0) return;
    bar->dd.w = w;
    bar->dd.h = h;
    if (bar->dd.cs) cairo_surface_destroy(bar->dd.cs);
    if (bar->dd.cr) cairo_destroy(bar->dd.cr);
    if (bar->dd.layout) g_object_unref(bar->dd.layout);
    bar->dd.cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(bar->dd.cs) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(bar->dd.cs);
        bar->dd.cs = NULL;
        bar->dd.cr = NULL;
        bar->dd.layout = NULL;
        bar->dd.configured = false;
        return;
    }
    bar->dd.configured = true;
    bar->dd.cr = cairo_create(bar->dd.cs);
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(bar->dd.cr, fo);
    cairo_font_options_destroy(fo);
    /* A PangoLayout is bound to the cairo context it was created with, so a
     * fresh menu surface needs a fresh layout (widgets use bar_dd_layout()
     * while drawing a drop-down). */
    bar->dd.layout = pango_cairo_create_layout(bar->dd.cr);
    if (bar->dd.layout && bar->font)
        pango_layout_set_font_description(bar->dd.layout, bar->font);
    bar->dd.hover_row = -1;
    bar->dd.dirty = false;
    bar->dd.motion_dirty = false;
    bar->dd.frame_pending = false;
    bar_dd_draw(bar);
}

static void dd_frame(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->dd.frame_pending = false;
}

static void dd_button(WlSurface *s, uint32_t button, uint32_t state,
                      int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (bar->dd.open && bar->dd.owner && bar->dd.owner->ops->dropdown_click) {
        bar->dd.owner->ops->dropdown_click(bar->dd.owner, button, x, y);
        if (bar->dd.open) bar->dd.hover_row = -2;
    }
}

static void dd_enter(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->dd.close_at = 0;
    bar->dd.ptr_inside = true;
}

/* Row-bucket estimator for built-in vertical-list drop-downs whose
 * dropdown_motion() maps (x, y) deterministically to a row index. Returns
 * true and sets *out_row when intra-row motion can be deduplicated safely;
 * returns false for dynamic-height (lua:*) or 2D (taglist minimap) popups. */
static bool dd_estimate_row(const Bar *bar, const Widget *owner,
                            int x, int y, int *out_row) {
    if (!bar || !owner || !out_row) return false;
    if (x < 0 || y < 0 || x >= bar->dd.w || y >= bar->dd.h) {
        if (strcmp(owner->name, "notifications") == 0 ||
            strcmp(owner->name, "tray") == 0 ||
            strcmp(owner->name, "keyboard") == 0) {
            *out_row = -1;
            return true;
        }
        return false;
    }
    if (strcmp(owner->name, "notifications") == 0) {
        /* DD_HEADER = 42, DD_ITEM_H = 58 (src/widgets/notifications.c). */
        *out_row = y < 42 ? -1 : (y - 42) / 58;
        return true;
    }
    if (strcmp(owner->name, "tray") == 0) {
        /* DD_HEADER = 30, DD_ROW_H = 26, rows at DD_HEADER + 2 (widgets/tray.c). */
        *out_row = y < 30 ? -1 : (y - 32) / 26;
        return true;
    }
    if (strcmp(owner->name, "keyboard") == 0) {
        /* KB_DD_PAD_Y = 8, KB_DD_HEADER_H = 30, KB_DD_ROW_H = 30,
         * KB_DD_SEP_H = 9 (src/widgets/keyboard.c). */
        int top = 38;
        if (bar->dd.h == 115) {
            /* Fallback view (nlayouts == 0): info row + 9px sep + Next layout. */
            *out_row = (y >= top + 30 + 9 && y < top + 30 + 9 + 30) ? 0 : -1;
            return true;
        }
        if (bar->dd.h >= 76 && (bar->dd.h - 46) % 30 == 0) {
            *out_row = y < top ? -1 : (y - top) / 30;
            return true;
        }
        return false;
    }
    return false;
}

/* Pointer motion over the drop-down surface: skip redundant repaints when
 * pointer coordinates or the hovered row have not changed, and coalesce
 * remaining motion redraws via bar->dd.dirty + wl_surface.frame. */
static void dd_motion(WlSurface *s, int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    bool was_inside = bar->dd.ptr_inside;
    int prev_x = bar->dd.px;
    int prev_y = bar->dd.py;
    bar->dd.px = x;
    bar->dd.py = y;
    bar->dd.ptr_inside = true;
    if (!bar->dd.open || !bar->dd.owner || !bar->dd.owner->ops->dropdown_motion)
        return;
    /* Ignore subpixel Wayland motion that rounds to the same integer pixel. */
    if (was_inside && x == prev_x && y == prev_y) return;

    Widget *owner = bar->dd.owner;
    if (owner == &bar->menu_widget) {
        int prev_hover = bar->menu.hover_idx;
        owner->ops->dropdown_motion(owner, x, y);
        bar->dd.hover_row = bar->menu.hover_idx;
        if (bar->menu.hover_idx == prev_hover) return;
        bar->dd.dirty = true;
        bar->dd.motion_dirty = true;
        return;
    }

    int row = -1;
    if (dd_estimate_row(bar, owner, x, y, &row)) {
        if (row == bar->dd.hover_row) return;
        bar->dd.hover_row = row;
        owner->ops->dropdown_motion(owner, x, y);
        bar->dd.dirty = true;
        bar->dd.motion_dirty = true;
        return;
    }

    /* Lua dropdowns are 1D vertical lists: purely horizontal motion strictly
     * inside the popup cannot change the hovered row. */
    if (was_inside && y == prev_y &&
        strncmp(owner->name, "lua:", 4) == 0 &&
        x >= 0 && x < bar->dd.w && prev_x >= 0 && prev_x < bar->dd.w) {
        return;
    }

    owner->ops->dropdown_motion(owner, x, y);
    bar->dd.dirty = true;
    bar->dd.motion_dirty = true;
}

static void dd_leave(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->dd.ptr_inside = false;
    bar->dd.px = -1;
    bar->dd.py = -1;
    if (bar->dd.open && bar->dd.owner && bar->dd.owner->ops->dropdown_motion) {
        Widget *owner = bar->dd.owner;
        if (owner == &bar->menu_widget) {
            int prev_hover = bar->menu.hover_idx;
            owner->ops->dropdown_motion(owner, -1, -1);
            bar->dd.hover_row = bar->menu.hover_idx;
            if (bar->menu.hover_idx != prev_hover) {
                bar->dd.dirty = true;
                bar->dd.motion_dirty = false;
            }
        } else if (strcmp(owner->name, "notifications") == 0 ||
                   strcmp(owner->name, "tray") == 0 ||
                   strcmp(owner->name, "keyboard") == 0) {
            int prev_row = bar->dd.hover_row;
            owner->ops->dropdown_motion(owner, -1, -1);
            bar->dd.hover_row = -1;
            if (prev_row != -1) {
                bar->dd.dirty = true;
                bar->dd.motion_dirty = false;
            }
        } else {
            owner->ops->dropdown_motion(owner, -1, -1);
            bar->dd.hover_row = -1;
            bar->dd.dirty = true;
            bar->dd.motion_dirty = false;
        }
    }
    int delay = bar->dd.autohide_delay_ms;
    if (delay < 0) delay = 0;
    bar->dd.close_at = render_now_ms() + delay;
}

static void dd_key(WlSurface *s, uint32_t key, uint32_t state, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED && key == KEY_ESC)
        bar_dropdown_close(bar);
}

void bar_dd_draw(Bar *bar) {
    if (!bar || !bar->dd.open || !bar->dd.cr || !bar->dd.cs || !bar->dd.owner) return;
    if (cairo_surface_status(bar->dd.cs) != CAIRO_STATUS_SUCCESS) return;
    /* Attaching a buffer to a layer surface that has not been configured yet is
     * a protocol violation: the compositor may drop the whole client.  The
     * surface is created asynchronously, so skip the first paint and let
     * dd_configure() draw once the configure event has arrived. */
    if (!bar->dd.configured) return;
    cairo_save(bar->dd.cr);
    cairo_set_operator(bar->dd.cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(bar->dd.cr, 0, 0, 0, 0);
    cairo_paint(bar->dd.cr);
    cairo_set_operator(bar->dd.cr, CAIRO_OPERATOR_OVER);
    int dd_op = bar_dd_opacity(bar, bar->dd.owner);
    if (dd_op > 0 && bar->dd.owner->ops->dropdown_draw) {
        if (dd_op < 100) cairo_push_group(bar->dd.cr);
        bar->dd.owner->ops->dropdown_draw(bar->dd.owner, bar->dd.cr,
                                          bar->dd.w, bar->dd.h);
        if (dd_op < 100) {
            cairo_pop_group_to_source(bar->dd.cr);
            cairo_paint_with_alpha(bar->dd.cr, opacity_to_alpha(dd_op));
        }
    }
    cairo_restore(bar->dd.cr);
    cairo_surface_flush(bar->dd.cs);

    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(bar->dd.surface,
            (uint32_t)bar->dd.w, (uint32_t)bar->dd.h, &pixels, &stride);
    if (!buf || !pixels) {
        bar->dd.dirty = true;
        return;
    }
    unsigned char *src = cairo_image_surface_get_data(bar->dd.cs);
    int src_stride = cairo_image_surface_get_stride(bar->dd.cs);
    if (!src || src_stride <= 0) return;
    if (stride == src_stride && stride == bar->dd.w * 4) {
        memcpy(pixels, src, (size_t)bar->dd.h * (size_t)stride);
    } else {
        for (int y = 0; y < bar->dd.h; y++)
            memcpy((unsigned char *)pixels + (size_t)y * stride,
                   src + (size_t)y * src_stride, (size_t)bar->dd.w * 4);
    }
    wayland_surface_cancel_frame(bar->dd.surface);
    wayland_surface_request_frame(bar->dd.surface);
    bar->dd.frame_pending = true;
    bar->dd.last_draw_ms = render_now_ms();
    bar->dd.dirty = false;
    bar->dd.motion_dirty = false;
    wayland_surface_commit(bar->dd.surface, buf);
}

void bar_dropdown_redraw(Bar *bar) {
    if (!bar || !bar->dd.open) return;
    bar->dd.motion_dirty = false;
    bar_dd_draw(bar);
}

static void bar_dropdown_open_internal(Bar *bar, Widget *owner, int anchor_x) {
    if (!bar || !owner) return;
    if (!owner->ops->dropdown_size || !owner->ops->dropdown_draw) return;

    int w = 0, h = 0;
    owner->ops->dropdown_size(owner, &w, &h);
    BarDropdownPlace p = bar_dropdown_place_margined(bar->bcfg.position,
                                                     bar->width, bar->height,
                                                     bar->bcfg.margin_x,
                                                     bar->bcfg.margin_y,
                                                     bar->bcfg.exclusive,
                                                     anchor_x, w, h);
    if (p.w <= 0 || p.h <= 0) return;

    if (!bar->dd.surface) {
        bar->dd.configured = false; /* wait for dd_configure() before drawing */
        WlSurfaceCfg sc = {
            .ns = "mbar-dropdown",
            .output = bar->output_name,
            .layer = 3,
            .anchor_top = p.anchor_top,
            .anchor_x = p.anchor_x,
            .full_width = false,
            .full_height = false,
            .width = p.w,
            .height = p.h,
            .exclusive = 0,
            .margin_x = p.margin_x,
            .margin_y = p.margin_y,
            .keyboard = true,
        };
        WlCallbacks cb = {
            .configure = dd_configure,
            .button = dd_button,
            .motion = dd_motion,
            .enter = dd_enter,
            .leave = dd_leave,
            .key = dd_key,
            .frame = dd_frame,
            .ud = bar,
        };
        bar->dd.surface = wayland_surface_create(bar->wl, &sc, &cb);
        if (!bar->dd.surface) return;
    } else {
        /* Reusing the surface for a different owner/anchor: set_size() commits a
         * null buffer (unmapping the layer surface), so wait for the following
         * configure before attaching a new buffer again. */
        bar->dd.configured = false;
        wayland_surface_cancel_frame(bar->dd.surface);
        wayland_surface_set_exclusive(bar->dd.surface, 0);
        wayland_surface_set_margin(bar->dd.surface, p.margin_x, p.margin_y);
        wayland_surface_set_size(bar->dd.surface, p.w, p.h);
    }
    bar->dd.owner = owner;
    bar->dd.anchor_x = anchor_x;
    bar->dd.w = p.w;
    bar->dd.h = p.h;
    bar->dd.open = true;
    bar->dd.close_at = 0;
    bar->dd.autohide_delay_ms = 300;
    bar->dd.px = -1;
    bar->dd.py = -1;
    bar->dd.ptr_inside = false;
    bar->dd.hover_row = -1;
    bar->dd.dirty = false;
    bar->dd.motion_dirty = false;
    bar->dd.frame_pending = false;
    bar->dd.last_draw_ms = 0;
    /* An open drop-down keeps an autohide bar visible: cancel any pending
     * hide timer. bar_tick()/bar_should_autohide() suppress hiding while the
     * drop-down stays open. */
    bar_autohide_cancel(&bar->ah);
}

void bar_dropdown_open_at(Bar *bar, Widget *owner, int anchor_x) {
    if (!bar || !owner) return;
    if (bar->dd.open && bar->dd.owner != owner) bar_dropdown_close(bar);
    bar_dropdown_open_internal(bar, owner, anchor_x);
}

void bar_dropdown_resize(Bar *bar, int w, int h) {
    if (!bar || !bar->dd.open || !bar->dd.surface || w <= 0 || h <= 0) return;
    BarDropdownPlace p = bar_dropdown_place_margined(bar->bcfg.position,
                                                     bar->width, bar->height,
                                                     bar->bcfg.margin_x,
                                                     bar->bcfg.margin_y,
                                                     bar->bcfg.exclusive,
                                                     bar->dd.anchor_x, w, h);
    if (p.w <= 0 || p.h <= 0) return;
    if (p.w == bar->dd.w && p.h == bar->dd.h) {
        bar_dropdown_redraw(bar);
        return;
    }
    bar->dd.w = p.w;
    bar->dd.h = p.h;
    bar->dd.configured = false;
    bar->dd.dirty = false;
    bar->dd.motion_dirty = false;
    bar->dd.frame_pending = false;
    bar->dd.last_draw_ms = 0;
    wayland_surface_cancel_frame(bar->dd.surface);
    wayland_surface_set_margin(bar->dd.surface, p.margin_x, p.margin_y);
    wayland_surface_set_size(bar->dd.surface, p.w, p.h);
}

void bar_dropdown_toggle(Bar *bar, Widget *owner) {
    if (!bar || !owner) return;
    if (bar->dd.open && bar->dd.owner == owner) {
        bar_dropdown_close(bar);
        return;
    }
    if (bar->dd.open) bar_dropdown_close(bar);
    bar_dropdown_open_internal(bar, owner, owner->x);
}

void bar_dropdown_close(Bar *bar) {
    if (!bar || !bar->dd.open) return;
    Widget *owner = bar->dd.owner;
    bar->dd.open = false;
    bar->dd.owner = NULL;
    bar->dd.anchor_x = 0;
    bar->dd.close_at = 0;
    bar->dd.configured = false;
    bar->dd.px = -1;
    bar->dd.py = -1;
    bar->dd.ptr_inside = false;
    bar->dd.hover_row = -1;
    bar->dd.dirty = false;
    bar->dd.motion_dirty = false;
    bar->dd.frame_pending = false;
    bar->dd.last_draw_ms = 0;
    if (owner && owner->ops->dropdown_motion)
        owner->ops->dropdown_motion(owner, -1, -1);
    if (owner && owner->ops->dropdown_close)
        owner->ops->dropdown_close(owner);
    if (bar->dd.surface) wayland_surface_destroy(bar->dd.surface);
    bar->dd.surface = NULL;
    /* The cached cairo target belongs to the destroyed surface; leaving it
     * around made the next open paint a stale-size image into a brand-new
     * (not yet configured) surface. */
    if (bar->dd.cs) cairo_surface_destroy(bar->dd.cs);
    if (bar->dd.cr) cairo_destroy(bar->dd.cr);
    if (bar->dd.layout) g_object_unref(bar->dd.layout);
    bar->dd.cs = NULL;
    bar->dd.cr = NULL;
    bar->dd.layout = NULL;
    /* Closing the drop-down re-arms auto-hide unless the pointer is already
     * back on the bar (bar_leave() skipped arming while the pointer was over
     * the drop-down, and bar_tick() kept clearing hide_at while it was open). */
    bar_autohide_arm_if_idle(&bar->ah, render_now_ms(),
                             bar->cfg->hide_delay_ms, bar->ptr_inside, false,
                             false);
}

/* Release cached cairo/pango objects at bar destruction (called after
 * bar_dropdown_close()). */
void bar_dd_destroy(Bar *bar) {
    if (!bar) return;
    if (bar->dd.cs) cairo_surface_destroy(bar->dd.cs);
    if (bar->dd.cr) cairo_destroy(bar->dd.cr);
    if (bar->dd.layout) g_object_unref(bar->dd.layout);
    bar->dd.cs = NULL;
    bar->dd.cr = NULL;
    bar->dd.layout = NULL;
}
