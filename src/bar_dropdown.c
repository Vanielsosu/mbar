/* bar_dropdown.c — layer-shell popup lifecycle and shared grouped-card
 * rendering helpers for bar drop-downs.
 *
 * Owns the drop-down surface, its cairo/pango targets, pointer/scroll/xkb
 * keyboard callbacks, key repeat, and autohide suppression while a slider drag
 * or text input is active. */

#include "bar_internal.h"

#include <linux/input.h>
#include <math.h>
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

bool bar_dd_busy(const Bar *bar) {
    if (!bar || !bar->dd.open || !bar->dd.owner) return false;
    if (bar->dd.pointer_grab) return true;
    return bar->dd.owner->ops && bar->dd.owner->ops->dropdown_busy &&
           bar->dd.owner->ops->dropdown_busy(bar->dd.owner);
}

int bar_dropdown_max_height(Bar *bar) {
    int out_h = 720;
    if (bar && bar->wl) {
        int nout = wayland_output_count(bar->wl);
        for (int i = 0; i < nout; i++) {
            const WlOutputInfo *oi = wayland_output(bar->wl, i);
            if (!oi || oi->height <= 0) continue;
            if (!bar->output_name[0] ||
                strcmp(oi->name, bar->output_name) == 0) {
                int scale = oi->scale > 0 ? oi->scale : 1;
                out_h = oi->height / scale;
                break;
            }
        }
    }
    int reserve = 64;
    if (bar) {
        reserve = bar_cfg_thickness(&bar->bcfg) + bar->bcfg.margin_y + 32;
        if (reserve < 48) reserve = 48;
    }
    int avail = out_h - reserve;
    if (avail > 680) avail = 680;
    if (avail < 240) avail = 240;
    return avail;
}

