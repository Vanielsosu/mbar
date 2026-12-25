/* clock.c — clock with a drop-down calendar. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "render.h"
#include "widget_int.h"

#define CAL_W 300
#define CAL_H 262
#define CAL_H_NO_FOOTER 236

typedef enum ClockTickKind {
    CLOCK_TICK_DAILY = 0,
    CLOCK_TICK_MINUTE,
    CLOCK_TICK_SECOND,
} ClockTickKind;

typedef struct {
    char format[128];
    char alt_format[128];
    int padding;
    int radius;
    int first_day; /* 0 sunday, 1 monday */
    bool calendar;
    char fg[32];
    char bg[32];
    int view_y, view_m;
} ClockData;

static void format_time(const char *fmt, const struct tm *tm,
                        char *buf, size_t len) {
    if (len == 0) return;
    if (!fmt || !fmt[0] || strftime(buf, len, fmt, tm) == 0)
        buf[0] = '\0';
}

static void clock_text(ClockData *d, char *buf, size_t len) {
    /* Wall clock: render_now_ms() is CLOCK_MONOTONIC and is only used for
     * scheduling timers, never for displaying the time. */
    time_t t = (time_t)(render_wall_ms() / 1000);
    struct tm tm;
    localtime_r(&t, &tm);
    format_time(d->format, &tm, buf, len);
}

static ClockTickKind clock_format_tick_kind(const char *fmt) {
    ClockTickKind kind = CLOCK_TICK_DAILY;
    if (!fmt) return kind;

    for (const char *p = fmt; *p; p++) {
        if (*p != '%') continue;
        p++;
        if (!*p) break;
        if (*p == '%') continue; /* escaped literal '%' */

        /* Skip optional strftime flags, field width, and E/O modifiers. */
        while (*p == '-' || *p == '_' || *p == '0' || *p == '^' || *p == '#')
            p++;
        while (*p >= '0' && *p <= '9')
            p++;
        if (*p == 'E' || *p == 'O')
            p++;
        if (!*p) break;

        switch (*p) {
        case 'S':
        case 'T':
        case 'X':
        case 'r':
        case 'c':
        case 's':
            return CLOCK_TICK_SECOND;
        case 'M':
        case 'R':
        case 'H':
        case 'I':
        case 'k':
        case 'l':
        case 'p':
        case 'P':
        case 'z':
        case 'Z':
            kind = CLOCK_TICK_MINUTE;
            break;
        default:
            break;
        }
    }
    return kind;
}

static void schedule_next_tick(Widget *w, ClockData *d) {
    /* Align to wall-clock boundary (render_wall_ms()), then convert the
     * remaining delay into the monotonic clock domain used by bar_tick(). */
    long long wall = render_wall_ms();
    long long now = render_now_ms();
    long long until;
    ClockTickKind kind = clock_format_tick_kind(d->format);

    if (kind == CLOCK_TICK_SECOND) {
        until = 1000 - (wall % 1000) + 50;
    } else if (kind == CLOCK_TICK_MINUTE) {
        until = 60000 - (wall % 60000) + 50;
    } else {
        time_t t = (time_t)(wall / 1000);
        struct tm tm;
        localtime_r(&t, &tm);
        tm.tm_hour = 0; tm.tm_min = 0; tm.tm_sec = 0;
        tm.tm_mday++;
        tm.tm_isdst = -1;
        time_t next = mktime(&tm);
        long long next_ms = (long long)next * 1000;
        until = (next != (time_t)-1 && next_ms > wall)
                    ? (next_ms - wall) + 50
                    : 60000;
    }
    w->next_tick = now + until;
}

static int cl_measure(Widget *w, int h) {
    (void)h;
    ClockData *d = w->data;
    if (w->upright)
        return bar_upright_row_height(bar_bcfg(w->bar));
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    char buf[256];
    clock_text(d, buf, sizeof(buf));
    pango_layout_set_text(layout, buf, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    return pw + d->padding * 2;
}

static void cl_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    ClockData *d = w->data;
    PangoLayout *layout = bar_layout(w->bar);
    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, h,
                   d->radius);
    char buf[256];
    clock_text(d, buf, sizeof(buf));
    draw_text(cr, layout, buf, x, y, w->width, h, d->fg, true);
}

static bool cl_click(Widget *w, uint32_t button, int x, int y) {
    (void)x; (void)y;
    ClockData *d = w->data;
    if (button != BTN_LEFT || !d->calendar) return false;
    bar_dropdown_toggle(w->bar, w);
    return true;
}

