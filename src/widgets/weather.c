/* weather.c — current weather via wttr.in (curl child process). */

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "render.h"
#include "widget_int.h"

typedef struct {
    char url[256];
    int interval;
    char unit[8];
    int padding;
    char fg[32];
    bool fetching;
    pid_t pid;
    long long start;
    long long next_fetch;
    bool have;
    char text[96];
    char file[256];
} WeatherData;

static void wf_fetch(WeatherData *d) {
    if (d->fetching) return;
    snprintf(d->file, sizeof(d->file), "/tmp/mangowm-panel-weather-%d.json",
             (int)getpid());
    unlink(d->file);
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        execlp("curl", "curl", "-sf", "--max-time", "8", "-o", d->file,
               d->url, (char *)NULL);
        _exit(127);
    }
    d->fetching = true;
    d->pid = pid;
    d->start = render_now_ms();
}

static void wf_parse(WeatherData *d) {
    FILE *f = fopen(d->file, "r");
    if (!f) return;
    static char buf[65536];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    unlink(d->file);
    buf[n] = '\0';

    int temp = 0;
    const char *p = strstr(buf, "\"temp_C\":");
    if (!p) p = strstr(buf, "\"temp_F\":");
    if (p) {
        p = strchr(p, ':');
        if (p) temp = atoi(p + 1);
    }
    char desc[48] = "";
    p = strstr(buf, "\"weatherDesc\":");
    if (p) {
        p = strstr(p, "\"value\":");
        if (p) {
            p = strchr(p, '"');
            if (p) {
                p++;
                size_t i = 0;
                while (*p && *p != '"' && i < sizeof(desc) - 1)
                    desc[i++] = *p++;
                desc[i] = '\0';
            }
        }
    }
    if (desc[0] || temp) {
        snprintf(d->text, sizeof(d->text), "%d°%s %s", temp,
                 d->unit[0] ? d->unit : "C", desc);
        d->have = true;
    }
    d->next_fetch = render_now_ms() + (long long)d->interval * 1000;
}

static void wf_tick(Widget *w, long long now_ms) {
    WeatherData *d = w->data;
    w->next_tick = now_ms + 1000;
    if (d->fetching) {
        int status = 0;
        pid_t r = waitpid(d->pid, &status, WNOHANG);
        if (r == d->pid) {
            d->fetching = false;
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                wf_parse(d);
                bar_redraw(w->bar);
            } else {
                unlink(d->file);
                d->next_fetch = now_ms + (long long)d->interval * 1000;
            }
        } else if (now_ms - d->start > 12000) {
            kill(d->pid, SIGKILL);
            waitpid(d->pid, NULL, 0);
            unlink(d->file);
            d->fetching = false;
            d->next_fetch = now_ms + (long long)d->interval * 1000;
        }
    } else if (now_ms >= d->next_fetch) {
        wf_fetch(d);
    }
}

static int wf_measure(Widget *w, int h) {
    (void)h;
    WeatherData *d = w->data;
    if (!d->have) {
        if (d->fetching) return 60;
        return 0;
    }
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, d->text, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    return pw + d->padding * 2;
}

static void wf_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    WeatherData *d = w->data;
    if (!d->have) return;
    draw_text(cr, bar_layout(w->bar), d->text, x, y, w->width, h, d->fg, true);
}

static void wf_init(Widget *w) {
    WeatherData *d = w->data;
    d->next_fetch = render_now_ms() + 1500;
    w->next_tick = d->next_fetch;
}

static void wf_destroy(Widget *w) {
    WeatherData *d = w->data;
    if (d->fetching) { kill(d->pid, SIGKILL); waitpid(d->pid, NULL, 0); }
    free(d);
}

Widget *weather_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    WeatherData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "weather");
    w->bar = bar;
    w->data = d;
    snprintf(d->url, sizeof(d->url), "%s",
             widget_opt_str(cfg, "weather", "url", "https://wttr.in/?format=j1"));
    d->interval = widget_opt_int(cfg, "weather", "interval", 900);
    if (d->interval < 60) d->interval = 60;
    snprintf(d->unit, sizeof(d->unit), "%s",
             widget_opt_str(cfg, "weather", "unit", "C"));
    d->padding = widget_opt_int(cfg, "weather", "padding", 10);
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "weather", "fg", "#d4d4d4"));
    static const struct WidgetOps ops = {
        .init = wf_init,
        .measure = wf_measure,
        .draw = wf_draw,
        .tick = wf_tick,
        .destroy = wf_destroy,
    };
    w->ops = &ops;
    return w;
}
