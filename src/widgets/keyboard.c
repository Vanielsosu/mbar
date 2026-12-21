/* keyboard.c — keyboard layout indicator via the compositor IPC. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/statebus.h"
#include "icon.h"
#include "keyboard.h"
#include "render.h"
#include "widget_int.h"

/* Default icon file name (icons-path / bundled icons) and the Nerd Font
 * keyboard glyph (nf-fa-keyboard-o, U+F11C) used when no icon file exists. */
#define KEYBOARD_DEFAULT_ICON "keyboard"
#define KEYBOARD_DEFAULT_GLYPH "\xEF\x84\x9C"

#define KB_DD_PAD_Y 8
#define KB_DD_HEADER_H 30
#define KB_DD_ROW_H 30
#define KB_DD_SEP_H 9
#define KB_DD_MIN_W 180
#define KB_DD_MAX_W 340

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
    double r, g, b, a;

    if (parse_color(d->bg, &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, w->width, h, d->radius);
        cairo_fill(cr);
    }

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

static void kb_expand_home(const char *in, char *out, size_t len) {
    if (!out || len == 0) return;
    out[0] = '\0';
    if (!in || !in[0]) return;
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            snprintf(out, len, "%s%s", home, in + 1);
            return;
        }
    }
    snprintf(out, len, "%s", in);
}

static bool kb_load_mango_file(const char *path, KeyboardLayoutEntry *out,
                               int max_out, int *count_out) {
    if (!path || !path[0]) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 1024 * 1024) { fclose(f); return false; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return false; }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nread] = '\0';
    int n = kb_parse_mango_config(buf, out, max_out);
    free(buf);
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
        kb_expand_home(d->mango_config, path, sizeof(path));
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
    if (d->nlayouts == 0) kb_load_layouts(d);
    char cmd[64];
    if (d->nlayouts >= 2 && step != 0) {
        int cur = kb_match_layout_index(d->layout, d->layouts, d->nlayouts);
        if (cur >= 0) {
            int next = (cur + (step > 0 ? 1 : -1) + d->nlayouts) % d->nlayouts;
            snprintf(cmd, sizeof(cmd), "switch_keyboard_layout,%d", next);
            backend_dispatch(backend, cmd);
            kb_update(w);
            return;
        }
    }
    backend_dispatch(backend, "switch_keyboard_layout");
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

static void kb_dd_size(Widget *w, int *width, int *height) {
    KeyboardData *d = w->data;
    int max_tw = kb_dd_measure_text(w, "Keyboard layout");
    int h = KB_DD_PAD_Y + KB_DD_HEADER_H;
    if (d->nlayouts > 0) {
        for (int i = 0; i < d->nlayouts; i++) {
            int tw = kb_dd_measure_text(w, d->layouts[i].label) + 18;
            if (tw > max_tw) max_tw = tw;
        }
        h += d->nlayouts * KB_DD_ROW_H;
    } else {
        const char *cur = d->layout[0] ? d->layout : d->unknown;
        int tw = kb_dd_measure_text(w, cur);
        if (tw > max_tw) max_tw = tw;
        tw = kb_dd_measure_text(w, "Next layout");
        if (tw > max_tw) max_tw = tw;
        h += KB_DD_ROW_H + KB_DD_SEP_H + KB_DD_ROW_H;
    }
    h += KB_DD_PAD_Y;

    int dw = max_tw + 32;
    if (dw < KB_DD_MIN_W) dw = KB_DD_MIN_W;
    if (dw > KB_DD_MAX_W) dw = KB_DD_MAX_W;
    *width = dw;
    *height = h;
}

