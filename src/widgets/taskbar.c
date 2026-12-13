/* taskbar.c — window buttons with optional icons. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "icon.h"
#include "render.h"
#include "widget_int.h"

typedef struct {
    int show; /* 0 both, 1 icons only, 2 text only */
    int max_width;
    int padding;
    int spacing;
    int radius;
    int icon_size;
    int all_monitors; /* 0: clients of this bar's monitor, 1: all monitors */
    char bg[32], active_bg[32], fg[32], active_fg[32];
} TaskbarData;

static const char *client_title(const IpcClient *c) {
    return (c->title[0] != '\0') ? c->title : c->appid;
}

/* Case-insensitive string equality (keeps the header set unchanged). */
static bool str_ieq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool visible_here(TaskbarData *d, Bar *bar, const IpcClient *c) {
    const BarState *st = bar_state(bar);
    if (!c->is_visible) return false;
    if (d->all_monitors) return true;
    if (c->monitor[0] && strcmp(c->monitor, st->monitor_name) != 0) return false;
    return true;
}

/* Resolve a window icon: try the app id, then the window title, then the
 * stock "application-x-executable" icon from the icon theme. */
static cairo_surface_t *client_icon(const TaskbarData *d, const IpcClient *c) {
    cairo_surface_t *icon = NULL;
    if (c->appid[0]) icon = icon_lookup(c->appid, d->icon_size);
    if (!icon && c->title[0]) icon = icon_lookup(c->title, d->icon_size);
    if (!icon) icon = icon_lookup("application-x-executable", d->icon_size);
    return icon;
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
    int total = 0;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!visible_here(d, bar, c)) continue;
        total += button_width(d, w, c) + d->spacing;
    }
    return total ? total - d->spacing : 0;
}

static void tb_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    const BarState *st = bar_state(bar);
    PangoLayout *layout = bar_layout(bar);
    int rect_h = h - 8;
    if (rect_h < 8) rect_h = 8;
    int bx = x;

    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!visible_here(d, bar, c)) continue;
        int bw = button_width(d, w, c);
        int by = y + (h - rect_h) / 2;
        double r, g, b, a;

        const char *bg = c->is_focused ? d->active_bg : d->bg;
        const char *fg = c->is_focused ? d->active_fg : d->fg;
        if (parse_color(bg, &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, bx, by, bw, rect_h, d->radius);
            cairo_fill(cr);
        }

        int tx = bx + d->padding;
        if (d->show != 2) {
            cairo_surface_t *icon = client_icon(d, c);
            if (icon) {
                int isz = d->icon_size;
                cairo_save(cr);
                cairo_set_source_surface(cr,
                        icon, tx, by + (rect_h - isz) / 2.0);
                cairo_paint(cr);
                cairo_restore(cr);
                if (d->show == 0) tx += isz + 6;
            }
        }
        if (d->show != 1) {
            draw_text(cr, layout, client_title(c), tx, by, bw - (tx - bx) -
                      d->padding, rect_h, fg, false);
        }
        bx += bw + d->spacing;
    }
}

static bool tb_click(Widget *w, uint32_t button, int x, int y) {
    (void)y;
    if (button != BTN_LEFT) return false;
    TaskbarData *d = w->data;
    Bar *bar = w->bar;
    const BarState *st = bar_state(bar);
    int bx = 0;
    for (int i = 0; i < st->client_count; i++) {
        const IpcClient *c = &st->clients[i];
        if (!visible_here(d, bar, c)) continue;
        int bw = button_width(d, w, c);
        if (x >= bx && x < bx + bw) {
            char cmd[80];
            /* If the client lives on another monitor, focus that output
             * first so the compositor focuses the right screen. Failure is
             * ignored: focusid below still tries. */
            if (c->monitor[0] && strcmp(c->monitor, st->monitor_name) != 0) {
                snprintf(cmd, sizeof(cmd), "focusmon,%s", c->monitor);
                ipc_dispatch(bar_ipc(bar), cmd);
            }
            /* mango's focusid takes the target client through the dispatch
             * "client,<id>" suffix: "focusid client,<id>". */
            snprintf(cmd, sizeof(cmd), "focusid client,%d", c->id);
            ipc_dispatch(bar_ipc(bar), cmd);
            bar_redraw(bar);
            return true;
        }
        bx += bw + d->spacing;
    }
    return false;
}

static void tb_destroy(Widget *w) { free(w->data); }

Widget *taskbar_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    TaskbarData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "taskbar");
    w->bar = bar;
    w->data = d;

    const char *show = widget_opt_str(cfg, "taskbar", "show", "both");
    if (!strcmp(show, "icon") || !strcmp(show, "icons")) d->show = 1;
    else if (!strcmp(show, "text")) d->show = 2;
    else d->show = 0;
    const char *clients = widget_opt_str(cfg, "taskbar", "clients", "monitor");
    d->all_monitors = str_ieq(clients, "all") ? 1 : 0;
    d->max_width = widget_opt_int(cfg, "taskbar", "max_width", 220);
    d->padding = widget_opt_int(cfg, "taskbar", "padding", 6);
    d->spacing = widget_opt_int(cfg, "taskbar", "spacing", 4);
    d->radius = widget_opt_int(cfg, "taskbar", "radius", 4);
    d->icon_size = widget_opt_int(cfg, "taskbar", "icon_size", 16);
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "taskbar", "bg", "#3a3a3aff"));
    snprintf(d->active_bg, sizeof(d->active_bg), "%s",
             widget_opt_str(cfg, "taskbar", "active_bg", "#4a4a4aff"));
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "taskbar", "fg", "#ffffff"));
    snprintf(d->active_fg, sizeof(d->active_fg), "%s",
             widget_opt_str(cfg, "taskbar", "active_fg", "#ffffff"));

    static const struct WidgetOps ops = {
        .measure = tb_measure,
        .draw = tb_draw,
        .click = tb_click,
        .destroy = tb_destroy,
    };
    w->ops = &ops;
    return w;
}