static void cl_tick(Widget *w, long long now_ms) {
    (void)now_ms;
    schedule_next_tick(w, w->data);
    bar_redraw(w->bar);
}

static void cl_dd_size(Widget *w, int *width, int *height) {
    ClockData *d = w->data;
    if (!d->calendar) {
        *width = 0;
        *height = 0;
        return;
    }
    *width = CAL_W;
    *height = d->alt_format[0] ? CAL_H : CAL_H_NO_FOOTER;
}

static void cl_dd_close(Widget *w) {
    ClockData *d = w->data;
    d->view_y = 0;
    d->view_m = 0;
}

static void cal_prev(ClockData *d) {
    if (--d->view_m < 0) { d->view_m = 11; d->view_y--; }
}

static void cal_next(ClockData *d) {
    if (++d->view_m > 11) { d->view_m = 0; d->view_y++; }
}

static void cl_dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    ClockData *d = w->data;
    Bar *bar = w->bar;
    const Config *cfg = bar_config(bar);
    PangoLayout *layout = bar_dd_layout(bar);
    double r, g, b, a;

    if (parse_color_bg("#201b14f2", bar_dd_bg_opacity(bar, w),
                       &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 10);
        cairo_fill(cr);
    }

    time_t t = (time_t)(render_wall_ms() / 1000);
    struct tm tm;
    localtime_r(&t, &tm);
    if (d->view_y == 0 && d->view_m == 0) {
        d->view_y = tm.tm_year;
        d->view_m = tm.tm_mon;
    }

    /* header: < Month YYYY > */
    char hdr[64];
    struct tm vm = {0};
    vm.tm_year = d->view_y;
    vm.tm_mon = d->view_m;
    vm.tm_mday = 1;
    if (strftime(hdr, sizeof(hdr), "%B %Y", &vm) == 0) hdr[0] = '\0';
    if (parse_color("#83e0f2", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
    }
    draw_text(cr, layout, "<", 8, 4, 24, 30, "#83e0f2", true);
    draw_text(cr, layout, ">", width - 32, 4, 24, 30, "#83e0f2", true);
    draw_text(cr, layout, hdr, 30, 4, width - 60, 30, "#d4d4d4", true);

    int fd = d->first_day;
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
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", day);
        draw_text(cr, layout, buf, dx, dy, cell_w, cell_h - 4,
                  day == today ? "#201b14" : "#d4d4d4", true);
    }

    if (d->alt_format[0]) {
        char buf[256];
        format_time(d->alt_format, &tm, buf, sizeof(buf));
        draw_text(cr, layout, buf, 10, height - 30, width - 20, 26,
                  "#a0a0a0", true);
    }
    (void)cfg;
}

static bool cl_dd_click(Widget *w, uint32_t button, int x, int y) {
    ClockData *d = w->data;
    if (button != BTN_LEFT) return false;
    if (y < 34) {
        if (d->view_y == 0 && d->view_m == 0) {
            time_t t = (time_t)(render_wall_ms() / 1000);
            struct tm tm;
            localtime_r(&t, &tm);
            d->view_y = tm.tm_year;
            d->view_m = tm.tm_mon;
        }
        if (x < 30) cal_prev(d);
        else if (x > CAL_W - 34) cal_next(d);
        else return false;
        bar_redraw(w->bar);
        return true;
    }
    return true;
}

static void cl_destroy(Widget *w) { free(w->data); }

Widget *clock_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    ClockData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "clock");
    w->bar = bar;
    w->data = d;
    snprintf(d->format, sizeof(d->format), "%s",
             widget_opt_str(cfg, "clock", "format", "%a %d %b %H:%M"));
    snprintf(d->alt_format, sizeof(d->alt_format), "%s",
             widget_opt_str(cfg, "clock", "alt_format", "%H:%M:%S"));
    d->calendar = widget_opt_bool(cfg, "clock", "calendar", true);
    d->padding = widget_opt_int(cfg, "clock", "padding", 10);
    d->radius = widget_opt_int(cfg, "clock", "radius", 4);
    d->first_day = widget_opt_bool(cfg, "clock", "monday_first", false) ? 1 : 0;
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "clock", "fg", "#d4d4d4"));
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "clock", "bg", ""));

    schedule_next_tick(w, d);
    static const struct WidgetOps ops = {
        .measure = cl_measure,
        .draw = cl_draw,
        .click = cl_click,
        .tick = cl_tick,
        .dropdown_size = cl_dd_size,
        .dropdown_draw = cl_dd_draw,
        .dropdown_click = cl_dd_click,
        .dropdown_close = cl_dd_close,
        .destroy = cl_destroy,
    };
    w->ops = &ops;
    return w;
}
