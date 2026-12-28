/* clock.c — clock with a drop-down calendar. */

#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wayland-client-protocol.h>

#include "render.h"
#include "wayland.h"
#include "widget_int.h"

#define CAL_W          304
#define CAL_CARD_PAD_Y 8
#define CAL_NAV_H      30
#define CAL_DOW_H      22
#define CAL_CELL_H     28
#define CAL_ROWS       6
#define CAL_FOOTER_H   32

#define CAL_HOVER_NONE (-1)
#define CAL_HOVER_PREV 1
#define CAL_HOVER_NEXT 2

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
    int hover_btn;
} ClockData;

typedef struct {
    int card_x, card_y, card_w, card_h;
    int nav_y, nav_h;
    int prev_x, prev_y, prev_w, prev_h;
    int next_x, next_y, next_w, next_h;
    int sep_y;
    int dow_y;
    int grid_x, grid_y, cell_w, cell_h;
    bool has_footer;
    int footer_y, footer_h;
    int total_h;
} CalGeom;

static void cal_geom(const ClockData *d, int width, CalGeom *g) {
    memset(g, 0, sizeof(*g));
    if (width <= 0) width = CAL_W;
    g->card_x = DD_PAD;
    g->card_y = DD_PAD;
    g->card_w = width - DD_PAD * 2;

    g->nav_y = g->card_y + CAL_CARD_PAD_Y;
    g->nav_h = CAL_NAV_H;
    g->prev_w = 28;
    g->prev_h = 26;
    g->prev_x = g->card_x + 8;
    g->prev_y = g->nav_y + (g->nav_h - g->prev_h) / 2;

    g->next_w = 28;
    g->next_h = 26;
    g->next_x = g->card_x + g->card_w - 8 - g->next_w;
    g->next_y = g->prev_y;

    g->sep_y = g->nav_y + g->nav_h + 4;
    g->dow_y = g->sep_y + 6;
    g->cell_w = (g->card_w - 16) / 7;
    g->cell_h = CAL_CELL_H;
    g->grid_x = g->card_x + (g->card_w - g->cell_w * 7) / 2;
    g->grid_y = g->dow_y + CAL_DOW_H + 2;

    g->card_h = (g->grid_y + CAL_ROWS * g->cell_h + CAL_CARD_PAD_Y) - g->card_y;
    g->has_footer = (d && d->alt_format[0] != '\0');
    if (g->has_footer) {
        g->footer_y = g->card_y + g->card_h + DD_CARD_GAP;
        g->footer_h = CAL_FOOTER_H;
        g->total_h = g->footer_y + g->footer_h + DD_PAD;
    } else {
        g->total_h = g->card_y + g->card_h + DD_PAD;
    }
}

static int cal_hit_btn(const ClockData *d, int dd_w, int x, int y) {
    if (x < 0 || y < 0) return CAL_HOVER_NONE;
    CalGeom g;
    cal_geom(d, dd_w, &g);
    if (x >= g.prev_x && x < g.prev_x + g.prev_w &&
        y >= g.prev_y && y < g.prev_y + g.prev_h)
        return CAL_HOVER_PREV;
    if (x >= g.next_x && x < g.next_x + g.next_w &&
        y >= g.next_y && y < g.next_y + g.next_h)
        return CAL_HOVER_NEXT;
    return CAL_HOVER_NONE;
}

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
    CalGeom g;
    cal_geom(d, CAL_W, &g);
    *width = CAL_W;
    *height = g.total_h;
}

static void cl_dd_close(Widget *w) {
    ClockData *d = w->data;
    d->view_y = 0;
    d->view_m = 0;
    d->hover_btn = CAL_HOVER_NONE;
}

