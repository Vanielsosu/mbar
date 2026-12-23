/* weather.c — current weather via wttr.in (curl child process). */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "render.h"
#include "widget_int.h"

#define WF_BUF_SIZE 65536

typedef struct {
    char url[256];
    int interval;
    char unit[8];
    int padding;
    int radius;
    char fg[32];
    char bg[32];
    bool fetching;
    pid_t pid;
    int fd;
    char *buf;
    size_t len;
    long long start;
    long long next_fetch;
    bool have;
    char text[96];
} WeatherData;

static void wf_abort(WeatherData *d, long long now_ms) {
    if (d->fd >= 0) { close(d->fd); d->fd = -1; }
    if (d->pid > 0) { kill(d->pid, SIGKILL); d->pid = -1; }
    free(d->buf);
    d->buf = NULL;
    d->len = 0;
    d->fetching = false;
    d->next_fetch = now_ms + (long long)d->interval * 1000;
}

static void wf_fail_backoff(WeatherData *d) {
    long long backoff = d->interval > 0 ? (long long)d->interval * 1000 : 60000;
    d->next_fetch = render_now_ms() + backoff;
}

static void wf_fetch(WeatherData *d) {
    if (d->fetching) return;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) { wf_fail_backoff(d); return; }
    char *buf = malloc(WF_BUF_SIZE);
    if (!buf) { close(pfd[0]); close(pfd[1]); wf_fail_backoff(d); return; }
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); free(buf); wf_fail_backoff(d); return; }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGUSR1, SIG_DFL);
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
        close(pfd[1]);
        execlp("curl", "curl", "-sf", "--max-time", "8", "--", d->url, (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);
    d->fd = pfd[0];
    d->pid = pid;
    d->buf = buf;
    d->len = 0;
    d->fetching = true;
    d->start = render_now_ms();
}

static void wf_parse(WeatherData *d) {
    if (!d->buf || d->len == 0) return;
    d->buf[d->len] = '\0';
    const char *buf = d->buf;

    int temp = 0;
    bool have_temp = false;
    /* Honour the configured unit: wttr.in includes both temp_C and temp_F,
     * so always preferring temp_C would show Celsius even for unit = "F". */
    bool want_f = d->unit[0] == 'F' || d->unit[0] == 'f';
    const char *p = strstr(buf, want_f ? "\"temp_F\":" : "\"temp_C\":");
    if (!p) p = strstr(buf, want_f ? "\"temp_C\":" : "\"temp_F\":");
    if (p) {
        p = strchr(p, ':');
        if (p) {
            p++;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            if (*p == '"') p++;
            char *end = NULL;
            long v = strtol(p, &end, 10);
            if (end != p) {
                temp = (int)v;
                have_temp = true;
            }
        }
    }
    char desc[48] = "";
    p = strstr(buf, "\"weatherDesc\":");
    if (p) {
        p = strstr(p, "\"value\":");
        if (p) {
            p = strchr(p, ':');
            if (p) p = strchr(p + 1, '"');
            if (p) {
                p++;
                size_t i = 0;
                while (*p && *p != '"' && i < sizeof(desc) - 1)
                    desc[i++] = *p++;
                desc[i] = '\0';
            }
        }
    }
    if (desc[0] || have_temp) {
        snprintf(d->text, sizeof(d->text), "%d°%s %s", temp,
                 d->unit[0] ? d->unit : "C", desc);
        d->have = true;
    }
}

static void wf_tick(Widget *w, long long now_ms) {
    WeatherData *d = w->data;
    if (d->fetching) {
        bool eof = false;
        while (d->len < WF_BUF_SIZE - 1) {
            ssize_t n = read(d->fd, d->buf + d->len, WF_BUF_SIZE - 1 - d->len);
            if (n > 0) {
                d->len += (size_t)n;
            } else if (n == 0) {
                eof = true;
                break;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                eof = true;
                break;
            }
        }
        if (eof || d->len == WF_BUF_SIZE - 1) {
            wf_parse(d);
            wf_abort(d, now_ms);
            if (d->have) bar_redraw(w->bar);
        } else if (now_ms - d->start > 12000) {
            wf_abort(d, now_ms);
        }
    } else if (now_ms >= d->next_fetch) {
        wf_fetch(d);
    }
    w->next_tick = d->fetching ? now_ms + 250 : d->next_fetch;
}

static int wf_measure(Widget *w, int h) {
    (void)h;
    WeatherData *d = w->data;
    if (w->upright) {
        if (!d->have && !d->fetching) return 0;
        return bar_upright_row_height(bar_bcfg(w->bar));
    }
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
    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, h,
                   d->radius);
    draw_text(cr, bar_layout(w->bar), d->text, x, y, w->width, h, d->fg, true);
}

static void wf_init(Widget *w) {
    WeatherData *d = w->data;
    d->next_fetch = render_now_ms() + 1500;
    w->next_tick = d->next_fetch;
}

static void wf_destroy(Widget *w) {
    WeatherData *d = w->data;
    if (d) wf_abort(d, 0);
    free(d);
}

Widget *weather_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    WeatherData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "weather");
    w->bar = bar;
    w->data = d;
    d->fd = -1;
    snprintf(d->url, sizeof(d->url), "%s",
             widget_opt_str(cfg, "weather", "url", "https://wttr.in/?format=j1"));
    d->interval = widget_opt_int(cfg, "weather", "interval", 900);
    if (d->interval < 60) d->interval = 60;
    snprintf(d->unit, sizeof(d->unit), "%s",
             widget_opt_str(cfg, "weather", "unit", "C"));
    d->padding = widget_opt_int(cfg, "weather", "padding", 10);
    d->radius = widget_opt_int(cfg, "weather", "radius", 4);
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "weather", "fg", "#d4d4d4"));
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "weather", "bg", ""));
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
