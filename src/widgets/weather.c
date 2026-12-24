/* weather.c — current weather via wttr.in (curl child process).
 *
 * Fetches are deduplicated in a process-wide WeatherCache keyed by (url, unit)
 * so multiple monitors share a single curl process, pipe, and parsed reading. */

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "core/bytebuf.h"
#include "render.h"
#include "widget_int.h"

#define WF_BUF_SIZE 65536

typedef struct WeatherEntry {
    /* Cache key. */
    char url[256];
    char unit[8];

    /* Refresh schedule and async curl child state. */
    int interval;
    bool fetching;
    pid_t pid;
    int fd;
    ByteBuf buf;
    long long start;
    long long next_fetch;

    /* Shared parsed reading. */
    bool have;
    char text[96];

    /* Subscribed per-bar weather widgets; subs[0] drives the poll/refresh tick. */
    Widget **subs;
    int nsubs;
    int subs_cap;
} WeatherEntry;

typedef struct {
    WeatherEntry **entries;
    int count;
    int cap;
} WeatherCache;

/* Process-wide cache pool; freed completely when the last widget detaches. */
static WeatherCache g_weather;

typedef struct {
    WeatherEntry *entry;
    int interval;
    int padding;
    int radius;
    char fg[32];
    char bg[32];
    bool last_have;
    char last_text[96];
} WeatherData;

static void wf_entry_abort(WeatherEntry *e, long long now_ms, bool kill_child) {
    if (e->fd >= 0) { close(e->fd); e->fd = -1; }
    if (e->pid > 0) {
        if (kill_child) kill(e->pid, SIGKILL);
        e->pid = -1;
    }
    bytebuf_free(&e->buf);
    e->fetching = false;
    e->next_fetch = now_ms + (long long)e->interval * 1000;
}

static void wf_entry_fail_backoff(WeatherEntry *e, long long now_ms) {
    long long backoff = e->interval > 0 ? (long long)e->interval * 1000 : 60000;
    e->next_fetch = now_ms + backoff;
}

static void wf_entry_fetch(WeatherEntry *e, long long now_ms) {
    if (e->fetching) return;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) { wf_entry_fail_backoff(e, now_ms); return; }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        wf_entry_fail_backoff(e, now_ms);
        return;
    }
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
        execlp("curl", "curl", "-sf", "--max-time", "8", "--", e->url,
               (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);
    bytebuf_free(&e->buf);
    e->fd = pfd[0];
    e->pid = pid;
    e->fetching = true;
    e->start = now_ms;
}

static void wf_entry_parse(WeatherEntry *e) {
    if (bytebuf_len(&e->buf) == 0) return;
    const char *buf = bytebuf_cstr(&e->buf);

    int temp = 0;
    bool have_temp = false;
    /* Honour the configured unit: wttr.in includes both temp_C and temp_F,
     * so always preferring temp_C would show Celsius even for unit = "F". */
    bool want_f = e->unit[0] == 'F' || e->unit[0] == 'f';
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
        snprintf(e->text, sizeof(e->text), "%d°%s %s", temp,
                 e->unit[0] ? e->unit : "C", desc);
        e->have = true;
    }
}

static bool wf_widget_sync_changed(Widget *w, const WeatherEntry *e) {
    WeatherData *d = w->data;
    bool text_changed = (d->last_have != e->have) ||
                        (e->have && strcmp(d->last_text, e->text) != 0);
    bool placeholder_cleared = !e->have && !e->fetching && w->width > 0;
    if (!text_changed && !placeholder_cleared) return false;
    d->last_have = e->have;
    if (e->have)
        memcpy(d->last_text, e->text, sizeof(d->last_text));
    else
        d->last_text[0] = '\0';
    return true;
}

static void wf_entry_notify_subs(WeatherEntry *e, Widget *caller,
                                 long long now_ms) {
    long long wake_ms = now_ms > 0 ? now_ms : 1;
    for (int i = 0; i < e->nsubs; i++) {
        Widget *sub = e->subs[i];
        if (sub == caller) {
            if (wf_widget_sync_changed(sub, e))
                bar_redraw(sub->bar);
        } else if (sub->bar == caller->bar) {
            /* Another weather widget on the same bar: defer sync to its own
             * tick so bar_tick() can track its slot damage independently. */
            WeatherData *sd = sub->data;
            bool text_changed = (sd->last_have != e->have) ||
                                (e->have && strcmp(sd->last_text, e->text) != 0);
            bool placeholder_cleared = !e->have && !e->fetching && sub->width > 0;
            if ((text_changed || placeholder_cleared) &&
                (!sub->next_tick || sub->next_tick > wake_ms)) {
                sub->next_tick = wake_ms;
            }
        } else {
            if (wf_widget_sync_changed(sub, e)) {
                bar_redraw(sub->bar);
                /* Schedule an immediate tick so bars earlier in app's bar
                 * list still flush their dirty buffer without waiting for
                 * the next refresh interval. */
                if (!sub->next_tick || sub->next_tick > wake_ms)
                    sub->next_tick = wake_ms;
            }
        }
    }
}