static void cal_ensure_view(ClockData *d) {
    if (d->view_y == 0 && d->view_m == 0) {
        time_t t = (time_t)(render_wall_ms() / 1000);
        struct tm tm;
        localtime_r(&t, &tm);
        d->view_y = tm.tm_year;
        d->view_m = tm.tm_mon;
    }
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
    PangoLayout *layout = bar_dd_layout(bar);
    double r, g, b, a;

    dd_draw_popup_bg(cr, width, height, bar_dd_bg_opacity(bar, w));
    pango_layout_set_font_description(layout, bar_font(bar));

    CalGeom gm;
    cal_geom(d, width, &gm);
    dd_draw_card(cr, gm.card_x, gm.card_y, gm.card_w, gm.card_h);

    time_t t = (time_t)(render_wall_ms() / 1000);
    struct tm tm;
    localtime_r(&t, &tm);
    if (d->view_y == 0 && d->view_m == 0) {
        d->view_y = tm.tm_year;
        d->view_m = tm.tm_mon;
    }

    /* Month navigation: ‹ Month YYYY › */
    char hdr[64];
    struct tm vm = {0};
    vm.tm_year = d->view_y;
    vm.tm_mon = d->view_m;
    vm.tm_mday = 1;
    if (strftime(hdr, sizeof(hdr), "%B %Y", &vm) == 0) hdr[0] = '\0';

    if (d->hover_btn == CAL_HOVER_PREV)
        dd_draw_hover_rect(cr, gm.prev_x, gm.prev_y, gm.prev_w, gm.prev_h, 6.0);
    draw_text(cr, layout, "\xe2\x80\xb9", gm.prev_x, gm.prev_y,
              gm.prev_w, gm.prev_h, "@accent", true);

    if (d->hover_btn == CAL_HOVER_NEXT)
        dd_draw_hover_rect(cr, gm.next_x, gm.next_y, gm.next_w, gm.next_h, 6.0);
    draw_text(cr, layout, "\xe2\x80\xba", gm.next_x, gm.next_y,
              gm.next_w, gm.next_h, "@accent", true);

    int hdr_x = gm.prev_x + gm.prev_w + 4;
    int hdr_w = (gm.next_x - 4) - hdr_x;
    draw_text(cr, layout, hdr, hdr_x, gm.nav_y, hdr_w, gm.nav_h,
              "@dd_text", true);

    dd_draw_sep(cr, gm.card_x + DD_CARD_PAD, gm.sep_y,
                gm.card_w - DD_CARD_PAD * 2);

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
    int lead = (first.tm_wday - fd + 7) % 7;

    static const char *const names[] = {"Su","Mo","Tu","We","Th","Fr","Sa"};
    for (int i = 0; i < 7; i++) {
        draw_text(cr, layout, names[(fd + i) % 7],
                  gm.grid_x + i * gm.cell_w, gm.dow_y,
                  gm.cell_w, CAL_DOW_H, "@dd_header", true);
    }

    int today = (tm.tm_year == d->view_y && tm.tm_mon == d->view_m)
                    ? tm.tm_mday : -1;
    for (int day = 1; day <= dim; day++) {
        int idx = lead + day - 1;
        int row = idx / 7, col = idx % 7;
        int dx = gm.grid_x + col * gm.cell_w;
        int dy = gm.grid_y + row * gm.cell_h;
        if (day == today && parse_color("@accent", &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, dx + 3, dy + 2,
                              gm.cell_w - 6, gm.cell_h - 4, 6);
            cairo_fill(cr);
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", day);
        draw_text(cr, layout, buf, dx, dy, gm.cell_w, gm.cell_h,
                  day == today ? "@sel_fg" : "@dd_text", true);
    }

    if (gm.has_footer) {
        char buf[256];
        format_time(d->alt_format, &tm, buf, sizeof(buf));
        dd_draw_card(cr, gm.card_x, gm.footer_y, gm.card_w, gm.footer_h);
        draw_text(cr, layout, buf, gm.card_x + DD_CARD_PAD, gm.footer_y,
                  gm.card_w - DD_CARD_PAD * 2, gm.footer_h,
                  "@dd_text_dim", true);
    }
}

static bool cl_dd_click(Widget *w, uint32_t button, int x, int y) {
    ClockData *d = w->data;
    if (button != BTN_LEFT) return false;
    int dd_w = bar_dropdown_width(w->bar);
    int hit = cal_hit_btn(d, dd_w, x, y);
    if (hit == CAL_HOVER_PREV || hit == CAL_HOVER_NEXT) {
        cal_ensure_view(d);
        if (hit == CAL_HOVER_PREV) cal_prev(d);
        else cal_next(d);
        bar_dropdown_redraw(w->bar);
        return true;
    }
    return true;
}

static bool cl_dd_key(Widget *w, uint32_t key, uint32_t state,
                      const char *utf8, uint32_t sym, uint32_t mods) {
    (void)utf8; (void)sym;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return false;
    if (key == KEY_ESC) return false;
    if (mods & (WL_MOD_CTRL | WL_MOD_ALT | WL_MOD_SUPER)) return false;
    ClockData *d = w->data;
    if (!d || !d->calendar) return false;
    if (key == KEY_LEFT || key == KEY_H) {
        cal_ensure_view(d);
        cal_prev(d);
        return true;
    }
    if (key == KEY_RIGHT || key == KEY_L) {
        cal_ensure_view(d);
        cal_next(d);
        return true;
    }
    if (key == KEY_HOME || key == KEY_T) {
        time_t t = (time_t)(render_wall_ms() / 1000);
        struct tm tm;
        localtime_r(&t, &tm);
        d->view_y = tm.tm_year;
        d->view_m = tm.tm_mon;
        return true;
    }
    return false;
}

static bool cl_tooltip(Widget *w, int x, int y, char *buf, size_t cap,
                       bool *is_markup) {
    (void)w; (void)x; (void)y;
    if (!buf || cap == 0) return false;
    if (is_markup) *is_markup = false;
    time_t t = (time_t)(render_wall_ms() / 1000);
    struct tm tm;
    localtime_r(&t, &tm);
    format_time("%A, %d %B %Y\nWeek %V", &tm, buf, cap);
    return buf[0] != '\0';
}

static int cl_dd_hover_id(Widget *w, int x, int y) {
    ClockData *d = w->data;
    int dd_w = bar_dropdown_width(w->bar);
    int dd_h = bar_dropdown_height(w->bar);
    if (x < 0 || y < 0 || (dd_w > 0 && x >= dd_w) || (dd_h > 0 && y >= dd_h))
        return CAL_HOVER_NONE;
    return cal_hit_btn(d, dd_w, x, y);
}

static void cl_dd_motion(Widget *w, int x, int y) {
    ClockData *d = w->data;
    d->hover_btn = cl_dd_hover_id(w, x, y);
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

    d->hover_btn = CAL_HOVER_NONE;
    schedule_next_tick(w, d);
    static const struct WidgetOps ops = {
        .measure = cl_measure,
        .draw = cl_draw,
        .click = cl_click,
        .tick = cl_tick,
        .dropdown_size = cl_dd_size,
        .dropdown_draw = cl_dd_draw,
        .dropdown_click = cl_dd_click,
        .dropdown_motion = cl_dd_motion,
        .dropdown_key = cl_dd_key,
        .dropdown_hover_id = cl_dd_hover_id,
        .dropdown_close = cl_dd_close,
        .tooltip = cl_tooltip,
        .destroy = cl_destroy,
    };
    w->ops = &ops;
    return w;
}
