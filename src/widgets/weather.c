/* weather.c — current weather via wttr.in (curl child process).
 *
 * Fetches are deduplicated in a process-wide WeatherCache keyed by (url, unit)
 * so multiple monitors share a single curl process, pipe, and parsed reading. */

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "core/bytebuf.h"
#include "core/vec.h"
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
    char tooltip[256];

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

extern char **environ;

static void wf_entry_fetch(WeatherEntry *e, long long now_ms) {
    if (e->fetching) return;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) { wf_entry_fail_backoff(e, now_ms); return; }

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        close(pfd[0]);
        close(pfd[1]);
        wf_entry_fail_backoff(e, now_ms);
        return;
    }
    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        close(pfd[0]);
        close(pfd[1]);
        wf_entry_fail_backoff(e, now_ms);
        return;
    }

    posix_spawn_file_actions_addclose(&fa, pfd[0]);
    if (pfd[1] != STDOUT_FILENO) {
        posix_spawn_file_actions_adddup2(&fa, pfd[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&fa, pfd[1]);
    }
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    sigset_t empty, dfl;
    sigemptyset(&empty);
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGCHLD);
    sigaddset(&dfl, SIGINT);
    sigaddset(&dfl, SIGTERM);
    sigaddset(&dfl, SIGHUP);
    sigaddset(&dfl, SIGUSR1);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setsigmask(&attr, &empty);
    posix_spawnattr_setsigdefault(&attr, &dfl);

    char *const argv[] = {
        "curl", "-sf", "--max-time", "8", "--", e->url, NULL
    };

    pid_t pid = -1;
    int rc = posix_spawnp(&pid, "curl", &fa, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        close(pfd[0]);
        close(pfd[1]);
        wf_entry_fail_backoff(e, now_ms);
        return;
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

static bool wf_parse_json_int(const char *buf, const char *key, int *out) {
    const char *p = strstr(buf, key);
    if (!p) return false;
    p = strchr(p, ':');
    if (!p) return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p == '"') p++;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return false;
    *out = (int)v;
    return true;
}

static bool wf_parse_json_nested_value(const char *buf, const char *section_key,
                                       char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    const char *p = strstr(buf, section_key);
    if (!p) return false;
    p = strstr(p, "\"value\":");
    if (!p) return false;
    p = strchr(p, ':');
    if (!p) return false;
    p = strchr(p + 1, '"');
    if (!p) return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i < cap - 1) {
        if (*p == '\\' && p[1]) p++;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return out[0] != '\0';
}