static void wf_entry_recalc_interval(WeatherEntry *e) {
    int best = 0;
    for (int i = 0; i < e->nsubs; i++) {
        WeatherData *d = e->subs[i]->data;
        if (d && d->interval > 0 && (best == 0 || d->interval < best))
            best = d->interval;
    }
    if (best < 60) best = 60;
    e->interval = best;
}

static WeatherEntry *wf_cache_find(const char *url, const char *unit) {
    for (int i = 0; i < g_weather.count; i++) {
        WeatherEntry *e = g_weather.entries[i];
        if (strcmp(e->url, url) == 0 && strcmp(e->unit, unit) == 0)
            return e;
    }
    return NULL;
}

static bool wf_entry_add_sub(WeatherEntry *e, Widget *w) {
    if (e->nsubs >= e->subs_cap) {
        int ncap = e->subs_cap ? e->subs_cap * 2 : 4;
        Widget **ns = realloc(e->subs, (size_t)ncap * sizeof(*ns));
        if (!ns) return false;
        e->subs = ns;
        e->subs_cap = ncap;
    }
    e->subs[e->nsubs++] = w;
    return true;
}

static void wf_cache_remove_entry(WeatherEntry *e) {
    for (int i = 0; i < g_weather.count; i++) {
        if (g_weather.entries[i] == e) {
            for (int j = i + 1; j < g_weather.count; j++)
                g_weather.entries[j - 1] = g_weather.entries[j];
            g_weather.count--;
            break;
        }
    }
    if (g_weather.count == 0) {
        free(g_weather.entries);
        g_weather.entries = NULL;
        g_weather.cap = 0;
    }
}

static WeatherEntry *wf_cache_subscribe(const char *url, const char *unit,
                                        int interval, Widget *w) {
    WeatherEntry *e = wf_cache_find(url, unit);
    bool created = false;
    if (!e) {
        if (g_weather.count >= g_weather.cap) {
            int ncap = g_weather.cap ? g_weather.cap * 2 : 4;
            WeatherEntry **ne = realloc(g_weather.entries,
                                        (size_t)ncap * sizeof(*ne));
            if (!ne) return NULL;
            g_weather.entries = ne;
            g_weather.cap = ncap;
        }
        e = calloc(1, sizeof(*e));
        if (!e) {
            if (g_weather.count == 0) {
                free(g_weather.entries);
                g_weather.entries = NULL;
                g_weather.cap = 0;
            }
            return NULL;
        }
        e->fd = -1;
        e->pid = -1;
        e->interval = interval;
        bytebuf_init(&e->buf);
        snprintf(e->url, sizeof(e->url), "%s", url);
        snprintf(e->unit, sizeof(e->unit), "%s", unit);
        g_weather.entries[g_weather.count++] = e;
        created = true;
    }
    if (!wf_entry_add_sub(e, w)) {
        if (created) {
            wf_cache_remove_entry(e);
            free(e->subs);
            free(e);
        }
        return NULL;
    }
    wf_entry_recalc_interval(e);
    return e;
}

static void wf_cache_unsubscribe(WeatherEntry *e, Widget *w) {
    if (!e || !w) return;
    int idx = -1;
    for (int i = 0; i < e->nsubs; i++) {
        if (e->subs[i] == w) {
            idx = i;
            break;
        }
    }
    if (idx < 0) return;
    for (int i = idx + 1; i < e->nsubs; i++)
        e->subs[i - 1] = e->subs[i];
    e->nsubs--;

    if (e->nsubs == 0) {
        wf_entry_abort(e, 0, true);
        free(e->subs);
        wf_cache_remove_entry(e);
        free(e);
        return;
    }

    wf_entry_recalc_interval(e);
    if (idx == 0) {
        /* Hand over the active poll/refresh schedule to the new leader. */
        Widget *leader = e->subs[0];
        if (e->fetching) {
            long long target = render_now_ms() + 250;
            if (!leader->next_tick || target < leader->next_tick)
                leader->next_tick = target;
        } else if (e->next_fetch > 0) {
            if (!leader->next_tick || e->next_fetch < leader->next_tick)
                leader->next_tick = e->next_fetch;
        }
    }
}

static void wf_entry_force_refresh(WeatherEntry *e, long long now_ms) {
    if (!e || e->fetching) return;
    wf_entry_fetch(e, now_ms);
    if (e->nsubs > 0) {
        Widget *leader = e->subs[0];
        if (e->fetching) {
            long long target = now_ms + 250;
            if (!leader->next_tick || target < leader->next_tick)
                leader->next_tick = target;
        } else {
            leader->next_tick = e->next_fetch;
        }
    }
}

