/* keyboard.c — keyboard layout indicator via the compositor IPC. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wayland-client-protocol.h>

#include "core/statebus.h"
#include "icon.h"
#include "keyboard.h"
#include "render.h"
#include "wayland.h"
#include "widget_int.h"

/* Default icon file name (icons-path / bundled icons) and the Nerd Font
 * keyboard glyph (nf-fa-keyboard-o, U+F11C) used when no icon file exists. */
#define KEYBOARD_DEFAULT_ICON "keyboard"
#define KEYBOARD_DEFAULT_GLYPH "\xEF\x84\x9C"

#define KB_DD_CARD_PAD_Y  6
#define KB_DD_AFTER_TITLE 6
#define KB_DD_MIN_W       200
#define KB_DD_MAX_W       360

typedef struct {
    char layout[64];      /* raw layout string from the compositor */
    char display[128];    /* formatted text actually shown (no icon) */
    bool have_layout;     /* at least one successful query */
    bool full_format;
    char icon[64];
    char glyph[64];
    char unknown[32];
    char fg[32];
    char bg[32];
    char layouts_opt[512];
    char mango_config[512];
    KeyboardLayoutEntry layouts[KEYBOARD_MAX_LAYOUTS];
    int nlayouts;
    int hover_idx;
    int padding;
    int spacing;
    int radius;
    int icon_size;
    int interval_ms;
    bool show_icon;
    bool show_text;
} KeyboardData;

/* True once main() has an open "watch keyboardlayout" stream: the widget then
 * receives push updates via keyboard_widget_apply_layout() instead of polling. */
static bool g_watch_active;

void keyboard_watch_set_active(bool active) { g_watch_active = active; }
bool keyboard_watch_is_active(void) { return g_watch_active; }

/* "short" format: "English (US)" -> "US"; "Russian" -> "Ru". */
static void kb_format_short(const char *layout, char *out, size_t len) {
    out[0] = '\0';
    const char *open = strchr(layout, '(');
    if (open) {
        const char *close = strchr(open, ')');
        if (close && close > open + 1) {
            size_t n = (size_t)(close - open - 1);
            if (n >= len) n = len - 1;
            memcpy(out, open + 1, n);
            out[n] = '\0';
            return;
        }
    }
    /* First word, at most two letters, first letter upper-case. */
    const char *p = layout;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = 0;
    while (*p && *p != ' ' && *p != '\t' && n < 2) out[n++] = *p++;
    out[n] = '\0';
    if (n > 0 && out[0] >= 'a' && out[0] <= 'z')
        out[0] = (char)(out[0] - 'a' + 'A');
}

static void kb_refresh_display(KeyboardData *d) {
    if (!d->have_layout || d->layout[0] == '\0') {
        snprintf(d->display, sizeof(d->display), "%s", d->unknown);
        return;
    }
    if (d->full_format) {
        snprintf(d->display, sizeof(d->display), "%s", d->layout);
    } else {
        char short_tag[64];
        kb_format_short(d->layout, short_tag, sizeof(short_tag));
        if (short_tag[0] == '\0')
            snprintf(d->display, sizeof(d->display), "%s", d->unknown);
        else
            snprintf(d->display, sizeof(d->display), "%s", short_tag);
    }
}

static void kb_update(Widget *w) {
    KeyboardData *d = w->data;
    CompositorBackend *backend = bar_backend(w->bar);
    char *resp = NULL;
    if (!backend_query(backend, "get keyboardlayout", &resp) || !resp) {
        free(resp);
        return; /* keep the previous layout */
    }
    char layout[64];
    bool ok = backend_parse_keyboardlayout(backend, resp, layout, sizeof(layout));
    free(resp);
    if (!ok) return; /* keep the previous layout */
    bool changed = !d->have_layout || strcmp(d->layout, layout) != 0;
    snprintf(d->layout, sizeof(d->layout), "%s", layout);
    d->have_layout = true;
    kb_refresh_display(d);
    if (changed) bar_redraw(w->bar);
}

/* Push path for the "watch keyboardlayout" stream (main.c). Only touches
 * keyboard widgets: any other widget name is ignored. */
bool keyboard_widget_apply_layout(Widget *w, const char *layout) {
    if (!w || strcmp(w->name, "keyboard") != 0) return false;
    KeyboardData *d = w->data;
    if (!d || !layout || layout[0] == '\0') return false;
    bool changed = !d->have_layout || strcmp(d->layout, layout) != 0;
    snprintf(d->layout, sizeof(d->layout), "%s", layout);
    d->have_layout = true;
    kb_refresh_display(d);
    if (changed) bar_redraw(w->bar);
    return true;
}

