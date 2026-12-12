/* date.c — date label. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "render.h"
#include "widget_int.h"

typedef struct {
    char format[32];
    int padding;
    char fg[32];
} DateData;

static void date_text(DateData *d, char *buf, size_t len) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, len, d->format, &tm);
}

static void next_day(Widget *w) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    tm.tm_hour = 0; tm.tm_min = 0; tm.tm_sec = 0;
    tm.tm_mday++;
    time_t n = mktime(&tm);
    w->next_tick = (long long)n * 1000 + 50;
}

static int dt_measure(Widget *w, int h) {
    (void)h;
    DateData *d = w->data;
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    char buf[64];
    date_text(d, buf, sizeof(buf));
    pango_layout_set_text(layout, buf, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    return pw + d->padding * 2;
}

static void dt_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    DateData *d = w->data;
    char buf[64];
    date_text(d, buf, sizeof(buf));
    draw_text(cr, bar_layout(w->bar), buf, x, y, w->width, h, d->fg, true);
}

static void dt_tick(Widget *w, long long now_ms) {
    (void)now_ms;
    next_day(w);
    bar_redraw(w->bar);
}

static void dt_destroy(Widget *w) { free(w->data); }

Widget *date_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    DateData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "date");
    w->bar = bar;
    w->data = d;
    snprintf(d->format, sizeof(d->format), "%s",
             widget_opt_str(cfg, "date", "format", "%a %d %b"));
    d->padding = widget_opt_int(cfg, "date", "padding", 10);
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "date", "fg", "#d4d4d4"));
    next_day(w);
    static const struct WidgetOps ops = {
        .measure = dt_measure,
        .draw = dt_draw,
        .tick = dt_tick,
        .destroy = dt_destroy,
    };
    w->ops = &ops;
    return w;
}