static void wf_tick(Widget *w, long long now_ms) {
    WeatherData *d = w->data;
    WeatherEntry *e = d ? d->entry : NULL;
    if (!e) return;

    /* Only the leader subscriber drains the shared pipe and schedules fetches;
     * followers only sync/flush when woken by a shared update. */
    if (e->nsubs == 0 || e->subs[0] != w) {
        if (wf_widget_sync_changed(w, e))
            bar_redraw(w->bar);
        w->next_tick = 0;
        return;
    }

    if (e->fetching) {
        char tmp[4096];
        bool eof = false;
        bool full = false;
        while (bytebuf_len(&e->buf) < WF_BUF_SIZE - 1) {
            size_t avail = (WF_BUF_SIZE - 1) - bytebuf_len(&e->buf);
            size_t want = avail < sizeof(tmp) ? avail : sizeof(tmp);
            ssize_t n = read(e->fd, tmp, want);
            if (n > 0) {
                if (!bytebuf_append_capped(&e->buf, tmp, (size_t)n,
                                           WF_BUF_SIZE - 1)) {
                    full = true;
                    break;
                }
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
        if (bytebuf_len(&e->buf) >= WF_BUF_SIZE - 1) full = true;
        if (eof || full) {
            wf_entry_parse(e);
            wf_entry_abort(e, now_ms, !eof);
            wf_entry_notify_subs(e, w, now_ms);
        } else if (now_ms - e->start > 12000) {
            wf_entry_abort(e, now_ms, true);
            wf_entry_notify_subs(e, w, now_ms);
        }
    } else if (now_ms >= e->next_fetch) {
        wf_entry_fetch(e, now_ms);
    }
    w->next_tick = e->fetching ? now_ms + 250 : e->next_fetch;
}

static bool wf_click(Widget *w, uint32_t button, int x, int y) {
    (void)x; (void)y;
    if (button != BTN_LEFT) return false;
    WeatherData *d = w->data;
    if (!d || !d->entry) return false;
    wf_entry_force_refresh(d->entry, render_now_ms());
    return true;
}

static int wf_measure(Widget *w, int h) {
    (void)h;
    WeatherData *d = w->data;
    WeatherEntry *e = d ? d->entry : NULL;
    if (!e) return 0;
    if (w->upright) {
        if (!e->have && !e->fetching) return 0;
        return bar_upright_row_height(bar_bcfg(w->bar));
    }
    if (!e->have) {
        if (e->fetching) return 60;
        return 0;
    }
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, e->text, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    return pw + d->padding * 2;
}

static void wf_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    WeatherData *d = w->data;
    WeatherEntry *e = d ? d->entry : NULL;
    if (!e || !e->have) return;
    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, h,
                   d->radius);
    draw_text(cr, bar_layout(w->bar), e->text, x, y, w->width, h, d->fg, true);
}

static void wf_init(Widget *w) {
    WeatherData *d = w->data;
    WeatherEntry *e = d ? d->entry : NULL;
    if (!e) return;
    if (e->next_fetch == 0 && !e->fetching)
        e->next_fetch = render_now_ms() + 1500;
    if (e->have) {
        d->last_have = true;
        memcpy(d->last_text, e->text, sizeof(d->last_text));
    }
    if (e->nsubs > 0 && e->subs[0] == w)
        w->next_tick = e->fetching ? render_now_ms() + 250 : e->next_fetch;
    else
        w->next_tick = 0;
}

static void wf_destroy(Widget *w) {
    WeatherData *d = w->data;
    if (d) {
        wf_cache_unsubscribe(d->entry, w);
        d->entry = NULL;
    }
    free(d);
}

Widget *weather_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    WeatherData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "weather");
    w->bar = bar;
    w->data = d;

    char url[256];
    char unit[8];
    snprintf(url, sizeof(url), "%s",
             widget_opt_str(cfg, "weather", "url", "https://wttr.in/?format=j1"));
    d->interval = widget_opt_int(cfg, "weather", "interval", 900);
    if (d->interval < 60) d->interval = 60;
    snprintf(unit, sizeof(unit), "%s",
             widget_opt_str(cfg, "weather", "unit", "C"));
    d->padding = widget_opt_int(cfg, "weather", "padding", 10);
    d->radius = widget_opt_int(cfg, "weather", "radius", 4);
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "weather", "fg", "#d4d4d4"));
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "weather", "bg", ""));

    d->entry = wf_cache_subscribe(url, unit, d->interval, w);
    if (!d->entry) {
        free(d);
        free(w);
        return NULL;
    }

    static const struct WidgetOps ops = {
        .init = wf_init,
        .measure = wf_measure,
        .draw = wf_draw,
        .click = wf_click,
        .tick = wf_tick,
        .destroy = wf_destroy,
    };
    w->ops = &ops;
    return w;
}
