/* taskbar.c — window buttons with optional icons. */

#include <linux/input.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "core/statebus.h"
#include "capture.h"
#include "icon.h"
#include "render.h"
#include "widget_int.h"

/* Drop-down geometry (see tb_dropdown_*). */
#define DD_W 320
#define DD_H 300
#define DD_PAD 10
#define DD_PREVIEW_W 300
#define DD_PREVIEW_H 170
#define DD_BTN_H 34
/* Compact drop-down: used when no live preview can be captured, so the
 * preview box is hidden instead of showing an empty/placeholder area. */
#define DD_H_SMALL 168

/* Which clients the taskbar lists. */
enum {
    TB_CLIENTS_MONITOR = 0,        /* every client on this bar's output */
    TB_CLIENTS_ALL = 1,            /* every client on every output */
    TB_CLIENTS_VISIBLE = 2,        /* visible clients on every output */
    TB_CLIENTS_VISIBLE_DISPLAY = 3 /* visible clients on this bar's output */
};

typedef struct {
    int show; /* 0 both, 1 icons only, 2 text only */
    int max_width;
    int padding;
    int spacing;
    int radius;
    int icon_size;
    int clients_mode; /* TB_CLIENTS_* */
    char fallback_icon[64]; /* named icon used when no app icon matches */
    char bg[32], active_bg[32], fg[32], active_fg[32];
    /* Optional active-window underline (off by default). */
    bool underline;
    int underline_height; /* 1..6 */
    char underline_color[32];
    /* Active pill inset (bar-level defaults, overridable per widget). */
    int pill_margin_x, pill_margin_y;
    /* Drop-down state: cached preview image and target client id. */
    int dd_client_id;
    cairo_surface_t *dd_img;
    /* Preview-on-hover state (see tb_hover_* / tb_tick). */
    int preview_hover;   /* 1 = open the preview menu when hovering a button */
    int preview_delay_ms;
    int preview_autohide_delay_ms;
    int hover_client_id;
    long long hover_at;
    int hover_btn;       /* index among matched buttons under the pointer, -1 */
} TaskbarData;

static const char *client_title(const IpcClient *c) {
    return (c->title[0] != '\0') ? c->title : c->appid;
}

/* Case-insensitive string equality (keeps the header set unchanged). */
static bool str_ieq(const char *a, const char *b) {
    return strcasecmp(a, b) == 0;
}

/* True when the client belongs to this taskbar's client set. Modes:
 *   monitor              all clients on this bar's output, including minimized
 *                        ones and windows on other tags;
 *   all                  like "monitor", but for every output;
 *   visible              only visible clients, on every output;
 *   visible-on-display   only visible clients on this bar's output. */
static bool client_matches(TaskbarData *d, Bar *bar, const IpcClient *c) {
    const BarState *st = bar_state(bar);
    bool on_this = !(c->monitor[0] &&
                     strcmp(c->monitor, st->monitor_name) != 0);
    bool visible = c->is_visible && !c->is_minimized;

    switch (d->clients_mode) {
    case TB_CLIENTS_ALL:
        return true;
    case TB_CLIENTS_VISIBLE:
        return visible;
    case TB_CLIENTS_VISIBLE_DISPLAY:
        return visible && on_this;
    case TB_CLIENTS_MONITOR:
    default:
        return on_this;
    }
}

/* Resolve a window icon: try the app id, then the window title, then the
 * configured fallback icon file ([widget.taskbar] icon, default "app"), then
 * the stock "application-x-executable" icon from the icon theme. */
static cairo_surface_t *client_icon(const TaskbarData *d, const IpcClient *c) {
    return icon_lookup_app(c->appid, c->title, d->icon_size, d->fallback_icon);
}

static int button_width(TaskbarData *d, Widget *w, const IpcClient *c) {
    PangoLayout *layout = bar_layout(w->bar);
    int tw = 0;

    if (d->show != 1) {
        pango_layout_set_font_description(layout, bar_font(w->bar));
        pango_layout_set_width(layout, -1);
        pango_layout_set_text(layout, client_title(c), -1);
        int pw = 0, ph = 0;
        pango_layout_get_pixel_size(layout, &pw, &ph);
        tw = pw;
    }

    cairo_surface_t *icon = NULL;
    if (d->show != 2)
        icon = client_icon(d, c);

    int bw;
    if (d->show == 1)
        bw = d->icon_size ? d->icon_size : 16;
    else if (d->show == 2)
        bw = tw;
    else
        bw = icon ? (d->icon_size + 6 + tw) : tw;

    bw += d->padding * 2;
    if (bw > d->max_width) bw = d->max_width;
    if (bw < d->padding * 2) bw = d->padding * 2;
    return bw;
}