static int kb_dd_row_at(const KeyboardData *d, int y) {
    int top = KB_DD_PAD_Y + KB_DD_HEADER_H;
    if (y < top) return -1;
    if (d->nlayouts > 0) {
        int idx = (y - top) / KB_DD_ROW_H;
        if (idx < 0 || idx >= d->nlayouts) return -1;
        return idx;
    }
    /* Fallback view: info row (non-clickable), separator, "Next layout" (idx 0). */
    int next_top = top + KB_DD_ROW_H + KB_DD_SEP_H;
    if (y >= next_top && y < next_top + KB_DD_ROW_H) return 0;
    return -1;
}

static void kb_dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    KeyboardData *d = w->data;
    PangoLayout *layout = bar_dd_layout(w->bar);
    double r, g, b, a;

    if (parse_color("#201b14f2", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 10);
        cairo_fill(cr);
    }
    if (parse_color("#ffffff18", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        cairo_set_line_width(cr, 1.0);
        draw_rounded_rect(cr, 0.5, 0.5, width - 1.0, height - 1.0, 10);
        cairo_stroke(cr);
    }

    pango_layout_set_font_description(layout, bar_font(w->bar));
    draw_text(cr, layout, "Keyboard layout", 12, KB_DD_PAD_Y, width - 24,
              KB_DD_HEADER_H - 4, "#a0a0a0", false);

    int y = KB_DD_PAD_Y + KB_DD_HEADER_H;
    if (d->nlayouts > 0) {
        int active = kb_match_layout_index(d->layout, d->layouts, d->nlayouts);
        for (int i = 0; i < d->nlayouts; i++) {
            if (i == d->hover_idx && width > 12 &&
                parse_color("#ffffff1a", &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                draw_rounded_rect(cr, 6, y + 1, width - 12, KB_DD_ROW_H - 2, 6);
                cairo_fill(cr);
            }
            bool is_active = (i == active);
            if (is_active)
                draw_text(cr, layout, "\xe2\x97\x8f", 12, y, 16, KB_DD_ROW_H,
                          "#83e0f2", false);
            draw_text(cr, layout, d->layouts[i].label, 28, y, width - 40,
                      KB_DD_ROW_H, is_active ? "#83e0f2" : "#d4d4d4", false);
            y += KB_DD_ROW_H;
        }
        return;
    }

    const char *cur = d->layout[0] ? d->layout : d->unknown;
    draw_text(cr, layout, cur, 12, y, width - 24, KB_DD_ROW_H, "#9a9a9a", false);
    y += KB_DD_ROW_H;
    if (parse_color("#333333ff", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        cairo_rectangle(cr, 12, y + KB_DD_SEP_H / 2, width - 24, 1);
        cairo_fill(cr);
    }
    y += KB_DD_SEP_H;
    if (d->hover_idx == 0 && width > 12 &&
        parse_color("#ffffff1a", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 6, y + 1, width - 12, KB_DD_ROW_H - 2, 6);
        cairo_fill(cr);
    }
    draw_text(cr, layout, "Next layout", 12, y, width - 24, KB_DD_ROW_H,
              "#d4d4d4", false);
}

static bool kb_dd_click(Widget *w, uint32_t button, int x, int y) {
    (void)button; (void)x;
    KeyboardData *d = w->data;
    int idx = kb_dd_row_at(d, y);
    if (idx < 0) return false;
    CompositorBackend *backend = bar_backend(w->bar);
    if (d->nlayouts > 0) {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "switch_keyboard_layout,%d", idx);
        backend_dispatch(backend, cmd);
    } else {
        backend_dispatch(backend, "switch_keyboard_layout");
    }
    kb_update(w);
    bar_dropdown_close(w->bar);
    return true;
}

static void kb_dd_motion(Widget *w, int x, int y) {
    KeyboardData *d = w->data;
    if (x < 0 || y < 0) {
        d->hover_idx = -1;
        return;
    }
    d->hover_idx = kb_dd_row_at(d, y);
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
        .dropdown_close = kb_dd_close,
        .destroy = kb_destroy,
        .topics = STATEBUS_TOPIC_KEYBOARD,
    };
    w->ops = &ops;
    return w;
}