static void kb_tick(Widget *w, long long now_ms) {
    KeyboardData *d = w->data;
    w->next_tick = now_ms + d->interval_ms;
    /* With the watch stream open the layout arrives by push; polling is only
     * the fallback for when the stream is unavailable. */
    if (g_watch_active) return;
    kb_update(w);
}

static bool kb_has_img(const KeyboardData *d) {
    if (!d->show_icon) return false;
    int isz = d->icon_size > 0 ? d->icon_size : 16;
    return icon_named(d->icon, isz) != NULL;
}

/* Text-only fallback path (glyph icon / no icon file available). */
static void kb_text(KeyboardData *d, char *buf, size_t len) {
    if (d->show_icon && d->show_text)
        snprintf(buf, len, "%s %s", d->glyph, d->display);
    else if (d->show_icon)
        snprintf(buf, len, "%s", d->glyph);
    else
        snprintf(buf, len, "%s", d->display);
}

static void kb_measure_text(Widget *w, const char *text, int *tw) {
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, text, -1);
    pango_layout_get_pixel_size(layout, tw, NULL);
}

static int kb_measure(Widget *w, int h) {
    (void)h;
    KeyboardData *d = w->data;
    if (w->upright)
        return bar_upright_row_height(bar_bcfg(w->bar));
    if (kb_has_img(d)) {
        int isz = d->icon_size > 0 ? d->icon_size : 16;
        int total = isz;
        if (d->show_text && d->display[0]) {
            int tw = 0;
            kb_measure_text(w, d->display, &tw);
            total += d->spacing + tw;
        }
        return total + d->padding * 2;
    }
    char text[256];
    kb_text(d, text, sizeof(text));
    int tw = 0;
    kb_measure_text(w, text, &tw);
    return tw + d->padding * 2;
}

static void kb_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    KeyboardData *d = w->data;

    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, h,
                   d->radius);

    if (kb_has_img(d)) {
        int isz = d->icon_size > 0 ? d->icon_size : 16;
        int ix = x + d->padding;
        int iy = y + (h - isz) / 2;
        icon_draw(cr, d->icon, isz, ix, iy, d->fg);
        if (d->show_text && d->display[0]) {
            int max_tw = w->width - d->padding * 2 - isz - d->spacing;
            if (max_tw > 0) {
                PangoLayout *layout = bar_layout(w->bar);
                pango_layout_set_font_description(layout, bar_font(w->bar));
                draw_text(cr, layout, d->display, ix + isz + d->spacing, y,
                          max_tw, h, d->fg, false);
            }
        }
        return;
    }

    char text[256];
    kb_text(d, text, sizeof(text));
    draw_text(cr, bar_layout(w->bar), text, x, y, w->width, h, d->fg, true);
}

static bool kb_load_mango_file(const char *path, KeyboardLayoutEntry *out,
                               int max_out, int *count_out) {
    int n = kb_parse_mango_file(path, out, max_out);
    if (n <= 0) return false;
    *count_out = n;
    return true;
}

static void kb_load_layouts(KeyboardData *d) {
    d->nlayouts = 0;
    /* 1. Explicit [widget.keyboard] layouts override. */
    if (d->layouts_opt[0]) {
        d->nlayouts = kb_parse_layout_list(d->layouts_opt, NULL, d->layouts,
                                           KEYBOARD_MAX_LAYOUTS);
        return;
    }
    /* 2. Configured MangoWM config path override, else default XDG path. */
    if (d->mango_config[0]) {
        char path[512];
        kb_expand_home_path(d->mango_config, path, sizeof(path));
        kb_load_mango_file(path, d->layouts, KEYBOARD_MAX_LAYOUTS, &d->nlayouts);
        return;
    }
    char path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) {
        snprintf(path, sizeof(path), "%s/mango/config.conf", xdg);
        if (kb_load_mango_file(path, d->layouts, KEYBOARD_MAX_LAYOUTS, &d->nlayouts))
            return;
    }
    if (home && home[0]) {
        snprintf(path, sizeof(path), "%s/.config/mango/config.conf", home);
        kb_load_mango_file(path, d->layouts, KEYBOARD_MAX_LAYOUTS, &d->nlayouts);
    }
}