static int tb_measure(Widget *w, int h) {
    (void)h;
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    const BarState *st = bar_state(bar);
    if (w->upright) {
        int n = 0;
        for (int i = 0; i < st->client_count; i++)
            if (client_matches(d, bar, &st->clients[i])) n++;
        int row_h = bar_upright_row_height(bar_bcfg(bar));
        return n > 0 ? n * row_h + (n - 1) * d->spacing : 0;
    }
    int total = 0;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!client_matches(d, bar, c)) continue;
        total += button_width(d, w, c) + d->spacing;
    }
    return total ? total - d->spacing : 0;
}

/* Draw one window button inside the rect (bx, by, bw, rect_h). */
static void tb_draw_button(Widget *w, cairo_t *cr, int bx, int by, int bw,
                           int rect_h, int btn_idx) {
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    PangoLayout *layout = bar_layout(bar);
    const BarState *st = bar_state(bar);
    const IpcClient *c = NULL;
    int idx = 0;
    for (int i = 0; i < st->client_count; i++) {
        if (!client_matches(d, bar, &st->clients[i])) continue;
        if (idx == btn_idx) { c = &st->clients[i]; break; }
        idx++;
    }
    if (!c) return;
    double r, g, b, a;

    const char *bg = c->is_focused ? d->active_bg : d->bg;
    const char *fg = c->is_focused ? d->active_fg : d->fg;
    /* Pill geometry: the button rect inset by the pill margins. */
    int dx = bx + d->pill_margin_x;
    int dw = bw - 2 * d->pill_margin_x;
    if (dw < 1) dw = 1;
    int dh = rect_h - 2 * d->pill_margin_y;
    if (dh < 4) dh = 4;
    int dy = by + d->pill_margin_y;
    if (parse_color(bg, &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, dx, dy, dw, dh, d->radius);
        cairo_fill(cr);
    }
    /* Hover highlight for a non-focused button (on top of its bg). */
    if (!c->is_focused && btn_idx == d->hover_btn) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.09);
        draw_rounded_rect(cr, dx, dy, dw, dh, d->radius);
        cairo_fill(cr);
    }
    /* Optional underline along the bottom of the focused client's pill,
     * inset 6px from each side. */
    if (c->is_focused && d->underline) {
        int uw = dw - 12;
        if (uw > 0 && parse_color(d->underline_color, &r, &g, &b, &a)) {
            int uh = d->underline_height;
            int ux = dx + 6;
            int uy = dy + dh - uh - 1;
            if (uy < dy) uy = dy;
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, ux, uy, uw, uh, uh / 2.0);
            cairo_fill(cr);
        }
    }

    int tx = bx + d->padding;
    if (d->show != 2) {
        cairo_surface_t *icon = client_icon(d, c);
        if (icon) {
            int isz = d->icon_size;
            /* Fit and centre the icon in its isz x isz slot: the surface
             * is not guaranteed to be exactly isz x isz. */
            render_icon_fit(cr, icon, tx, by + (rect_h - isz) / 2.0,
                            isz, isz);
            if (d->show == 0) tx += isz + 6;
        }
    }
    if (d->show != 1) {
        int max_tw = bw - (tx - bx) - d->padding;
        if (max_tw > 0)
            draw_text(cr, layout, client_title(c), tx, by, max_tw,
                      rect_h, fg, false);
    }
}

static void tb_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    const BarState *st = bar_state(bar);
    bool up = w->upright;
    int row_h = up ? bar_upright_row_height(bar_bcfg(bar)) : h;
    int rect_h = row_h - 8;
    if (rect_h < 8) rect_h = 8;
    int btn_idx = 0; /* index among matched buttons (matches button_index_at) */
    int bx = x;

    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!client_matches(d, bar, c)) continue;
        if (up) {
            int bw = w->width; /* bar.c sets width = bar thickness during draw */
            int by = y + btn_idx * (row_h + d->spacing) + (row_h - rect_h) / 2;
            tb_draw_button(w, cr, x, by, bw, rect_h, btn_idx);
        } else {
            int bw = button_width(d, w, c);
            int by = y + (row_h - rect_h) / 2;
            tb_draw_button(w, cr, bx, by, bw, rect_h, btn_idx);
            bx += bw + d->spacing;
        }
        btn_idx++;
    }
}