void bar_dropdown_defer_close(Bar *bar, int delay_ms) {
    if (!bar || !bar->dd.open) return;
    if (bar_dd_busy(bar)) {
        bar->dd.close_at = 0;
        return;
    }
    if (delay_ms <= 0) {
        bar->dd.close_at = 0;
        return;
    }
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

void bar_dropdown_set_next_tick(Bar *bar, long long when_ms) {
    if (!bar || !bar->dd.open) return;
    bar->dd.next_tick_ms = when_ms > 0 ? when_ms : 0;
}

void bar_dropdown_cancel_repeat(Bar *bar) {
    if (!bar) return;
    bar->dd.repeat_key = 0;
    bar->dd.repeat_sym = 0;
    bar->dd.repeat_mods = 0;
    bar->dd.repeat_utf8[0] = '\0';
    bar->dd.repeat_next_ms = 0;
}

/* ------------------------------------------------------------------ */
/* Shared grouped-card drawing helpers                                */
/* ------------------------------------------------------------------ */

void dd_draw_popup_bg(cairo_t *cr, int width, int height, int bg_opacity) {
    if (!cr || width <= 0 || height <= 0) return;
    double r, g, b, a;
    if (parse_color_bg("@dd_bg", bg_opacity, &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, DD_POPUP_RADIUS);
        cairo_fill(cr);
    }
    if (bg_opacity != 0) {
        draw_rounded_rect_stroke(cr, 0, 0, width, height, DD_POPUP_RADIUS,
                                 1.0, "@card_border", OPACITY_UNSET);
    }
}

void dd_draw_card(cairo_t *cr, double x, double y, double w, double h) {
    if (!cr || w <= 0 || h <= 0) return;
    double r, g, b, a;
    if (parse_color("@card_bg", &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, w, h, DD_CARD_RADIUS);
        cairo_fill(cr);
    }
    draw_rounded_rect_stroke(cr, x, y, w, h, DD_CARD_RADIUS,
                             1.0, "@card_border", OPACITY_UNSET);
}

void dd_draw_card_title(cairo_t *cr, PangoLayout *layout, const char *title,
                        int x, int y, int w) {
    if (!cr || !layout || !title || !title[0] || w <= 0) return;
    draw_text(cr, layout, title, x, y, w, DD_CARD_HEADER_H,
              "@dd_header", false);
}

void dd_draw_hover_rect(cairo_t *cr, double x, double y, double w, double h,
                        double radius) {
    if (!cr || w <= 0 || h <= 0) return;
    double r, g, b, a;
    if (parse_color("@dd_hover", &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, w, h, radius);
        cairo_fill(cr);
    }
}

void dd_draw_sep(cairo_t *cr, double x, double y, double w) {
    if (!cr || w <= 0) return;
    double r, g, b, a;
    if (parse_color("@card_border", &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        cairo_rectangle(cr, x, y, w, 1.0);
        cairo_fill(cr);
    }
}

void dd_draw_scrollbar(cairo_t *cr, double x, double y, double h,
                       int scroll_y, int content_h, int view_h) {
    if (!cr || h <= 4 || view_h <= 0 || content_h <= view_h) return;
    double max_scroll = (double)(content_h - view_h);
    double frac = (double)scroll_y / max_scroll;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    double thumb_h = h * ((double)view_h / (double)content_h);
    if (thumb_h < 24.0) thumb_h = 24.0;
    if (thumb_h > h) thumb_h = h;
    double thumb_y = y + frac * (h - thumb_h);
    double r, g, b, a;
    if (parse_color("@dd_text_dim", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a * 0.45);
        draw_rounded_rect(cr, x, thumb_y, 3.0, thumb_h, 1.5);
        cairo_fill(cr);
    }
}

void dd_draw_slider(cairo_t *cr, double x, double y, double w, double h,
                    double value, double min_v, double max_v,
                    double mark_v, bool warn_above, bool hover, bool active) {
    if (!cr || w <= 8 || h <= 0 || max_v <= min_v) return;
    double range = max_v - min_v;
    double t = (value - min_v) / range;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    double track_h = 6.0;
    double track_y = y + (h - track_h) * 0.5;
    double r, g, b, a;

    if (parse_color("@dd_track", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, track_y, w, track_h, track_h * 0.5);
        cairo_fill(cr);
    }

    bool show_mark = (mark_v > min_v && mark_v < max_v);
    double mark_t = show_mark ? (mark_v - min_v) / range : 1.0;
    double fill_w = w * t;
    if (fill_w > 0.5) {
        if (warn_above && show_mark && value > mark_v) {
            /* Base accent up to mark_v, warning colour above it. */
            double base_w = w * mark_t;
            if (base_w > fill_w) base_w = fill_w;
            if (parse_color("@accent", &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                draw_rounded_rect(cr, x, track_y, base_w, track_h,
                                  track_h * 0.5);
                cairo_fill(cr);
            }
            if (parse_color("@warn", &r, &g, &b, &a)) {
                cairo_save(cr);
                draw_rounded_rect(cr, x, track_y, fill_w, track_h,
                                  track_h * 0.5);
                cairo_clip(cr);
                cairo_set_source_rgba(cr, r, g, b, a);
                cairo_rectangle(cr, x + base_w, track_y, fill_w - base_w,
                                track_h);
                cairo_fill(cr);
                cairo_restore(cr);
            }
        } else {
            if (parse_color("@accent", &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                draw_rounded_rect(cr, x, track_y, fill_w, track_h,
                                  track_h * 0.5);
                cairo_fill(cr);
            }
        }
    }

    if (show_mark) {
        double mx = x + w * mark_t;
        if (parse_color("@dd_text_dim", &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a * 0.75);
            cairo_rectangle(cr, mx - 0.5, track_y - 2.0, 1.0, track_h + 4.0);
            cairo_fill(cr);
        }
    }

    double knob_r = (active || hover) ? 7.0 : 5.5;
    double kx = x + w * t;
    double ky = y + h * 0.5;
    const char *knob_col = (warn_above && show_mark && value > mark_v)
                               ? "@warn"
                               : "@dd_text";
    if (parse_color(knob_col, &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        cairo_arc(cr, kx, ky, knob_r, 0, 2.0 * M_PI);
        cairo_fill(cr);
    }
    if (active || hover) {
        if (parse_color("@accent", &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, 0.25);
            cairo_arc(cr, kx, ky, knob_r + 3.0, 0, 2.0 * M_PI);
            cairo_fill(cr);
        }
    }
}

void dd_draw_button(cairo_t *cr, PangoLayout *layout,
                    double x, double y, double w, double h,
                    const char *label, bool active, bool danger, bool hover) {
    if (!cr || w <= 0 || h <= 0) return;
    double r, g, b, a;
    const char *bg = danger ? (active ? "@danger" : "@danger_bg")
                   : active ? "@accent"
                   : hover  ? "@dd_hover"
                            : "@dd_track";
    const char *fg = danger ? (active ? "@sel_fg" : "@danger")
                   : active ? "@sel_fg"
                            : "@dd_text";
    if (parse_color(bg, &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, w, h, 6.0);
        cairo_fill(cr);
    }
    if (hover && (active || danger)) {
        draw_rounded_rect_stroke(cr, x, y, w, h, 6.0, 1.0,
                                 danger ? "@danger" : "@accent", OPACITY_UNSET);
    }
    if (label && label[0] && layout) {
        draw_text(cr, layout, label, (int)x, (int)y, (int)w, (int)h, fg, true);
    }
}

/* ------------------------------------------------------------------ */
/* Wayland popup callbacks                                            */
/* ------------------------------------------------------------------ */

static void dd_configure(WlSurface *s, int32_t w, int32_t h, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (w <= 0 || h <= 0) return;
    bool same_buf = (bar->dd.cs != NULL && bar->dd.cr != NULL &&
                     bar->dd.layout != NULL &&
                     cairo_image_surface_get_width(bar->dd.cs) == w &&
                     cairo_image_surface_get_height(bar->dd.cs) == h);
    bar->dd.surf_w = w;
    bar->dd.surf_h = h;
    if (bar->dd.w <= 0 || bar->dd.w > w) bar->dd.w = w;
    if (bar->dd.h <= 0 || bar->dd.h > h) bar->dd.h = h;
    bar->dd.content_y = bar->dd.anchor_top ? 0 : (bar->dd.surf_h - bar->dd.h);
    if (bar->dd.content_y < 0) bar->dd.content_y = 0;
    bar->dd.input_region_dirty = true;
    if (!same_buf) {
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
        bar->dd.cr = cairo_create(bar->dd.cs);
        cairo_font_options_t *fo = cairo_font_options_create();
        cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
        cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
        cairo_set_font_options(bar->dd.cr, fo);
        cairo_font_options_destroy(fo);
        bar->dd.layout = pango_cairo_create_layout(bar->dd.cr);
        if (bar->dd.layout && bar->font)
            pango_layout_set_font_description(bar->dd.layout, bar->font);
    }
    bar->dd.configured = true;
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

static int dd_compute_hover(const Bar *bar, Widget *owner, int x, int y) {
    if (!bar || !owner || !owner->ops) return -1;
    if (owner->ops->dropdown_hover_id)
        return owner->ops->dropdown_hover_id(owner, x, y);
    return -1;
}

static void dd_button(WlSurface *s, uint32_t button, uint32_t state,
                      int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (!bar->dd.open || !bar->dd.owner) return;
    y -= bar->dd.content_y;
    Widget *owner = bar->dd.owner;
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        bar->dd.pointer_grab = false;
        if (owner->ops->dropdown_release)
            owner->ops->dropdown_release(owner, button, x, y);
        if (bar->dd.open && bar->dd.owner == owner) {
            bar->dd.hover_row = dd_compute_hover(bar, owner, x, y);
            bar->dd.dirty = true;
            bar->dd.motion_dirty = false;
            if (!bar->dd.ptr_inside && !bar_dd_busy(bar) &&
                bar->dd.autohide_delay_ms > 0) {
                bar->dd.close_at =
                    render_now_ms() + bar->dd.autohide_delay_ms;
            }
        }
        return;
    }
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (owner->ops->dropdown_click) {
        owner->ops->dropdown_click(owner, button, x, y);
        if (bar->dd.open && bar->dd.owner == owner) {
            if (owner->ops->dropdown_busy && owner->ops->dropdown_busy(owner)) {
                bar->dd.pointer_grab = true;
                bar->dd.close_at = 0;
            }
            bar->dd.hover_row = dd_compute_hover(bar, owner, x, y);
            bar->dd.dirty = true;
            bar->dd.motion_dirty = false;
        }
    }
}

static void dd_axis(WlSurface *s, int32_t axis, int32_t value, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (!bar->dd.open || !bar->dd.owner || !bar->dd.owner->ops->dropdown_scroll)
        return;
    bar->dd.owner->ops->dropdown_scroll(bar->dd.owner, axis,
                                        bar_scroll_delta(value));
    bar->dd.dirty = true;
    bar->dd.motion_dirty = false;
}

static void dd_enter(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->dd.close_at = 0;
    bar->dd.ptr_inside = true;
}

/* Pointer motion over the drop-down surface: skip redundant repaints only
 * when the widget's dropdown_hover_id() confirms the target did not change and
 * no drag/interactive control is busy. Horizontal motion is always preserved
 * for interactive controls (sliders, buttons, tabs). */
static void dd_motion(WlSurface *s, int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    y -= bar->dd.content_y;
    bool was_inside = bar->dd.ptr_inside;
    int prev_x = bar->dd.px;
    int prev_y = bar->dd.py;
    bar->dd.px = x;
    bar->dd.py = y;
    bar->dd.ptr_inside = true;
    if (!bar->dd.open || !bar->dd.owner || !bar->dd.owner->ops->dropdown_motion)
        return;
    if (was_inside && x == prev_x && y == prev_y) return;

    Widget *owner = bar->dd.owner;
    bool busy = bar_dd_busy(bar);
    if (!busy && owner->ops->dropdown_hover_id) {
        int id = owner->ops->dropdown_hover_id(owner, x, y);
        if (id != -2 && id == bar->dd.hover_row) return;
        bar->dd.hover_row = id;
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
    if (bar->dd.open && bar->dd.owner && bar->dd.owner->ops->dropdown_motion &&
        !bar->dd.pointer_grab) {
        Widget *owner = bar->dd.owner;
        int prev_id = bar->dd.hover_row;
        owner->ops->dropdown_motion(owner, -1, -1);
        bar->dd.hover_row = -1;
        if (prev_id != -1 || !owner->ops->dropdown_hover_id) {
            bar->dd.dirty = true;
            bar->dd.motion_dirty = false;
        }
    }
    if (bar_dd_busy(bar)) {
        bar->dd.close_at = 0;
        return;
    }
    if (bar->dd.autohide_delay_ms > 0)
        bar->dd.close_at =
            render_now_ms() + bar->dd.autohide_delay_ms;
    else
        bar->dd.close_at = 0;
}

static bool dd_is_repeatable(uint32_t key, const char *utf8) {
    if (utf8 && utf8[0]) return true;
    return key == KEY_BACKSPACE || key == KEY_DELETE ||
           key == KEY_UP || key == KEY_DOWN ||
           key == KEY_LEFT || key == KEY_RIGHT ||
           key == KEY_TAB;
}

static void dd_dispatch_key(Bar *bar, uint32_t key, uint32_t state,
                            const char *utf8, uint32_t sym, uint32_t mods) {
    if (!bar || !bar->dd.open || !bar->dd.owner) return;
    Widget *owner = bar->dd.owner;
    bool handled = false;
    if (owner->ops->dropdown_key)
        handled = owner->ops->dropdown_key(owner, key, state, utf8, sym, mods);
    if (!handled && state == WL_KEYBOARD_KEY_STATE_PRESSED && key == KEY_ESC) {
        bar_dropdown_close(bar);
        return;
    }
    if (handled && bar->dd.open) {
        if (owner->ops->dropdown_busy && owner->ops->dropdown_busy(owner))
            bar->dd.close_at = 0;
        bar->dd.dirty = true;
        bar->dd.motion_dirty = false;
    }
}

static void dd_key_utf8(WlSurface *s, uint32_t key, uint32_t state,
                        const char *utf8, uint32_t sym, uint32_t mods,
                        void *ud) {
    (void)s;
    Bar *bar = ud;
    if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
        if (key == bar->dd.repeat_key) bar_dropdown_cancel_repeat(bar);
        if (bar->dd.open && bar->dd.owner && bar->dd.owner->ops->dropdown_key)
            bar->dd.owner->ops->dropdown_key(bar->dd.owner, key, state,
                                             utf8, sym, mods);
        return;
    }
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    if (dd_is_repeatable(key, utf8) && !(mods & (WL_MOD_CTRL | WL_MOD_ALT | WL_MOD_SUPER))) {
        int32_t rate = 0, delay = 0;
        wayland_keyboard_repeat_info(bar->wl, &rate, &delay);
        if (rate > 0 && delay > 0) {
            bar->dd.repeat_key = key;
            bar->dd.repeat_sym = sym;
            bar->dd.repeat_mods = mods;
            snprintf(bar->dd.repeat_utf8, sizeof(bar->dd.repeat_utf8), "%s",
                     utf8 ? utf8 : "");
            bar->dd.repeat_next_ms = render_now_ms() + delay;
        }
    } else {
        bar_dropdown_cancel_repeat(bar);
    }
    dd_dispatch_key(bar, key, state, utf8, sym, mods);
}

static void dd_key_leave(WlSurface *s, void *ud) {
    (void)s;
    bar_dropdown_cancel_repeat((Bar *)ud);
}

void bar_dd_tick(Bar *bar, long long now_ms) {
    if (!bar || !bar->dd.open || !bar->dd.owner) return;
    if (bar->dd.repeat_next_ms && now_ms >= bar->dd.repeat_next_ms) {
        int32_t rate = 0, delay = 0;
        wayland_keyboard_repeat_info(bar->wl, &rate, &delay);
        if (rate > 0 && bar->dd.repeat_key != 0) {
            long long step = 1000 / rate;
            if (step < 15) step = 15;
            bar->dd.repeat_next_ms = now_ms + step;
            dd_dispatch_key(bar, bar->dd.repeat_key,
                            WL_KEYBOARD_KEY_STATE_PRESSED,
                            bar->dd.repeat_utf8, bar->dd.repeat_sym,
                            bar->dd.repeat_mods);
            if (!bar->dd.open) return;
        } else {
            bar_dropdown_cancel_repeat(bar);
        }
    }
    if (bar->dd.owner->ops->dropdown_tick &&
        (!bar->dd.next_tick_ms || now_ms >= bar->dd.next_tick_ms)) {
        bar->dd.next_tick_ms = 0;
        bar->dd.owner->ops->dropdown_tick(bar->dd.owner, now_ms);
    }
}

void bar_dd_draw(Bar *bar) {
    if (!bar || !bar->dd.open || !bar->dd.cr || !bar->dd.cs || !bar->dd.owner) return;
    if (cairo_surface_status(bar->dd.cs) != CAIRO_STATUS_SUCCESS) return;
    if (!bar->dd.configured) return;
    int sw = bar->dd.surf_w;
    int sh = bar->dd.surf_h;
    if (sw <= 0 || sh <= 0 ||
        cairo_image_surface_get_width(bar->dd.cs) != sw ||
        cairo_image_surface_get_height(bar->dd.cs) != sh)
        return;
    cairo_save(bar->dd.cr);
    cairo_set_operator(bar->dd.cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(bar->dd.cr, 0, 0, 0, 0);
    cairo_paint(bar->dd.cr);
    cairo_set_operator(bar->dd.cr, CAIRO_OPERATOR_OVER);
    if (bar->dd.anim_open) {
        long long now = render_now_ms();
        if (bar->dd.anim_start == 0) bar->dd.anim_start = now;
        int dur = (bar->cfg && bar->cfg->animation_ms >= 50)
                      ? bar->cfg->animation_ms : 150;
        double t = (double)(now - bar->dd.anim_start) / (double)dur;
        if (t >= 1.0) {
            bar->dd.anim_alpha = 1.0;
            bar->dd.anim_open = false;
        } else {
            bar->dd.anim_alpha = 0.2 + 0.8 * anim_ease_out(t);
        }
    }
    int dd_op = bar_dd_opacity(bar, bar->dd.owner);
    double eff_alpha = opacity_to_alpha(dd_op) * bar->dd.anim_alpha;
    if (eff_alpha > 0.001 && bar->dd.owner->ops->dropdown_draw) {
        bool use_group = eff_alpha < 0.999;
        if (use_group) cairo_push_group(bar->dd.cr);
        cairo_save(bar->dd.cr);
        if (bar->dd.content_y != 0)
            cairo_translate(bar->dd.cr, 0.0, (double)bar->dd.content_y);
        cairo_rectangle(bar->dd.cr, 0, 0, bar->dd.w, bar->dd.h);
        cairo_clip(bar->dd.cr);
        bar->dd.owner->ops->dropdown_draw(bar->dd.owner, bar->dd.cr,
                                          bar->dd.w, bar->dd.h);
        cairo_restore(bar->dd.cr);
        if (use_group) {
            cairo_pop_group_to_source(bar->dd.cr);
            cairo_paint_with_alpha(bar->dd.cr, eff_alpha);
        }
    }
    cairo_restore(bar->dd.cr);
    cairo_surface_flush(bar->dd.cs);

    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(bar->dd.surface,
            (uint32_t)sw, (uint32_t)sh, &pixels, &stride);
    if (!buf || !pixels) {
        bar->dd.dirty = true;
        return;
    }
    unsigned char *src = cairo_image_surface_get_data(bar->dd.cs);
    int src_stride = cairo_image_surface_get_stride(bar->dd.cs);
    if (!src || src_stride <= 0) return;
    if (stride == src_stride && stride == sw * 4) {
        memcpy(pixels, src, (size_t)sh * (size_t)stride);
    } else {
        for (int y = 0; y < sh; y++)
            memcpy((unsigned char *)pixels + (size_t)y * stride,
                   src + (size_t)y * src_stride, (size_t)sw * 4);
    }
    if (bar->dd.input_region_dirty) {
        wayland_surface_set_input_region(bar->dd.surface, 0, bar->dd.content_y,
                                         bar->dd.w, bar->dd.h);
        bar->dd.input_region_dirty = false;
    }
    wayland_surface_cancel_frame(bar->dd.surface);
    wayland_surface_request_frame(bar->dd.surface);
    bar->dd.frame_pending = true;
    bar->dd.last_draw_ms = render_now_ms();
    bar->dd.dirty = bar->dd.anim_open;
    bar->dd.motion_dirty = false;
    wayland_surface_commit(bar->dd.surface, buf);
}

void bar_dropdown_redraw(Bar *bar) {
    if (!bar || !bar->dd.open) return;
    /* Coalesce redundant redraw requests within the same tick/event burst
     * into one frame-paced commit in bar_draw(). */
    bar->dd.dirty = true;
    bar->dd.motion_dirty = false;
}

static void bar_dropdown_open_internal(Bar *bar, Widget *owner, int anchor_x,
                                       bool hover_preview) {
    if (!bar || !owner) return;
    if (!owner->ops->dropdown_size || !owner->ops->dropdown_draw) return;
    bar_tip_hide(bar);

    bool want_kb = !hover_preview;
    bool want_excl = !hover_preview;

    int w = 0, h = 0;
    owner->ops->dropdown_size(owner, &w, &h);
    int max_h = bar_dropdown_max_height(bar);
    if (h > max_h) h = max_h;
    BarDropdownPlace p = bar_dropdown_place_margined(bar->bcfg.position,
                                                     bar->width, bar->height,
                                                     bar->bcfg.margin_x,
                                                     bar->bcfg.margin_y,
                                                     bar->bcfg.exclusive,
                                                     anchor_x, w, h);
    if (p.w <= 0 || p.h <= 0) return;

    bool use_headroom = !hover_preview &&
                        owner->ops->dynamic_dropdown_height &&
                        !bar_position_is_vertical(bar->bcfg.position);
    int want_surf_h = use_headroom ? max_h : p.h;
    if (want_surf_h < p.h) want_surf_h = p.h;

    bar->dd.w = p.w;
    bar->dd.h = p.h;
    bar->dd.anchor_top = p.anchor_top;
    bar->dd.input_region_dirty = true;

    bool freshly_opened = !bar->dd.open;
    bool need_configure = false;
    if (!bar->dd.surface) {
        bar->dd.configured = false;
        need_configure = true;
        WlSurfaceCfg sc = {
            .ns = "mbar-dropdown",
            .output = bar->output_name,
            .layer = 3,
            .anchor_top = p.anchor_top,
            .anchor_x = p.anchor_x,
            .full_width = false,
            .full_height = false,
            .width = p.w,
            .height = want_surf_h,
            .exclusive = 0,
            .margin_x = p.margin_x,
            .margin_y = p.margin_y,
            .keyboard = want_kb,
            .keyboard_exclusive = want_excl,
        };
        WlCallbacks cb = {
            .configure = dd_configure,
            .button = dd_button,
            .motion = dd_motion,
            .axis = dd_axis,
            .enter = dd_enter,
            .leave = dd_leave,
            .key_utf8 = dd_key_utf8,
            .key_leave = dd_key_leave,
            .frame = dd_frame,
            .ud = bar,
        };
        bar->dd.surface = wayland_surface_create(bar->wl, &sc, &cb);
        if (!bar->dd.surface) return;
    } else {
        wayland_surface_cancel_frame(bar->dd.surface);
        wayland_surface_set_exclusive(bar->dd.surface, 0);
        if (bar->dd.keyboard_exclusive != want_excl)
            wayland_surface_set_keyboard(bar->dd.surface, want_kb, want_excl);
        bool fits_surface = bar->dd.configured &&
                            bar->dd.surf_w == p.w &&
                            p.h <= bar->dd.surf_h &&
                            (use_headroom || bar->dd.surf_h == p.h);
        if (fits_surface) {
            bar->dd.content_y = bar->dd.anchor_top
                                    ? 0 : (bar->dd.surf_h - bar->dd.h);
            if (bar->dd.content_y < 0) bar->dd.content_y = 0;
            wayland_surface_set_margin(bar->dd.surface, p.margin_x, p.margin_y);
        } else {
            bar->dd.configured = false;
            need_configure = true;
            wayland_surface_set_geometry(bar->dd.surface, p.margin_x,
                                         p.margin_y, p.w, want_surf_h);
        }
    }
    bar->dd.owner = owner;
    bar->dd.anchor_x = anchor_x;
    bar->dd.open = true;
    bar->dd.keyboard_exclusive = want_excl;
    if (freshly_opened && bar->cfg && bar->cfg->animations) {
        bar->dd.anim_open = true;
        bar->dd.anim_start = 0;
        bar->dd.anim_alpha = 0.0;
    } else if (freshly_opened) {
        bar->dd.anim_open = false;
        bar->dd.anim_start = 0;
        bar->dd.anim_alpha = 1.0;
    }
    bar->dd.close_at = 0;
    /* Regular dropdowns stay open until explicitly dismissed. Hover previews
     * (taskbar/taglist) opt back in via bar_dropdown_set_autohide_delay(). */
    bar->dd.autohide_delay_ms = 0;
    bar->dd.px = -1;
    bar->dd.py = -1;
    bar->dd.ptr_inside = false;
    bar->dd.hover_row = -1;
    bar->dd.dirty = !need_configure;
    bar->dd.motion_dirty = false;
    bar->dd.frame_pending = false;
    bar->dd.pointer_grab = false;
    bar->dd.last_draw_ms = 0;
    bar->dd.next_tick_ms = 0;
    bar_dropdown_cancel_repeat(bar);
    bar_autohide_cancel(&bar->ah);
}

void bar_dropdown_open_at(Bar *bar, Widget *owner, int anchor_x) {
    if (!bar || !owner) return;
    if (bar->dd.open && bar->dd.owner != owner) bar_dropdown_close(bar);
    bar_dropdown_open_internal(bar, owner, anchor_x, false);
}

void bar_dropdown_open_hover_at(Bar *bar, Widget *owner, int anchor_x) {
    if (!bar || !owner) return;
    if (bar->dd.open && bar->dd.owner != owner) bar_dropdown_close(bar);
    bar_dropdown_open_internal(bar, owner, anchor_x, true);
}

void bar_dropdown_resize(Bar *bar, int w, int h) {
    if (!bar || !bar->dd.open || !bar->dd.surface || w <= 0 || h <= 0) return;
    int max_h = bar_dropdown_max_height(bar);
    if (h > max_h) h = max_h;
    BarDropdownPlace p = bar_dropdown_place_margined(bar->bcfg.position,
                                                     bar->width, bar->height,
                                                     bar->bcfg.margin_x,
                                                     bar->bcfg.margin_y,
                                                     bar->bcfg.exclusive,
                                                     bar->dd.anchor_x, w, h);
    if (p.w <= 0 || p.h <= 0) return;
    bool use_headroom = bar->dd.owner && bar->dd.owner->ops &&
                        bar->dd.owner->ops->dynamic_dropdown_height &&
                        !bar_position_is_vertical(bar->bcfg.position);
    if (bar->dd.configured && p.w == bar->dd.surf_w &&
        (p.h == bar->dd.surf_h || (use_headroom && p.h <= bar->dd.surf_h))) {
        bar->dd.w = p.w;
        bar->dd.h = p.h;
        bar->dd.anchor_top = p.anchor_top;
        bar->dd.content_y = bar->dd.anchor_top
                                ? 0 : (bar->dd.surf_h - bar->dd.h);
        if (bar->dd.content_y < 0) bar->dd.content_y = 0;
        bar->dd.input_region_dirty = true;
        wayland_surface_set_margin(bar->dd.surface, p.margin_x, p.margin_y);
        bar_dropdown_redraw(bar);
        return;
    }
    int want_surf_h = use_headroom ? max_h : p.h;
    if (want_surf_h < p.h) want_surf_h = p.h;
    bar->dd.w = p.w;
    bar->dd.h = p.h;
    bar->dd.anchor_top = p.anchor_top;
    bar->dd.input_region_dirty = true;
    bar->dd.configured = false;
    bar->dd.dirty = false;
    bar->dd.motion_dirty = false;
    bar->dd.frame_pending = false;
    bar->dd.last_draw_ms = 0;
    wayland_surface_cancel_frame(bar->dd.surface);
    wayland_surface_set_geometry(bar->dd.surface, p.margin_x, p.margin_y,
                                 p.w, want_surf_h);
}

void bar_dropdown_refresh_size(Bar *bar) {
    if (!bar || !bar->dd.open || !bar->dd.owner || !bar->dd.owner->ops->dropdown_size)
        return;
    int w = 0, h = 0;
    bar->dd.owner->ops->dropdown_size(bar->dd.owner, &w, &h);
    if (w > 0 && h > 0) bar_dropdown_resize(bar, w, h);
}

void bar_dropdown_toggle(Bar *bar, Widget *owner) {
    if (!bar || !owner) return;
    if (bar->dd.open && bar->dd.owner == owner) {
        bar_dropdown_close(bar);
        return;
    }
    if (bar->dd.open) bar_dropdown_close(bar);
    bar_dropdown_open_internal(bar, owner, owner->x, false);
}

void bar_dropdown_close(Bar *bar) {
    if (!bar || !bar->dd.open) return;
    Widget *owner = bar->dd.owner;
    bar->dd.open = false;
    bar->dd.owner = NULL;
    bar->dd.anchor_x = 0;
    bar->dd.w = 0;
    bar->dd.h = 0;
    bar->dd.surf_w = 0;
    bar->dd.surf_h = 0;
    bar->dd.content_y = 0;
    bar->dd.input_region_dirty = false;
    bar->dd.close_at = 0;
    bar->dd.configured = false;
    bar->dd.px = -1;
    bar->dd.py = -1;
    bar->dd.ptr_inside = false;
    bar->dd.hover_row = -1;
    bar->dd.dirty = false;
    bar->dd.motion_dirty = false;
    bar->dd.frame_pending = false;
    bar->dd.pointer_grab = false;
    bar->dd.last_draw_ms = 0;
    bar->dd.next_tick_ms = 0;
    bar->dd.keyboard_exclusive = false;
    bar->dd.anim_open = false;
    bar->dd.anim_start = 0;
    bar->dd.anim_alpha = 1.0;
    bar_dropdown_cancel_repeat(bar);
    if (owner && owner->ops->dropdown_motion)
        owner->ops->dropdown_motion(owner, -1, -1);
    if (owner && owner->ops->dropdown_close)
        owner->ops->dropdown_close(owner);
    if (bar->dd.surface) wayland_surface_destroy(bar->dd.surface);
    bar->dd.surface = NULL;
    if (bar->dd.cs) cairo_surface_destroy(bar->dd.cs);
    if (bar->dd.cr) cairo_destroy(bar->dd.cr);
    if (bar->dd.layout) g_object_unref(bar->dd.layout);
    bar->dd.cs = NULL;
    bar->dd.cr = NULL;
    bar->dd.layout = NULL;
    bar_autohide_arm_if_idle(&bar->ah, render_now_ms(),
                             bar->cfg->hide_delay_ms, bar->ptr_inside, false,
                             false);
}

void bar_dd_destroy(Bar *bar) {
    if (!bar) return;
    if (bar->dd.cs) cairo_surface_destroy(bar->dd.cs);
    if (bar->dd.cr) cairo_destroy(bar->dd.cr);
    if (bar->dd.layout) g_object_unref(bar->dd.layout);
    bar->dd.cs = NULL;
    bar->dd.cr = NULL;
    bar->dd.layout = NULL;
}