static void kb_switch_next(Widget *w, int step) {
    KeyboardData *d = w->data;
    CompositorBackend *backend = bar_backend(w->bar);
    if (!backend) return;
    if (step < 0 && d->nlayouts == 0) kb_load_layouts(d);
    char cmd[64];
    kb_format_cycle_cmd(d->layout, d->layouts, d->nlayouts, step,
                        cmd, sizeof(cmd));
    backend_dispatch(backend, cmd);
    kb_update(w);
}

static bool kb_click(Widget *w, uint32_t button, int x, int y) {
    (void)x; (void)y;
    KeyboardData *d = w->data;
    if (button == BTN_LEFT) {
        kb_switch_next(w, 1);
        return true;
    }
    if (button == BTN_MIDDLE || button == BTN_RIGHT) {
        kb_load_layouts(d);
        d->hover_idx = -1;
        bar_dropdown_toggle(w->bar, w);
        return true;
    }
    return false;
}

static void kb_scroll(Widget *w, int axis, int delta) {
    if (axis != 0 || delta == 0) return;
    kb_switch_next(w, delta > 0 ? 1 : -1);
}

static int kb_dd_measure_text(Widget *w, const char *text) {
    PangoLayout *layout = bar_dd_layout(w->bar);
    if (!layout) layout = bar_layout(w->bar);
    if (!layout || !text) return 0;
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, text, -1);
    int tw = 0;
    pango_layout_get_pixel_size(layout, &tw, NULL);
    return tw;
}

typedef struct {
    int card_x, card_y, card_w, card_h;
    int title_y;
    int sep_y;
    int rows_y;
} KbDdGeom;

static void kb_dd_geom(const KeyboardData *d, int width, KbDdGeom *g) {
    g->card_x = DD_PAD;
    g->card_y = DD_PAD;
    g->card_w = (width > 0 ? width : KB_DD_MIN_W) - DD_PAD * 2;
    g->title_y = g->card_y + KB_DD_CARD_PAD_Y;
    g->sep_y = g->title_y + DD_CARD_HEADER_H + 2;
    g->rows_y = g->title_y + DD_CARD_HEADER_H + KB_DD_AFTER_TITLE;
    int content_h = (d->nlayouts > 0)
                        ? d->nlayouts * DD_ROW_H
                        : DD_ROW_H + DD_SEP_H + DD_ROW_H;
    g->card_h = (g->rows_y - g->card_y) + content_h + KB_DD_CARD_PAD_Y;
}

static void kb_dd_size(Widget *w, int *width, int *height) {
    KeyboardData *d = w->data;
    int max_tw = kb_dd_measure_text(w, "Keyboard layout");
    if (d->nlayouts > 0) {
        for (int i = 0; i < d->nlayouts; i++) {
            int tw = kb_dd_measure_text(w, d->layouts[i].label) + 18;
            if (tw > max_tw) max_tw = tw;
        }
    } else {
        const char *cur = d->layout[0] ? d->layout : d->unknown;
        int tw = kb_dd_measure_text(w, cur);
        if (tw > max_tw) max_tw = tw;
        tw = kb_dd_measure_text(w, "Next layout");
        if (tw > max_tw) max_tw = tw;
    }

    int dw = max_tw + (DD_PAD + DD_CARD_PAD) * 2;
    if (dw < KB_DD_MIN_W) dw = KB_DD_MIN_W;
    if (dw > KB_DD_MAX_W) dw = KB_DD_MAX_W;
    KbDdGeom g;
    kb_dd_geom(d, dw, &g);
    *width = dw;
    *height = g.card_y + g.card_h + DD_PAD;
}

static int kb_dd_row_at(const KeyboardData *d, int dd_w, int x, int y) {
    if (!d || x < 0 || y < 0) return -1;
    KbDdGeom g;
    kb_dd_geom(d, dd_w, &g);
    if (dd_w > 0 && (x < g.card_x + 4 || x >= g.card_x + g.card_w - 4))
        return -1;
    if (y < g.rows_y) return -1;
    if (d->nlayouts > 0) {
        int idx = (y - g.rows_y) / DD_ROW_H;
        if (idx < 0 || idx >= d->nlayouts) return -1;
        return idx;
    }
    /* Fallback view: info row (non-clickable), separator, "Next layout" (idx 0). */
    int next_top = g.rows_y + DD_ROW_H + DD_SEP_H;
    if (y >= next_top && y < next_top + DD_ROW_H) return 0;
    return -1;
}