/* ------------------------------------------------------------------ */
/* Drop-down: live window preview + Close/Hide actions.                */
/* ------------------------------------------------------------------ */

/* Find the client with the given id in the bar state (NULL when gone). */
static const IpcClient *find_client(Bar *bar, int id) {
    if (id <= 0) return NULL;
    const BarState *st = bar_state(bar);
    for (int i = 0; i < st->client_count; i++)
        if (st->clients[i].id == id) return &st->clients[i];
    return NULL;
}

static void dd_clear_preview(TaskbarData *d) {
    if (d->dd_img) {
        cairo_surface_destroy(d->dd_img);
        d->dd_img = NULL;
    }
}

/* Logical-axis position (x for horizontal bars, y for upright rows). */
static int tb_pos(Widget *w, int x, int y) {
    return w->upright ? y : x;
}

/* Extent of a button along the logical axis. Upright rows span the bar
 * thickness (w->width is the row extent there, not the thickness). */
static int tb_button_extent(TaskbarData *d, Widget *w, const IpcClient *c) {
    return w->upright ? bar_width(w->bar) : button_width(d, w, c);
}

/* Map the click position to a visible button, exactly like tb_draw's
 * geometry. Returns the client or NULL when no button hit. */
static const IpcClient *button_at(TaskbarData *d, Widget *w, int x, int y) {
    Bar *bar = w->bar;
    const BarState *st = bar_state(bar);
    int pos = tb_pos(w, x, y);
    int bx = 0;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!client_matches(d, bar, c)) continue;
        int bw = tb_button_extent(d, w, c);
        if (pos >= bx && pos < bx + bw) return c;
        bx += bw + d->spacing;
    }
    return NULL;
}

/* Map widget-local coordinates to the index of the matched button under
 * them, or -1. Same geometry/order as tb_draw and button_at; bounds-checks
 * the current client list on every call. */
static int button_index_at(TaskbarData *d, Widget *w, int x, int y) {
    Bar *bar = w->bar;
    const BarState *st = bar_state(bar);
    int pos = tb_pos(w, x, y);
    int bx = 0, idx = 0;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!client_matches(d, bar, c)) continue;
        int bw = tb_button_extent(d, w, c);
        if (pos >= bx && pos < bx + bw) return idx;
        bx += bw + d->spacing;
        idx++;
    }
    return -1;
}

/* Bar-space logical anchor of the matched button for `client_id` (falls back
 * to w->x if the client is not currently matched). */
static int button_x_of(TaskbarData *d, Widget *w, int client_id) {
    Bar *bar = w->bar;
    const BarState *st = bar_state(bar);
    int bx = 0;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!client_matches(d, bar, c)) continue;
        if (c->id == client_id) return w->x + bx;
        bx += tb_button_extent(d, w, c) + d->spacing;
    }
    return w->x;
}

/* Close any currently open drop-down and open the preview for `client_id`
 * anchored beneath its button. */
static void tb_open_preview(Widget *w, int client_id) {
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    if (!find_client(bar, client_id)) return;
    int anchor_x = button_x_of(d, w, client_id);
    if (bar_dropdown_is_open(bar)) bar_dropdown_close(bar);
    dd_clear_preview(d);
    d->dd_client_id = client_id;
    bar_dropdown_open_at(bar, w, anchor_x);
    bar_dropdown_set_autohide_delay(bar, d->preview_autohide_delay_ms);
}

static void tb_dropdown_size(Widget *w, int *width, int *height) {
    TaskbarData *d = w->data;
    const IpcClient *c = find_client(w->bar, d->dd_client_id);
    if (!c) {
        *width = 0;
        *height = 0;
        return;
    }
    *width = DD_W;
    /* Capture here (before the surface is created) so the drop-down can be
     * sized for the content it will actually show: no preview -> compact. */
    bool capturable = c->is_visible && !c->is_minimized && c->width > 0 &&
                      c->height > 0 && capture_available();
    if (!d->dd_img && capturable)
        d->dd_img = capture_region(c->x, c->y, c->width, c->height, 500);
    *height = d->dd_img ? DD_H : DD_H_SMALL;
}

