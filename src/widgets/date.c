/* date.c — date label with a drop-down calendar. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "render.h"
#include "widget_int.h"

#define CAL_W 300
#define CAL_H 262

typedef struct {
    char format[32];
    int padding;
    char fg[32];
    int view_y, view_m;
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

static bool dt_click(Widget *w, uint32_t button, int x, int y) {
    (void)button; (void)x; (void)y;
    bar_dropdown_toggle(w->bar, w);
    return true;
}

static void dt_tick(Widget *w, long long now_ms) {
    (void)now_ms;
    next_day(w);
    bar_redraw(w->bar);
}

static void dt_size(Widget *w, int *width, int *height) {
    (void)w;
    *width = CAL_W;
    *height = CAL_H;
}

static void cal_prev(DateData *d) {
    if (--d->view_m < 0) { d->view_m = 11; d->view_y--; }
}

static void cal_next(DateData *d) {
    if (++d->view_m > 11) { d->view_m = 0; d->view_y++; }
}

static void dt_dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    DateData *d = w->data;
    Bar *bar = w->bar;
    const Config *cfg = bar_config(bar);
    PangoLayout *layout = bar_dd_layout(bar);
    double r, g, b, a;

    if (parse_color("#201b14f2", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 10);
        cairo_fill(cr);
    }

    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);

    /* header: < Month YYYY > */
    char hdr[64];
    struct tm vm = {0};
    vm.tm_year = d->view_y;
    vm.tm_mon = d->view_m;
    vm.tm_mday = 1;
    strftime(hdr, sizeof(hdr), "%B %Y", &vm);
    if (parse_color("#83e0f2", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
    }
    draw_text(cr, layout, "<", 8, 4, 24, 30, "#83e0f2", true);
    draw_text(cr, layout, ">", width - 32, 4, 24, 30, "#83e0f2", true);
    draw_text(cr, layout, hdr, 30, 4, width - 60, 30, "#d4d4d4", true);

    int fd = 0; /* sunday first, same as clock default */
    int year = d->view_y + 1900;
    int month = d->view_m;
    static const int mdays[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    int dim = mdays[month];
    if (month == 1 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
        dim = 29;
    struct tm first = {0};
    first.tm_year = year - 1900;
    first.tm_mon = month;
    first.tm_mday = 1;
    mktime(&first);
    int wday = first.tm_wday; /* 0 sunday */
    int lead = (wday - fd + 7) % 7;

    const char *names[] = {"Su","Mo","Tu","We","Th","Fr","Sa"};
    int cell_w = (width - 20) / 7;
    int cell_h = 28;
    int gx = 10, gy = 38;
    for (int i = 0; i < 7; i++)
        draw_text(cr, layout, names[(fd + i) % 7], gx + i * cell_w, gy,
                  cell_w, 22, "#83e0f2", true);

    int today = (tm.tm_year == d->view_y && tm.tm_mon == d->view_m) ? tm.tm_mday : -1;
    for (int day = 1; day <= dim; day++) {
        int idx = lead + day - 1;
        int row = idx / 7, col = idx % 7;
        int dx = gx + col * cell_w;
        int dy = gy + 24 + row * cell_h;
        if (day == today) {
            if (parse_color("#83e0f2", &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                draw_rounded_rect(cr, dx + 2, dy, cell_w - 4, cell_h - 4, 6);
                cairo_fill(cr);
            }
            draw_text(cr, layout, "", dx, dy, cell_w, cell_h, "#201b14", true);
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", day);
        draw_text(cr, layout, buf, dx, dy, cell_w, cell_h - 4,
                  day == today ? "#201b14" : "#d4d4d4", true);
    }

    char nowbuf[32];
    strftime(nowbuf, sizeof(nowbuf), "%H:%M:%S", &tm);
    draw_text(cr, layout, nowbuf, 10, height - 30, width - 20, 26, "#a0a0a0", true);
    (void)cfg;
}

static bool dt_dd_click(Widget *w, uint32_t button, int x, int y) {
    DateData *d = w->data;
    if (button != BTN_LEFT) return false;
    if (y < 34) {
        if (x < 30) cal_prev(d);
        else if (x > CAL_W - 34) cal_next(d);
        else return false;
        bar_redraw(w->bar);
        return true;
    }
    return true;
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

    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    d->view_y = tm.tm_year;
    d->view_m = tm.tm_mon;

    next_day(w);
    static const struct WidgetOps ops = {
        .measure = dt_measure,
        .draw = dt_draw,
        .click = dt_click,
        .tick = dt_tick,
        .dropdown_size = dt_size,
        .dropdown_draw = dt_dd_draw,
        .dropdown_click = dt_dd_click,
        .destroy = dt_destroy,
    };
    w->ops = &ops;
    return w;
}