static void kb_dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    KeyboardData *d = w->data;
    PangoLayout *layout = bar_dd_layout(w->bar);
    dd_draw_popup_bg(cr, width, height, bar_dd_bg_opacity(w->bar, w));

    KbDdGeom g;
    kb_dd_geom(d, width, &g);
    if (g.card_w <= 0) return;

    dd_draw_card(cr, g.card_x, g.card_y, g.card_w, g.card_h);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    dd_draw_card_title(cr, layout, "Keyboard layout",
                       g.card_x + DD_CARD_PAD, g.title_y,
                       g.card_w - DD_CARD_PAD * 2);
    dd_draw_sep(cr, g.card_x + DD_CARD_PAD, g.sep_y,
                g.card_w - DD_CARD_PAD * 2);

    int y = g.rows_y;
    if (d->nlayouts > 0) {
        int active = kb_match_layout_index(d->layout, d->layouts, d->nlayouts);
        for (int i = 0; i < d->nlayouts; i++) {
            if (i == d->hover_idx && g.card_w > 8) {
                dd_draw_hover_rect(cr, g.card_x + 4, y + 1,
                                   g.card_w - 8, DD_ROW_H - 2, 6.0);
            }
            bool is_active = (i == active);
            if (is_active) {
                draw_text(cr, layout, "\xe2\x97\x8f",
                          g.card_x + DD_CARD_PAD, y, 16, DD_ROW_H,
                          "@accent", false);
            }
            draw_text(cr, layout, d->layouts[i].label,
                      g.card_x + DD_CARD_PAD + 16, y,
                      g.card_w - DD_CARD_PAD * 2 - 16, DD_ROW_H,
                      is_active ? "@accent" : "@dd_text", false);
            y += DD_ROW_H;
        }
        return;
    }

    const char *cur = d->layout[0] ? d->layout : d->unknown;
    draw_text(cr, layout, cur, g.card_x + DD_CARD_PAD, y,
              g.card_w - DD_CARD_PAD * 2, DD_ROW_H, "@dd_text_dim", false);
    y += DD_ROW_H;
    dd_draw_sep(cr, g.card_x + DD_CARD_PAD, y + DD_SEP_H / 2,
                g.card_w - DD_CARD_PAD * 2);
    y += DD_SEP_H;
    if (d->hover_idx == 0 && g.card_w > 8) {
        dd_draw_hover_rect(cr, g.card_x + 4, y + 1,
                           g.card_w - 8, DD_ROW_H - 2, 6.0);
    }
    draw_text(cr, layout, "Next layout", g.card_x + DD_CARD_PAD, y,
              g.card_w - DD_CARD_PAD * 2, DD_ROW_H, "@dd_text", false);
}

static void kb_dd_activate(Widget *w, int idx) {
    KeyboardData *d = w->data;
    CompositorBackend *backend = bar_backend(w->bar);
    char cmd[64];
    kb_format_switch_cmd(d->nlayouts > 0 ? idx : -1, cmd, sizeof(cmd));
    backend_dispatch(backend, cmd);
    kb_update(w);
    bar_dropdown_close(w->bar);
}

static bool kb_dd_click(Widget *w, uint32_t button, int x, int y) {
    (void)button;
    KeyboardData *d = w->data;
    int idx = kb_dd_row_at(d, bar_dropdown_width(w->bar), x, y);
    if (idx < 0) return false;
    kb_dd_activate(w, idx);
    return true;
}

static bool kb_dd_key(Widget *w, uint32_t key, uint32_t state,
                      const char *utf8, uint32_t sym, uint32_t mods) {
    (void)utf8; (void)sym;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return false;
    if (key == KEY_ESC) return false;
    if (mods & (WL_MOD_CTRL | WL_MOD_ALT | WL_MOD_SUPER)) return false;
    KeyboardData *d = w->data;
    if (!d) return false;
    int count = d->nlayouts > 0 ? d->nlayouts : 1;

    int step = 0;
    if (key == KEY_DOWN || key == KEY_J) {
        step = 1;
    } else if (key == KEY_UP || key == KEY_K) {
        step = -1;
    } else if (key == KEY_TAB) {
        step = (mods & WL_MOD_SHIFT) ? -1 : 1;
    }

    if (step != 0) {
        if (d->hover_idx < 0 || d->hover_idx >= count)
            d->hover_idx = (step > 0) ? 0 : (count - 1);
        else
            d->hover_idx = (d->hover_idx + step + count) % count;
        return true;
    }

    if (key == KEY_ENTER || key == KEY_KPENTER || key == KEY_SPACE) {
        if (d->hover_idx >= 0 && d->hover_idx < count) {
            kb_dd_activate(w, d->hover_idx);
            return true;
        }
        return false;
    }

    return false;
}