static void wf_entry_parse(WeatherEntry *e) {
    if (bytebuf_len(&e->buf) == 0) return;
    const char *buf = bytebuf_cstr(&e->buf);

    int temp = 0;
    bool have_temp = false;
    /* Honour the configured unit: wttr.in includes both temp_C and temp_F,
     * so always preferring temp_C would show Celsius even for unit = "F". */
    bool want_f = e->unit[0] == 'F' || e->unit[0] == 'f';
    have_temp = wf_parse_json_int(buf, want_f ? "\"temp_F\":" : "\"temp_C\":", &temp);
    if (!have_temp)
        have_temp = wf_parse_json_int(buf, want_f ? "\"temp_C\":" : "\"temp_F\":", &temp);

    int feels = 0;
    bool have_feels = wf_parse_json_int(
        buf, want_f ? "\"FeelsLikeF\":" : "\"FeelsLikeC\":", &feels);
    if (!have_feels)
        have_feels = wf_parse_json_int(
            buf, want_f ? "\"FeelsLikeC\":" : "\"FeelsLikeF\":", &feels);

    int humidity = 0;
    bool have_humidity = wf_parse_json_int(buf, "\"humidity\":", &humidity);

    int wind = 0;
    bool wind_mph = want_f;
    bool have_wind = wf_parse_json_int(
        buf, want_f ? "\"windspeedMiles\":" : "\"windspeedKmph\":", &wind);
    if (!have_wind) {
        wind_mph = !want_f;
        have_wind = wf_parse_json_int(
            buf, want_f ? "\"windspeedKmph\":" : "\"windspeedMiles\":", &wind);
    }

    char desc[48] = "";
    wf_parse_json_nested_value(buf, "\"weatherDesc\":", desc, sizeof(desc));

    char city[64] = "";
    wf_parse_json_nested_value(buf, "\"areaName\":", city, sizeof(city));

    if (desc[0] || have_temp) {
        const char *u = e->unit[0] ? e->unit : "C";
        snprintf(e->text, sizeof(e->text), "%d°%s %s", temp, u, desc);

        size_t pos = 0;
        e->tooltip[0] = '\0';
        if (city[0]) {
            int n = snprintf(e->tooltip + pos, sizeof(e->tooltip) - pos,
                             "%s\n", city);
            if (n > 0) pos += (size_t)n < sizeof(e->tooltip) - pos
                                  ? (size_t)n : sizeof(e->tooltip) - pos - 1;
        }
        if (have_temp && desc[0]) {
            int n = snprintf(e->tooltip + pos, sizeof(e->tooltip) - pos,
                             "%d°%s — %s", temp, u, desc);
            if (n > 0) pos += (size_t)n < sizeof(e->tooltip) - pos
                                  ? (size_t)n : sizeof(e->tooltip) - pos - 1;
        } else if (have_temp) {
            int n = snprintf(e->tooltip + pos, sizeof(e->tooltip) - pos,
                             "%d°%s", temp, u);
            if (n > 0) pos += (size_t)n < sizeof(e->tooltip) - pos
                                  ? (size_t)n : sizeof(e->tooltip) - pos - 1;
        } else if (desc[0]) {
            int n = snprintf(e->tooltip + pos, sizeof(e->tooltip) - pos,
                             "%s", desc);
            if (n > 0) pos += (size_t)n < sizeof(e->tooltip) - pos
                                  ? (size_t)n : sizeof(e->tooltip) - pos - 1;
        }

        bool have_details = have_feels || have_humidity || have_wind;
        if (have_details && pos < sizeof(e->tooltip) - 1) {
            int n = snprintf(e->tooltip + pos, sizeof(e->tooltip) - pos, "\n");
            if (n > 0) pos += (size_t)n < sizeof(e->tooltip) - pos
                                  ? (size_t)n : sizeof(e->tooltip) - pos - 1;
            bool first = true;
            if (have_feels && pos < sizeof(e->tooltip) - 1) {
                n = snprintf(e->tooltip + pos, sizeof(e->tooltip) - pos,
                             "Feels like %d°%s", feels, u);
                if (n > 0) pos += (size_t)n < sizeof(e->tooltip) - pos
                                      ? (size_t)n : sizeof(e->tooltip) - pos - 1;
                first = false;
            }
            if (have_humidity && pos < sizeof(e->tooltip) - 1) {
                n = snprintf(e->tooltip + pos, sizeof(e->tooltip) - pos,
                             "%sHumidity %d%%", first ? "" : " · ", humidity);
                if (n > 0) pos += (size_t)n < sizeof(e->tooltip) - pos
                                      ? (size_t)n : sizeof(e->tooltip) - pos - 1;
                first = false;
            }
            if (have_wind && pos < sizeof(e->tooltip) - 1) {
                n = snprintf(e->tooltip + pos, sizeof(e->tooltip) - pos,
                             "%sWind %d %s", first ? "" : " · ", wind,
                             wind_mph ? "mph" : "km/h");
                if (n > 0) pos += (size_t)n < sizeof(e->tooltip) - pos
                                      ? (size_t)n : sizeof(e->tooltip) - pos - 1;
            }
        }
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
    return VEC_PUSH(e->subs, e->nsubs, e->subs_cap, 4, w);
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
        if (!VEC_GROW(g_weather.entries, g_weather.cap, g_weather.count + 1, 4))
            return NULL;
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

static bool wf_tooltip(Widget *w, int x, int y, char *buf, size_t cap,
                       bool *is_markup) {
    (void)x; (void)y;
    if (!buf || cap == 0) return false;
    if (is_markup) *is_markup = false;
    WeatherData *d = w ? w->data : NULL;
    WeatherEntry *e = d ? d->entry : NULL;
    if (!e || !e->have) return false;
    const char *src = e->tooltip[0] ? e->tooltip : e->text;
    if (!src || !src[0]) return false;
    snprintf(buf, cap, "%s", src);
    return buf[0] != '\0';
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
        .tooltip = wf_tooltip,
        .destroy = wf_destroy,
    };
    w->ops = &ops;
    return w;
}
