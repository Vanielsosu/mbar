/* keyboard.c — keyboard layout indicator via the compositor IPC. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/statebus.h"
#include "icon.h"
#include "render.h"
#include "widget_int.h"

/* Default icon file name (icons-path / bundled icons) and the Nerd Font
 * keyboard glyph (nf-fa-keyboard-o, U+F11C) used when no icon file exists. */
#define KEYBOARD_DEFAULT_ICON "keyboard"
#define KEYBOARD_DEFAULT_GLYPH "\xEF\x84\x9C"

typedef struct {
    Ipc *ipc;
    char layout[64];      /* raw layout string from the compositor */
    char display[128];    /* formatted text actually shown (no icon) */
    bool have_layout;     /* at least one successful query */
    bool full_format;
    char icon[64];
    char glyph[64];
    char unknown[32];
    char fg[32];
    char bg[32];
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
    char *resp = NULL;
    if (!ipc_query(d->ipc, "get keyboardlayout", &resp) || !resp) {
        free(resp);
        return; /* keep the previous layout */
    }
    char layout[64];
    bool ok = ipc_parse_keyboardlayout(resp, layout, sizeof(layout));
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
    char text[160];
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
            PangoLayout *layout = bar_layout(w->bar);
            pango_layout_set_font_description(layout, bar_font(w->bar));
            draw_text(cr, layout, d->display, ix + isz + d->spacing, y,
                      w->width - d->padding * 2 - isz - d->spacing, h, d->fg,
                      false);
        }
        return;
    }

    char text[160];
    kb_text(d, text, sizeof(text));
    draw_text(cr, bar_layout(w->bar), text, x, y, w->width, h, d->fg, true);
}

static bool kb_click(Widget *w, uint32_t button, int x, int y) {
    (void)w; (void)button; (void)x; (void)y;
    /* No IPC command to switch layouts: left click does nothing. */
    return false;
}

static void kb_init(Widget *w) {
    KeyboardData *d = w->data;
    kb_refresh_display(d);
    w->next_tick = render_now_ms() + d->interval_ms;
    kb_update(w);
}

static void kb_destroy(Widget *w) {
    KeyboardData *d = w->data;
    if (d) {
        ipc_free(d->ipc);
        free(d);
    }
    w->data = NULL;
}

Widget *keyboard_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    KeyboardData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "keyboard");
    w->bar = bar;
    w->data = d;
    d->ipc = ipc_new();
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
    d->show_icon = widget_opt_bool(cfg, "keyboard", "show_icon", false);
    d->show_text = widget_opt_bool(cfg, "keyboard", "show_text", true);
    d->interval_ms = widget_opt_int(cfg, "keyboard", "interval_ms", 500);
    if (d->interval_ms < 100) d->interval_ms = 100;
    static const struct WidgetOps ops = {
        .init = kb_init,
        .measure = kb_measure,
        .draw = kb_draw,
        .click = kb_click,
        .tick = kb_tick,
        .destroy = kb_destroy,
        .topics = STATEBUS_TOPIC_KEYBOARD,
    };
    w->ops = &ops;
    return w;
}