/* Draw the preview area: cached screencopy scaled to fit, or the app icon /
 * a placeholder with the window title when no capture is available. */
static void tb_dropdown_draw(Widget *w, cairo_t *cr, int width, int height) {
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    const IpcClient *c = find_client(bar, d->dd_client_id);
    PangoLayout *layout = bar_dd_layout(bar);
    double r, g, b, a;

    /* Background. */
    if (parse_color("#1d1a16f5", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 6);
        cairo_fill(cr);
    }

    int px = DD_PAD;
    int py = DD_PAD;
    bool compact = height < DD_H;

    /* Preview area: only when a live capture was available (captured in
     * tb_dropdown_size()); otherwise the box is omitted entirely. */
    if (d->dd_img && !compact) {
        double iw = cairo_image_surface_get_width(d->dd_img);
        double ih = cairo_image_surface_get_height(d->dd_img);
        if (iw > 0 && ih > 0) {
            double scale = DD_PREVIEW_W / iw;
            if (ih * scale > DD_PREVIEW_H) scale = DD_PREVIEW_H / ih;
            double dw = iw * scale, dh = ih * scale;
            cairo_save(cr);
            cairo_rectangle(cr, px, py, DD_PREVIEW_W, DD_PREVIEW_H);
            cairo_clip(cr);
            cairo_translate(cr,
                    px + (DD_PREVIEW_W - dw) / 2.0,
                    py + (DD_PREVIEW_H - dh) / 2.0);
            cairo_scale(cr, scale, scale);
            cairo_set_source_surface(cr, d->dd_img, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
    } else if (c && !compact) {
        /* Defensive: draw() ran without a cached preview. */
    }

    int ty;
    if (compact && c) {
        /* No preview available: a small app icon + title block. */
        cairo_surface_t *icon = client_icon(d, c);
        double iw = icon ? cairo_image_surface_get_width(icon) : 0;
        double ih = icon ? cairo_image_surface_get_height(icon) : 0;
        if (icon && iw > 0 && ih > 0) {
            int isz = 32;
            cairo_save(cr);
            cairo_translate(cr, px, py);
            cairo_scale(cr, isz / iw, isz / ih);
            cairo_set_source_surface(cr, icon, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
        ty = py + 44;
    } else {
        ty = py + DD_PREVIEW_H + 8;
    }
    if (c) {
        draw_text(cr, layout, client_title(c), px, ty, width - 2 * DD_PAD, 20,
                  "#e0e0e0", false);
        const char *hint = NULL;
        if (c->is_minimized)
            hint = "minimized — click to restore";
        else if (!c->is_visible)
            hint = "hidden on another tag";
        if (hint)
            draw_text(cr, layout, hint, px, ty + 20, width - 2 * DD_PAD, 18,
                      "#8a8a8a", false);
    }

    /* Close / Hide (or Restore) buttons at the bottom. */
    int by = height - DD_PAD - DD_BTN_H;
    int bw = (width - 2 * DD_PAD - 8) / 2;
    const char *labels[2] = {"Close", (c && c->is_minimized) ? "Restore" : "Hide"};
    const char *colors[2] = {"#e06c75", "#83e0f2"};
    for (int i = 0; i < 2; i++) {
        int bx = px + i * (bw + 8);
        if (parse_color("#2a2622ff", &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, bx, by, bw, DD_BTN_H, 6);
            cairo_fill(cr);
        }
        draw_text(cr, layout, labels[i], bx, by, bw, DD_BTN_H, colors[i],
                  true);
    }
}

static bool tb_dropdown_click(Widget *w, uint32_t button, int x, int y) {
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    int width = bar_dropdown_width(bar);
    int height = bar_dropdown_height(bar);
    if (width <= 0 || height <= 0) { width = DD_W; height = d->dd_img ? DD_H : DD_H_SMALL; }

    if (button != BTN_LEFT) {
        if (x >= 0 && x < width && y >= 0 && y < height) return true;
        return false;
    }

    const IpcClient *c = find_client(bar, d->dd_client_id);
    if (!c) {
        /* Client disappeared: just close. */
        dd_clear_preview(d);
        d->dd_client_id = 0;
        bar_dropdown_close(bar);
        return true;
    }

    /* Button hit area (must match tb_dropdown_draw). */
    int by = height - DD_PAD - DD_BTN_H;
    int bw = (width - 2 * DD_PAD - 8) / 2;
    if (y >= by && y < by + DD_BTN_H) {
        char cmd[80];
        if (x >= DD_PAD && x < DD_PAD + bw) {
            snprintf(cmd, sizeof(cmd), "killclient client,%d", c->id);
            backend_dispatch(bar_backend(bar), cmd);
        } else if (x >= DD_PAD + bw + 8 && x < DD_PAD + 2 * bw + 8) {
            snprintf(cmd, sizeof(cmd), "%s client,%d",
                     c->is_minimized ? "restore_minimized" : "minimized", c->id);
            backend_dispatch(bar_backend(bar), cmd);
        }
        dd_clear_preview(d);
        d->dd_client_id = 0;
        bar_dropdown_close(bar);
        bar_redraw(bar);
        return true;
    }

    /* Any other click inside the drop-down closes it. */
    if (x >= 0 && x < width && y >= 0 && y < height) {
        dd_clear_preview(d);
        d->dd_client_id = 0;
        bar_dropdown_close(bar);
        return true;
    }
    return false;
}

static bool tb_click(Widget *w, uint32_t button, int x, int y) {
    if (button != BTN_LEFT && button != BTN_RIGHT && button != BTN_MIDDLE)
        return false;
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    const IpcClient *c = button_at(d, w, x, y);
    if (!c) return false;

    if (button == BTN_LEFT) {
        if (bar_dropdown_is_open(bar) && bar_dropdown_owner(bar) == w)
            bar_dropdown_close(bar);
        char cmd[80];
        /* If the client lives on another monitor, focus that output
         * first so the compositor focuses the right screen. Failure is
         * ignored: focusid below still tries. */
        const BarState *st = bar_state(bar);
        if (c->monitor[0] && strcmp(c->monitor, st->monitor_name) != 0) {
            snprintf(cmd, sizeof(cmd), "focusmon,%s", c->monitor);
            backend_dispatch(bar_backend(bar), cmd);
        }
        /* A minimized window must be restored before it can take focus. */
        if (c->is_minimized) {
            snprintf(cmd, sizeof(cmd), "restore_minimized client,%d", c->id);
            backend_dispatch(bar_backend(bar), cmd);
        }
        /* mango's focusid takes the target client through the dispatch
         * "client,<id>" suffix: "focusid client,<id>". */
        snprintf(cmd, sizeof(cmd), "focusid client,%d", c->id);
        backend_dispatch(bar_backend(bar), cmd);
        bar_redraw(bar);
        return true;
    }

    if (button == BTN_MIDDLE) {
        if (bar_dropdown_is_open(bar) && bar_dropdown_owner(bar) == w)
            bar_dropdown_close(bar);
        char cmd[80];
        snprintf(cmd, sizeof(cmd), "%s client,%d",
                 c->is_minimized ? "restore_minimized" : "minimized", c->id);
        backend_dispatch(bar_backend(bar), cmd);
        return true;
    }

    /* BTN_RIGHT: open the drop-down for the clicked client; right-clicking
     * the same client again (while its drop-down is open) closes it instead
     * of reopening. Right-clicking another client switches the target. */
    bool was_open = bar_dropdown_is_open(bar);
    bool same_target = was_open && bar_dropdown_owner(bar) == w &&
                       d->dd_client_id == c->id;
    if (same_target) {
        bar_dropdown_close(bar);
        return true;
    }
    tb_open_preview(w, c->id);
    return true;
}

/* Cursor-priority preview tracking shared by tb_hover_enter and tb_motion:
 * - If a preview is already open for another window, immediately close it and
 *   open the preview for the window under the cursor.
 * - If the cursor returns to the already-previewed window, cancel any pending
 *   autohide close.
 * - If no preview is open yet and hover-preview is enabled, arm the open timer
 *   for the window under the cursor (or open immediately when delay == 0). */
static void tb_update_hover_preview(Widget *w, int x, int y) {
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    const IpcClient *c = button_at(d, w, x, y);
    bool dd_ours = bar_dropdown_is_open(bar) && bar_dropdown_owner(bar) == w;

    if (!c) {
        d->hover_client_id = 0;
        d->hover_at = 0;
        w->next_tick = 0;
        if (dd_ours)
            bar_dropdown_defer_close(bar, d->preview_autohide_delay_ms);
        return;
    }

    if (dd_ours) {
        if (d->dd_client_id == c->id) {
            bar_dropdown_cancel_close(bar);
            d->hover_client_id = 0;
            d->hover_at = 0;
            w->next_tick = 0;
            return;
        }
        /* Cursor moved to a different window while a preview is open:
         * close the old preview and open the new one immediately. */
        d->hover_client_id = 0;
        d->hover_at = 0;
        w->next_tick = 0;
        tb_open_preview(w, c->id);
        return;
    }

    if (!d->preview_hover) return;
    if (d->hover_client_id == c->id) return;
    if (d->preview_delay_ms <= 0) {
        d->hover_client_id = 0;
        d->hover_at = 0;
        w->next_tick = 0;
        tb_open_preview(w, c->id);
        return;
    }
    d->hover_client_id = c->id;
    d->hover_at = render_now_ms() + d->preview_delay_ms;
    w->next_tick = d->hover_at;
}

static void tb_motion(Widget *w, int x, int y) {
    TaskbarData *d = w->data;
    int idx = button_index_at(d, w, x, y);
    if (idx != d->hover_btn) {
        d->hover_btn = idx;
        bar_redraw(w->bar);
    }
    tb_update_hover_preview(w, x, y);
}

static void tb_hover_enter(Widget *w, int x, int y) {
    TaskbarData *d = w->data;
    d->hover_btn = -1; /* tb_motion() follows and sets the real index */
    tb_update_hover_preview(w, x, y);
}

static void tb_hover_leave(Widget *w) {
    TaskbarData *d = w->data;
    if (d->hover_btn != -1) {
        d->hover_btn = -1;
        bar_redraw(w->bar);
    }
    d->hover_client_id = 0;
    d->hover_at = 0;
    w->next_tick = 0;
    /* Give the pointer time to travel from the button into the menu. */
    if (bar_dropdown_is_open(w->bar) && bar_dropdown_owner(w->bar) == w)
        bar_dropdown_defer_close(w->bar, d->preview_autohide_delay_ms);
}

static void tb_tick(Widget *w, long long now_ms) {
    TaskbarData *d = w->data;
    if (!d->hover_client_id || now_ms < d->hover_at) {
        w->next_tick = d->hover_client_id ? d->hover_at : 0;
        return;
    }
    int id = d->hover_client_id;
    d->hover_client_id = 0;
    d->hover_at = 0;
    w->next_tick = 0;
    if (!find_client(w->bar, id)) return;
    if (bar_dropdown_is_open(w->bar) && bar_dropdown_owner(w->bar) == w &&
        d->dd_client_id == id)
        return;
    tb_open_preview(w, id);
}

static void tb_dropdown_close(Widget *w) {
    TaskbarData *d = w->data;
    dd_clear_preview(d);
    d->dd_client_id = 0;
}

static void tb_destroy(Widget *w) {
    TaskbarData *d = w->data;
    dd_clear_preview(d);
    free(d);
}

Widget *taskbar_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    TaskbarData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "taskbar");
    w->bar = bar;
    w->data = d;
    d->hover_btn = -1;

    const char *show = widget_opt_str(cfg, "taskbar", "show", "both");
    if (!strcmp(show, "icon") || !strcmp(show, "icons")) d->show = 1;
    else if (!strcmp(show, "text")) d->show = 2;
    else d->show = 0;
    const char *clients = widget_opt_str(cfg, "taskbar", "clients", "monitor");
    if (str_ieq(clients, "all"))
        d->clients_mode = TB_CLIENTS_ALL;
    else if (str_ieq(clients, "visible"))
        d->clients_mode = TB_CLIENTS_VISIBLE;
    else if (str_ieq(clients, "visible-on-display") ||
             str_ieq(clients, "visible_on_display"))
        d->clients_mode = TB_CLIENTS_VISIBLE_DISPLAY;
    else
        d->clients_mode = TB_CLIENTS_MONITOR;
    d->max_width = widget_opt_int(cfg, "taskbar", "max_width", 220);
    d->padding = widget_opt_int(cfg, "taskbar", "padding", 6);
    d->spacing = widget_opt_int(cfg, "taskbar", "spacing", 4);
    d->radius = widget_opt_int(cfg, "taskbar", "radius", 4);
    d->icon_size = widget_opt_int(cfg, "taskbar", "icon_size", 16);
    if (d->icon_size < 8) d->icon_size = 8;
    if (d->icon_size > 64) d->icon_size = 64;
    snprintf(d->fallback_icon, sizeof(d->fallback_icon), "%s",
             widget_opt_str(cfg, "taskbar", "icon", "app"));
    const char *preview = widget_opt_str(cfg, "taskbar", "preview", "click");
    d->preview_hover = (str_ieq(preview, "hover") || str_ieq(preview, "hover-open"));
    d->preview_delay_ms = widget_opt_int(cfg, "taskbar", "preview_delay_ms", 350);
    if (d->preview_delay_ms < 0) d->preview_delay_ms = 0;
    if (config_widget_opt(cfg, "taskbar", "preview-autohide-delay"))
        d->preview_autohide_delay_ms = widget_opt_int(cfg, "taskbar", "preview-autohide-delay", 300);
    else if (config_widget_opt(cfg, "taskbar", "preview_autohide_delay_ms"))
        d->preview_autohide_delay_ms = widget_opt_int(cfg, "taskbar", "preview_autohide_delay_ms", 300);
    else
        d->preview_autohide_delay_ms = widget_opt_int(cfg, "taskbar", "preview_autohide_delay", 300);
    if (d->preview_autohide_delay_ms < 0) d->preview_autohide_delay_ms = 0;
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "taskbar", "bg", "#3a3a3aff"));
    snprintf(d->active_bg, sizeof(d->active_bg), "%s",
             widget_opt_str(cfg, "taskbar", "active_bg", "#4a4a4aff"));
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "taskbar", "fg", "#ffffff"));
    snprintf(d->active_fg, sizeof(d->active_fg), "%s",
             widget_opt_str(cfg, "taskbar", "active_fg", "#ffffff"));
    d->underline = widget_opt_bool(cfg, "taskbar", "underline", false);
    d->underline_height = widget_opt_int(cfg, "taskbar", "underline_height", 2);
    if (d->underline_height < 1) d->underline_height = 1;
    if (d->underline_height > 6) d->underline_height = 6;
    /* The underline defaults to the configured active_fg when the user set
     * one explicitly, otherwise the accent colour. */
    const char *afg_opt = config_widget_opt(cfg, "taskbar", "active_fg");
    const char *ul_default = (afg_opt && afg_opt[0]) ? afg_opt : "#83e0f2";
    snprintf(d->underline_color, sizeof(d->underline_color), "%s",
             widget_opt_str(cfg, "taskbar", "underline_color", ul_default));
    {
        const BarCfg *bc = bar_bcfg(bar);
        d->pill_margin_x = widget_opt_int(cfg, "taskbar", "pill_margin_x",
                                          bc ? bc->pill_margin_x : 0);
        d->pill_margin_y = widget_opt_int(cfg, "taskbar", "pill_margin_y",
                                          bc ? bc->pill_margin_y : 0);
        if (d->pill_margin_x < 0) d->pill_margin_x = 0;
        if (d->pill_margin_x > 31) d->pill_margin_x = 31;
        if (d->pill_margin_y < 0) d->pill_margin_y = 0;
        if (d->pill_margin_y > 31) d->pill_margin_y = 31;
    }

    static const struct WidgetOps ops = {
        .measure = tb_measure,
        .draw = tb_draw,
        .click = tb_click,
        .dropdown_size = tb_dropdown_size,
        .dropdown_draw = tb_dropdown_draw,
        .dropdown_click = tb_dropdown_click,
        .dropdown_close = tb_dropdown_close,
        .hover_enter = tb_hover_enter,
        .motion = tb_motion,
        .hover_leave = tb_hover_leave,
        .tick = tb_tick,
        .destroy = tb_destroy,
        .multi_item_dropdown = true,
        .topics = STATEBUS_TOPIC_CLIENTS,
    };
    w->ops = &ops;
    return w;
}