static bool kb_tooltip(Widget *w, int x, int y, char *buf, size_t cap,
                       bool *is_markup) {
    (void)x; (void)y;
    if (!buf || cap == 0) return false;
    if (is_markup) *is_markup = false;
    KeyboardData *d = w ? w->data : NULL;
    if (!d) return false;
    const char *name = (d->have_layout && d->layout[0]) ? d->layout : d->unknown;
    if (!name || !name[0]) return false;
    snprintf(buf, cap, "Keyboard: %s", name);
    return buf[0] != '\0';
}

static int kb_dd_hover_id(Widget *w, int x, int y) {
    KeyboardData *d = w->data;
    int dd_w = bar_dropdown_width(w->bar);
    int dd_h = bar_dropdown_height(w->bar);
    if (x < 0 || y < 0 || (dd_w > 0 && x >= dd_w) || (dd_h > 0 && y >= dd_h))
        return -1;
    return kb_dd_row_at(d, dd_w, x, y);
}

static void kb_dd_motion(Widget *w, int x, int y) {
    KeyboardData *d = w->data;
    d->hover_idx = kb_dd_hover_id(w, x, y);
}

static void kb_dd_close(Widget *w) {
    KeyboardData *d = w->data;
    if (d) d->hover_idx = -1;
}

static void kb_init(Widget *w) {
    KeyboardData *d = w->data;
    kb_load_layouts(d);
    kb_refresh_display(d);
    w->next_tick = render_now_ms() + d->interval_ms;
    kb_update(w);
}

static void kb_destroy(Widget *w) {
    KeyboardData *d = w->data;
    if (d) free(d);
    w->data = NULL;
}

Widget *keyboard_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    KeyboardData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "keyboard");
    w->bar = bar;
    w->data = d;
    const char *fmt = widget_opt_str(cfg, "keyboard", "format", "short");
    d->full_format = fmt && strcmp(fmt, "full") == 0;
    d->padding = widget_opt_int(cfg, "keyboard", "padding", 6);
    d->spacing = widget_opt_int(cfg, "keyboard", "spacing", 4);
    d->radius = widget_opt_int(cfg, "keyboard", "radius", 4);
    d->icon_size = widget_opt_int(cfg, "keyboard", "icon_size", 16);
    if (d->icon_size < 8) d->icon_size = 8;
    if (d->icon_size > 64) d->icon_size = 64;
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "keyboard", "fg", "#ffffff"));
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "keyboard", "bg", ""));
    snprintf(d->icon, sizeof(d->icon), "%s",
             widget_opt_str(cfg, "keyboard", "icon", KEYBOARD_DEFAULT_ICON));
    snprintf(d->glyph, sizeof(d->glyph), "%s",
             widget_opt_str(cfg, "keyboard", "glyph", KEYBOARD_DEFAULT_GLYPH));
    snprintf(d->unknown, sizeof(d->unknown), "%s",
             widget_opt_str(cfg, "keyboard", "unknown", "--"));
    snprintf(d->layouts_opt, sizeof(d->layouts_opt), "%s",
             widget_opt_str(cfg, "keyboard", "layouts", ""));
    snprintf(d->mango_config, sizeof(d->mango_config), "%s",
             widget_opt_str(cfg, "keyboard", "mango_config", ""));
    d->hover_idx = -1;
    d->show_icon = widget_opt_bool(cfg, "keyboard", "show_icon", false);
    d->show_text = widget_opt_bool(cfg, "keyboard", "show_text", true);
    d->interval_ms = widget_opt_int(cfg, "keyboard", "interval_ms", 500);
    if (d->interval_ms < 100) d->interval_ms = 100;
    static const struct WidgetOps ops = {
        .init = kb_init,
        .measure = kb_measure,
        .draw = kb_draw,
        .click = kb_click,
        .scroll = kb_scroll,
        .tick = kb_tick,
        .dropdown_size = kb_dd_size,
        .dropdown_draw = kb_dd_draw,
        .dropdown_click = kb_dd_click,
        .dropdown_motion = kb_dd_motion,
        .dropdown_key = kb_dd_key,
        .dropdown_hover_id = kb_dd_hover_id,
        .dropdown_close = kb_dd_close,
        .tooltip = kb_tooltip,
        .destroy = kb_destroy,
        .topics = STATEBUS_TOPIC_KEYBOARD,
    };
    w->ops = &ops;
    return w;
}
