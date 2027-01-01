/* app.c — long-running panel application on top of the Reactor. */

#include "core/statebus.h"
#include "core/vec.h"
#include "app.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <unistd.h>

#include <dbus/dbus.h>

#include "art_cache.h"
#include "bar.h"
#include "capture.h"
#include "ctl.h"
#include "dbus_glue.h"
#include "icon.h"
#include "platform/backend.h"
#include "log.h"
#include "lua_reload.h"
#include "lua_widget.h"
#include "notify.h"
#include "reactor.h"
#include "render.h"
#include "theme.h"
#include "toast.h"
#include "tray.h"
#include "version.h"
#include "wallpaper.h"
#include "wayland.h"
#include "widgets/keyboard.h"

/* IPC watch kinds (also used as slots[] index). */
enum { WATCH_MON = 0, WATCH_CLI = 1, WATCH_KB = 2, WATCH_COUNT = 3 };

typedef struct {
    struct App *app;
    int kind;
} WatchSlot;

typedef struct App {
    ConfigArena config;
    const char *config_path;
    Reactor *reactor;
    StateBus *bus; /* topic fan-out for selective widget repaints */

    Wl *wl;
    CompositorBackend *backend;
    Notify *notify;
    Toast *toast;
    Wallpaper *wallpaper;
    CtlServer *ctl;
    LuaReloader *lua_reloader;
    DbusGlue *notify_glue;
    DbusGlue *tray_glue;
    bool notify_dispatch_pending;
    bool tray_dispatch_pending;
    bool in_tray_dispatch;
    long long next_tray_housekeep;

    /* Compositor state shared by all bars (fed by watcher streams). */
    IpcMonitor *monitors;
    int monitor_count;
    int monitors_cap;
    IpcClient *clients;
    int client_count;
    int clients_cap;
    bool state_dirty;
    char keyboard_layout[64];

    /* Dynamic bars array: no fixed cap. */
    Bar **bars;
    int nbars;
    int bars_cap;

    /* Compositor watch streams and their fallback-polling state. */
    void *watch_mon;
    void *watch_cli;
    void *watch_kb;
    WatchSlot slots[WATCH_COUNT];
    bool polling;
    long long watch_retry_at;

    long long next_refresh;
    long long next_mem_log;

    int sigfd;
    bool wl_ready;

    int tick_timer;
    long long tick_deadline;

    bool reload_requested;
    bool outputs_dirty;
    bool mem_requested;
    bool running;
    char theme_choice[16];
    bool wallpaper_override;
} App;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static long long app_now(void) { return reactor_now_ms(); }

static const char *app_cfg_path(const App *a) {
    return a->config_path ? a->config_path : "";
}

/* Snapshot of the config currently in force (caller keeps the arena alive). */
static const Config *app_cfg(App *a) { return &a->config.cfg; }

static void app_publish(App *a, uint32_t topics) {
    if (a->bus) statebus_publish(a->bus, topics);
    else
        for (int i = 0; i < a->nbars; i++) bar_redraw(a->bars[i]);
}

/* Notification/tray service callbacks: publish the matching topic and let
 * each bar repaint only the widgets subscribed to it. */
static void app_outputs_changed(void *ud) {
    ((App *)ud)->outputs_dirty = true;
}

static void app_notify_changed(void *ud) { app_publish((App *)ud, STATEBUS_TOPIC_NOTIFY); }
static void app_tray_changed(void *ud) {
    App *a = ud;
    if (!a->in_tray_dispatch)
        a->tray_dispatch_pending = true;
    app_publish(a, STATEBUS_TOPIC_TRAY);
}

/* libdbus invokes these whenever incoming messages enter a connection's
 * queue (from reactor watches, timeouts, or synchronous replies), allowing
 * app_after() to skip D-Bus dispatch on unrelated wakeups without ever
 * stranding queued messages. */
static void app_notify_dbus_status(DBusConnection *conn,
                                   DBusDispatchStatus status, void *ud) {
    (void)conn;
    App *a = ud;
    if (status == DBUS_DISPATCH_DATA_REMAINS)
        a->notify_dispatch_pending = true;
}

static void app_tray_dbus_status(DBusConnection *conn,
                                 DBusDispatchStatus status, void *ud) {
    (void)conn;
    App *a = ud;
    if (status == DBUS_DISPATCH_DATA_REMAINS)
        a->tray_dispatch_pending = true;
}

/* Toasts follow the configured [toast] monitor when set; otherwise they
 * follow the focused window's monitor, then the first monitor, then the
 * compositor default output. */
static const char *toast_output_name(App *a) {
    const Config *cfg = app_cfg(a);
    if (cfg && cfg->toast.monitor[0]) return cfg->toast.monitor;
    for (int i = 0; i < a->client_count; i++)
        if (a->clients[i].is_focused && a->clients[i].monitor[0])
            return a->clients[i].monitor;
    if (a->monitor_count > 0) return a->monitors[0].name;
    return "";
}

/* ------------------------------------------------------------------ */
/* Compositor state callbacks (fed by IPC watch streams)               */
/* ------------------------------------------------------------------ */

static void app_on_monitors(const char *json, void *ud) {
    App *a = ud;
    int n = 0;
    if (backend_parse_monitors(a->backend, json, &a->monitors, &n, &a->monitors_cap)) {
        a->monitor_count = n;
        a->state_dirty = true;
        lua_widget_set_monitors(a->monitors, a->monitor_count);
        app_publish(a, STATEBUS_TOPIC_MONITORS);
    }
}

static void app_on_clients(const char *json, void *ud) {
    App *a = ud;
    int n = 0;
    if (backend_parse_clients(a->backend, json, &a->clients, &n, &a->clients_cap)) {
        a->client_count = n;
        a->state_dirty = true;
        app_publish(a, STATEBUS_TOPIC_CLIENTS);
    }
}

static void apply_state(App *a, long long now) {
    if (!a->state_dirty) return;
    a->state_dirty = false;
    for (int i = 0; i < a->nbars; i++)
        bar_apply_state(a->bars[i], a->monitors, a->monitor_count, a->clients,
                        a->client_count, now);
}

/* "watch keyboardlayout" push: {"layout":"English (US)"}. Pushed to every
 * bar's keyboard widget immediately, without waiting for interval_ms. */
static void app_on_keyboardlayout(const char *json, void *ud) {
    App *a = ud;
    char layout[64];
    if (!backend_parse_keyboardlayout(a->backend, json, layout, sizeof(layout))) return;
    snprintf(a->keyboard_layout, sizeof(a->keyboard_layout), "%s", layout);
    for (int i = 0; i < a->nbars; i++)
        bar_apply_keyboard_layout(a->bars[i], layout);
    app_publish(a, STATEBUS_TOPIC_KEYBOARD);
}

/* ------------------------------------------------------------------ */
/* IPC watch streams                                                   */
/* ------------------------------------------------------------------ */

static void app_ipc_watch_cb(void *ud, int fd, EventMask events);

static void app_open_watch(App *a, int kind) {
    static const char *const streams[WATCH_COUNT] = {
        "watch all-monitors", "watch all-clients", "watch keyboardlayout",
    };
    void **slot = kind == WATCH_MON   ? &a->watch_mon
                      : kind == WATCH_CLI ? &a->watch_cli
                                          : &a->watch_kb;
    if (*slot) return;
    if (!a->backend) return;
    void *w = backend_watch_open(a->backend, streams[kind]);
    if (!w) {
        log_warn("mbar: warning: IPC watch '%s' unavailable, "
                 "falling back to polling\n", streams[kind]);
        return;
    }
    int fd = backend_watch_fd(a->backend, w);
    a->slots[kind].app = a;
    a->slots[kind].kind = kind;
    if (!reactor_add_fd(a->reactor, fd, EV_READ, app_ipc_watch_cb,
                        &a->slots[kind])) {
        log_warn("mbar: warning: cannot poll IPC watch '%s'\n", streams[kind]);
        backend_watch_close(a->backend, w);
        return;
    }
    *slot = w;
}

static void **app_watch_slot(App *a, int kind) {
    return kind == WATCH_MON   ? &a->watch_mon
           : kind == WATCH_CLI ? &a->watch_cli
                               : &a->watch_kb;
}

static void app_ipc_watch_cb(void *ud, int fd, EventMask events) {
    WatchSlot *slot = ud;
    App *a = slot->app;
    int kind = slot->kind;
    void **wp = app_watch_slot(a, kind);
    void *w = *wp;
    if (!w) {
        reactor_del_fd(a->reactor, fd);
        return;
    }
    bool ok = true;
    if (events & EV_READ) {
        if (kind == WATCH_MON)
            ok = backend_watch_drain(a->backend, w, app_on_monitors, a);
        else if (kind == WATCH_CLI)
            ok = backend_watch_drain(a->backend, w, app_on_clients, a);
        else
            ok = backend_watch_drain(a->backend, w, app_on_keyboardlayout, a);
    }
    if (!ok || (events & (EV_HUP | EV_ERR))) {
        reactor_del_fd(a->reactor, fd);
        backend_watch_close(a->backend, w);
        *wp = NULL;
        if (kind == WATCH_KB) keyboard_watch_set_active(false);
        a->polling = true;
        a->watch_retry_at = app_now() + 2000;
    }
}

/* ------------------------------------------------------------------ */
/* Bars                                                                */
/* ------------------------------------------------------------------ */

static void app_panel_reload(void *ud) {
    App *a = ud;
    if (!a) return;
    /* Defer until app_after() so destroy_bars() never runs inside dd_button(). */
    a->reload_requested = true;
}

static const char *app_panel_theme(void *ud) {
    App *a = ud;
    if (!a) return "none";
    return a->theme_choice[0] ? a->theme_choice : theme_source();
}

static void app_panel_set_theme(void *ud, const char *theme) {
    App *a = ud;
    if (!a || !theme || !theme[0]) return;
    if (strcmp(theme, "none") != 0 && strcmp(theme, "auto") != 0 &&
        strcmp(theme, "gtk") != 0 && strcmp(theme, "qt") != 0)
        return;
    snprintf(a->theme_choice, sizeof(a->theme_choice), "%s", theme);
    theme_load(a->theme_choice);
    for (int i = 0; i < a->nbars; i++) bar_redraw(a->bars[i]);
    app_publish(a, STATEBUS_TOPIC_THEME);
}

static bool app_panel_wallpaper_enabled(void *ud) {
    App *a = ud;
    return a && wallpaper_active(a->wallpaper);
}

static void app_panel_set_wallpaper_enabled(void *ud, bool enabled) {
    App *a = ud;
    if (!a) return;
    a->wallpaper_override = true;
    wallpaper_destroy(a->wallpaper);
    a->wallpaper = NULL;
    if (enabled) {
        Config tmp = *app_cfg(a);
        tmp.wallpaper.enabled = true;
        char err[256];
        a->wallpaper = wallpaper_init(&tmp, a->wl, err, sizeof(err));
        if (!a->wallpaper)
            log_warn("mbar: wallpaper: %s\n", err);
    }
}

static const char *app_panel_config_path(void *ud) {
    App *a = ud;
    return a ? app_cfg_path(a) : "";
}

static const BarPanelOps g_panel_ops = {
    .reload = app_panel_reload,
    .theme = app_panel_theme,
    .set_theme = app_panel_set_theme,
    .wallpaper_enabled = app_panel_wallpaper_enabled,
    .set_wallpaper_enabled = app_panel_set_wallpaper_enabled,
    .config_path = app_panel_config_path,
};

static void app_add_bar(App *a, Bar *bar) {
    if (!bar) return;
    bar_set_panel_ops(bar, &g_panel_ops, a);
    if (!VEC_PUSH(a->bars, a->nbars, a->bars_cap, 8, bar)) {
        bar_destroy(bar);
        return;
    }
}

static void destroy_bars(App *a) {
    for (int i = 0; i < a->nbars; i++) bar_destroy(a->bars[i]);
    free(a->bars);
    a->bars = NULL;
    a->nbars = 0;
    a->bars_cap = 0;
}

static void create_bars(App *a) {
    const Config *cfg = app_cfg(a);
    int nout = wayland_output_count(a->wl);
    for (int b = 0; b < cfg->nbar; b++) {
        const BarCfg *bc = &cfg->bars[b];
        if (!bc->output[0] || !strcmp(bc->output, "all")) {
            for (int o = 0; o < nout; o++) {
                const WlOutputInfo *oi = wayland_output(a->wl, o);
                app_add_bar(a, bar_create(cfg, bc, oi->name, a->backend, a->wl, a->bus));
            }
            if (nout == 0)
                app_add_bar(a, bar_create(cfg, bc, "", a->backend, a->wl, a->bus));
        } else {
            bool found = false;
            for (int o = 0; o < nout; o++)
                if (!strcmp(wayland_output(a->wl, o)->name, bc->output))
                    found = true;
            if (!found)
                log_warn("mbar: bar-%d: monitor '%s' not found, "
                         "using compositor default output\n", b + 1, bc->output);
            app_add_bar(a, bar_create(cfg, bc, bc->output, a->backend, a->wl, a->bus));
        }
    }
    if (a->nbars == 0) log_warn("mbar: warning: no bars created\n");
}

/* ------------------------------------------------------------------ */
/* SIGHUP hot reload                                                   */
/* ------------------------------------------------------------------ */

static void app_notifications_sync(App *a) {
    const Config *cfg = app_cfg(a);
    if (!cfg->notifications.enabled) {
        if (a->notify) {
            DBusConnection *conn = notify_connection(a->notify);
            if (conn)
                dbus_connection_set_dispatch_status_function(conn, NULL, NULL, NULL);
            if (a->notify_glue) {
                dbus_glue_detach(a->notify_glue);
                a->notify_glue = NULL;
            }
            a->notify_dispatch_pending = false;
            notify_set_global(NULL);
            notify_destroy(a->notify);
            a->notify = NULL;
        }
        return;
    }
    if (a->notify) {
        notify_update_cfg(a->notify, &cfg->notifications);
        return;
    }
    char err[256];
    Notify *n = notify_init(&cfg->notifications, err, sizeof(err));
    if (!n) {
        log_warn("mbar: notifications: %s\n", err);
        return;
    }
    a->notify = n;
    notify_set_global(n);
    notify_set_callback(n, app_notify_changed, a);
    DBusConnection *conn = notify_connection(n);
    if (conn) {
        a->notify_glue = dbus_glue_attach(a->reactor, conn);
        if (!a->notify_glue)
            log_warn("mbar: warning: cannot attach notification D-Bus watches\n");
        dbus_connection_set_dispatch_status_function(conn,
                app_notify_dbus_status, a, NULL);
        if (dbus_connection_get_dispatch_status(conn) ==
            DBUS_DISPATCH_DATA_REMAINS)
            a->notify_dispatch_pending = true;
    }
}

static void app_toast_sync(App *a) {
    const Config *cfg = app_cfg(a);
    if (!a->notify) {
        /* No notification daemon: toasts have nothing to display. */
        if (a->toast) {
            toast_destroy(a->toast);
            a->toast = NULL;
        }
        return;
    }
    if (a->toast) {
        if (!cfg->toast.enabled) {
            toast_destroy(a->toast);
            a->toast = NULL;
        } else {
            toast_reload(a->toast, cfg);
        }
    } else if (cfg->toast.enabled && a->notify) {
        a->toast = toast_init(cfg, a->wl);
    }
}

static void app_wallpaper_reload(App *a) {
    const Config *cfg = app_cfg(a);
    wallpaper_destroy(a->wallpaper);
    char err[256];
    a->wallpaper = wallpaper_init(cfg, a->wl, err, sizeof(err));
    if (!a->wallpaper && cfg->wallpaper.enabled)
        log_warn("mbar: wallpaper: %s\n", err);
}

static void app_lua_reload_cb(void *ud, const char *modname) {
    (void)ud;
    int n = lua_widget_reload_module(modname);
    if (modname && modname[0])
        log_info("[lua-reload] reloaded module '%s' (%d widget%s)",
                 modname, n, n == 1 ? "" : "s");
    else
        log_info("[lua-reload] reloaded all Lua modules (%d widget%s)",
                 n, n == 1 ? "" : "s");
}

static void app_lua_reloader_sync(App *a) {
    const Config *cfg = app_cfg(a);
    if (!cfg->lua_hot_reload) {
        if (a->lua_reloader) {
            lua_reload_destroy(a->lua_reloader);
            a->lua_reloader = NULL;
        }
        return;
    }
    if (a->lua_reloader) {
        lua_reload_set_dir(a->lua_reloader, cfg->lua_dir);
    } else {
        a->lua_reloader = lua_reload_create(a->reactor, cfg->lua_dir,
                                            app_lua_reload_cb, a);
    }
}

static bool app_ctl_command(void *ud, const char *cmd, char *out,
                            size_t out_cap) {
    App *a = ud;
    if (!a || !cmd || !cmd[0]) {
        snprintf(out, out_cap, "empty command");
        return false;
    }
    /* Skip leading whitespace. */
    while (*cmd == ' ' || *cmd == '\t') cmd++;

    if (strcmp(cmd, "status") == 0) {
        bool dnd = a->notify ? notify_get_dnd(a->notify) : false;
        const char *th = a->theme_choice[0] ? a->theme_choice : theme_source();
        snprintf(out, out_cap,
                 "version=%s bars=%d outputs=%d dnd=%s theme=%s lua_kb=%ld",
                 MBAR_VERSION, a->nbars,
                 a->wl ? wayland_output_count(a->wl) : 0,
                 dnd ? "on" : "off", th ? th : "none",
                 lua_widget_memory_kb());
        return true;
    }

    if (strcmp(cmd, "reload") == 0) {
        a->reload_requested = true;
        snprintf(out, out_cap, "reloading");
        return true;
    }

    if (strcmp(cmd, "reload-lua") == 0 ||
        strncmp(cmd, "reload-lua ", 11) == 0) {
        const char *arg = (cmd[10] == ' ') ? cmd + 11 : NULL;
        while (arg && (*arg == ' ' || *arg == '\t')) arg++;
        if (arg && !*arg) arg = NULL;
        int n = lua_widget_reload_module(arg);
        snprintf(out, out_cap, "reloaded=%d", n);
        return true;
    }

    if (strncmp(cmd, "bar ", 4) == 0) {
        const char *p = cmd + 4;
        while (*p == ' ' || *p == '\t') p++;
        char action[16] = {0};
        char output[64] = {0};
        int ntok = sscanf(p, "%15s %63s", action, output);
        if (ntok < 1 || (strcmp(action, "show") != 0 &&
                         strcmp(action, "hide") != 0 &&
                         strcmp(action, "toggle") != 0)) {
            snprintf(out, out_cap, "usage: bar show|hide|toggle [output]");
            return false;
        }
        int matched = 0;
        bool last_hidden = false;
        for (int i = 0; i < a->nbars; i++) {
            Bar *b = a->bars[i];
            if (output[0] && strcmp(bar_output_name(b), output) != 0)
                continue;
            bool next = strcmp(action, "hide") == 0 ? true
                      : strcmp(action, "show") == 0 ? false
                      : !bar_is_hidden(b);
            bar_set_hidden(b, next);
            last_hidden = next;
            matched++;
        }
        if (matched == 0) {
            snprintf(out, out_cap, "no matching bar");
            return false;
        }
        snprintf(out, out_cap, "bars=%d hidden=%d", matched,
                 last_hidden ? 1 : 0);
        return true;
    }

    if (strcmp(cmd, "dnd") == 0 || strncmp(cmd, "dnd ", 4) == 0) {
        if (!a->notify) {
            snprintf(out, out_cap, "notifications disabled");
            return false;
        }
        const char *p = (cmd[3] == ' ') ? cmd + 4 : "";
        while (*p == ' ' || *p == '\t') p++;
        bool dnd = notify_get_dnd(a->notify);
        if (!*p || strcmp(p, "status") == 0) {
            /* query only */
        } else if (strcmp(p, "on") == 0) {
            notify_set_dnd(a->notify, true);
            dnd = true;
        } else if (strcmp(p, "off") == 0) {
            notify_set_dnd(a->notify, false);
            dnd = false;
        } else if (strcmp(p, "toggle") == 0) {
            dnd = notify_toggle_dnd(a->notify);
        } else {
            snprintf(out, out_cap, "usage: dnd on|off|toggle");
            return false;
        }
        app_publish(a, STATEBUS_TOPIC_NOTIFY);
        snprintf(out, out_cap, "dnd=%s", dnd ? "on" : "off");
        return true;
    }

    if (strncmp(cmd, "publish ", 8) == 0) {
        const char *p = cmd + 8;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) {
            snprintf(out, out_cap, "usage: publish <topic> [payload]");
            return false;
        }
        char topic[128];
        size_t ti = 0;
        while (*p && *p != ' ' && *p != '\t' && ti + 1 < sizeof(topic))
            topic[ti++] = *p++;
        topic[ti] = '\0';
        while (*p == ' ' || *p == '\t') p++;
        int n = lua_widget_publish(topic, p);
        snprintf(out, out_cap, "topic=%s delivered=%d", topic, n);
        return true;
    }

    if (strcmp(cmd, "quit") == 0) {
        a->running = false;
        reactor_stop(a->reactor);
        snprintf(out, out_cap, "quitting");
        return true;
    }

    snprintf(out, out_cap, "unknown command: %s", cmd);
    return false;
}

static void app_reload(App *a) {
    ConfigArena newcfg;
    char err[512];
    config_arena_init(&newcfg);
    if (!config_load(&newcfg, app_cfg_path(a), err, sizeof(err))) {
        log_warn("mbar: reload: %s (keeping current config)\n", err);
        if (a->notify) {
            const char *cfg_path = app_cfg_path(a);
            char body[768];
            snprintf(body, sizeof(body), "%s: %s (keeping previous config)",
                     cfg_path ? cfg_path : "config.toml", err);
            notify_push_local(a->notify, "mbar", "Config reload failed",
                              body, 2, 8000);
            if (a->toast)
                toast_sync(a->toast, app_now());
        }
        config_arena_destroy(&newcfg);
        return;
    }
    long long now = app_now();
    unsigned diff = config_diff(app_cfg(a), &newcfg.cfg);

    /* Bars and Lua widgets hold pointers into the config arena being
     * replaced: tear them down first, then swap the arena. */
    destroy_bars(a);
    lua_widget_shutdown();
    lua_widget_set_bus(a->bus);
    lua_widget_set_monitors(a->monitors, a->monitor_count);
    ConfigArena old = a->config;
    a->config = newcfg;
    config_arena_destroy(&old);
    const Config *cfg = app_cfg(a);

    icon_set_path(cfg->icons_path);
    snprintf(a->theme_choice, sizeof(a->theme_choice), "%s",
             cfg->theme[0] ? cfg->theme : "none");
    theme_load(cfg->theme);
    create_bars(a);
    if (a->keyboard_layout[0])
        for (int i = 0; i < a->nbars; i++)
            bar_apply_keyboard_layout(a->bars[i], a->keyboard_layout);
    a->state_dirty = true;
    apply_state(a, now);
    for (int i = 0; i < a->nbars; i++) bar_refresh(a->bars[i], now);
    app_publish(a, STATEBUS_TOPIC_MONITORS | STATEBUS_TOPIC_CLIENTS |
                   STATEBUS_TOPIC_KEYBOARD | STATEBUS_TOPIC_TRAY |
                   STATEBUS_TOPIC_NOTIFY);
    a->next_refresh = now + cfg->refresh_interval_ms;

    /* Services that keep their own config copies or can be updated in place:
     * notification history and tray items survive an unrelated reload. */
    if (diff & CONFIG_DIFF_NOTIFICATIONS) app_notifications_sync(a);
    app_toast_sync(a);
    if ((diff & CONFIG_DIFF_WALLPAPER) || a->wallpaper_override) {
        a->wallpaper_override = false;
        app_wallpaper_reload(a);
    }
    app_lua_reloader_sync(a);

    log_info("[reload] configuration and Lua modules reloaded (SIGHUP)");
    if (!log_enabled())
        fprintf(stderr, "mbar: reloaded config and Lua modules\n");
}

/* ------------------------------------------------------------------ */
/* Reactor hooks                                                       */
/* ------------------------------------------------------------------ */

static int app_prepare(void *ud) {
    App *a = ud;
    /* Register as the Wayland reader before poll(); a blocking poll() must
     * never sit between prepare_read and read_events or the compositor
     * connection stalls. */
    if (!wayland_prepare_read(a->wl)) {
        log_warn("mbar: compositor connection lost (prepare)\n");
        wayland_log_error(a->wl);
        return 0;
    }
    a->wl_ready = true;
    return 1;
}

static void app_cancel(void *ud) {
    App *a = ud;
    if (a->wl_ready) {
        wayland_cancel_read(a->wl);
        a->wl_ready = false;
    }
}

static void app_on_tick(void *ud, int timer_id) {
    App *a = ud;
    (void)timer_id;
    a->tick_timer = 0;
    a->tick_deadline = 0;
}

static void app_schedule_tick(App *a, long long now) {
    /* Only fall back to a 4 Hz poll when a D-Bus connection lacks reactor glue. */
    long long target = 0;
    if ((a->notify && !a->notify_glue) || (tray_active() && !a->tray_glue))
        target = now + 250;
#define CONSIDER(d)                                                            \
    do {                                                                       \
        long long d_ = (d);                                                    \
        if (d_ > 0 && (!target || d_ < target)) target = d_;                   \
    } while (0)
    if (a->backend && a->polling) {
        CONSIDER(a->next_refresh);
        if (!a->watch_mon || !a->watch_cli || !a->watch_kb)
            CONSIDER(a->watch_retry_at);
    }
    for (int i = 0; i < a->nbars; i++)
        CONSIDER(bar_next_deadline(a->bars[i], now));
    CONSIDER(wallpaper_next_deadline(a->wallpaper, now));
    if (a->toast) CONSIDER(toast_next_deadline(a->toast));
    if (a->notify) CONSIDER(notify_next_deadline(a->notify));
    if ((a->notify && a->notify_dispatch_pending) ||
        (tray_active() && a->tray_dispatch_pending))
        CONSIDER(now);
    if (log_enabled()) CONSIDER(a->next_mem_log);
#undef CONSIDER

    if (target == 0) {
        if (a->tick_timer) {
            reactor_cancel_timer(a->reactor, a->tick_timer);
            a->tick_timer = 0;
            a->tick_deadline = 0;
        }
        return;
    }
    if (a->tick_timer && a->tick_deadline == target) return;
    if (a->tick_timer) {
        reactor_cancel_timer(a->reactor, a->tick_timer);
        a->tick_timer = 0;
    }
    long long delay = target - now;
    if (delay < 0) delay = 0;
    a->tick_deadline = target;
    a->tick_timer = reactor_add_timer(a->reactor, delay, false, app_on_tick, a);
}

static int app_extra_fill(void *ud, struct pollfd *fds, int start, int max) {
    App *a = ud;
    int n = lua_widget_watch_fds(fds, start, max);
    if (n < max) n += art_cache_poll_fds(fds, start + n, max - n);
    if (n < max && a)
        n += wallpaper_poll_fds(a->wallpaper, fds, start + n, max - n);
    return n;
}

static void app_extra_handle(void *ud, int fd, short revents) {
    App *a = ud;
    if (revents & (POLLIN | POLLHUP | POLLERR)) {
        if (!art_cache_handle_fd(fd, revents))
            lua_widget_watch_handle(fd, revents);
        if (a) wallpaper_handle_fd(a->wallpaper, fd, revents);
    }
}

static void app_after(void *ud) {
    App *a = ud;
    long long now = app_now();

    /* No Wayland event this iteration: cancel the read registration so the
     * next prepare_read() can register again cleanly. */
    if (a->wl_ready) {
        wayland_cancel_read(a->wl);
        a->wl_ready = false;
    }

    if (a->reload_requested) {
        a->reload_requested = false;
        app_reload(a);
        now = app_now();
    }
    if (a->outputs_dirty) {
        a->outputs_dirty = false;
        destroy_bars(a);
        create_bars(a);
        if (a->keyboard_layout[0])
            for (int i = 0; i < a->nbars; i++)
                bar_apply_keyboard_layout(a->bars[i], a->keyboard_layout);
        a->state_dirty = true;
        apply_state(a, now);
        for (int i = 0; i < a->nbars; i++) bar_refresh(a->bars[i], now);
        app_publish(a, STATEBUS_TOPIC_MONITORS | STATEBUS_TOPIC_CLIENTS |
                       STATEBUS_TOPIC_KEYBOARD | STATEBUS_TOPIC_TRAY |
                       STATEBUS_TOPIC_NOTIFY);
        now = app_now();
    }

    /* Dispatch D-Bus connections only when their watches/timeouts/hooks
     * reported pending data, when libdbus still holds queued messages, when
     * fallback polling is active (no DbusGlue), or when tray periodic
     * housekeeping (liveness sweep / bus scan) is due. */
    if (a->notify) {
        DBusConnection *conn = notify_connection(a->notify);
        bool pending = !a->notify_glue || a->notify_dispatch_pending ||
                       (conn && dbus_connection_get_dispatch_status(conn) ==
                                DBUS_DISPATCH_DATA_REMAINS);
        if (pending) {
            a->notify_dispatch_pending = false;
            if (!a->notify_glue) {
                notify_dispatch(a->notify);
            } else {
                while (conn &&
                       dbus_connection_get_dispatch_status(conn) ==
                       DBUS_DISPATCH_DATA_REMAINS) {
                    if (dbus_connection_dispatch(conn) !=
                        DBUS_DISPATCH_DATA_REMAINS)
                        break;
                }
            }
        }
    }
    if (tray_active()) {
        DBusConnection *conn = tray_connection();
        bool due = (now >= a->next_tray_housekeep);
        bool pending = !a->tray_glue || a->tray_dispatch_pending || due ||
                       (conn && dbus_connection_get_dispatch_status(conn) ==
                                DBUS_DISPATCH_DATA_REMAINS);
        if (pending) {
            a->tray_dispatch_pending = false;
            if (due) a->next_tray_housekeep = now + 1000;
            a->in_tray_dispatch = true;
            tray_dispatch();
            a->in_tray_dispatch = false;
            bool drained = false;
            while (conn &&
                   dbus_connection_get_dispatch_status(conn) ==
                   DBUS_DISPATCH_DATA_REMAINS) {
                drained = true;
                if (dbus_connection_dispatch(conn) != DBUS_DISPATCH_DATA_REMAINS)
                    break;
            }
            if (drained) {
                a->tray_dispatch_pending = false;
                a->in_tray_dispatch = true;
                tray_dispatch();
                a->in_tray_dispatch = false;
            } else {
                a->tray_dispatch_pending =
                    conn && dbus_connection_get_dispatch_status(conn) ==
                            DBUS_DISPATCH_DATA_REMAINS;
            }
        }
    }

    if (a->mem_requested) {
        log_mem("signal");
        log_info("[cache] icons=%d lua=%ld kB", icon_cache_count(),
                 lua_widget_memory_kb());
        a->mem_requested = false;
    }
    if (log_enabled() && now >= a->next_mem_log) {
        log_mem("periodic");
        log_info("[cache] icons=%d lua=%ld kB", icon_cache_count(),
                 lua_widget_memory_kb());
        a->next_mem_log = now + 30LL * 60LL * 1000LL;
    }

    const Config *cfg = app_cfg(a);
    if (a->backend && a->polling) {
        if (now >= a->next_refresh) {
            for (int i = 0; i < a->nbars; i++)
                bar_refresh(a->bars[i], now);
            a->next_refresh = now + cfg->refresh_interval_ms;
        }
        if ((!a->watch_mon || !a->watch_cli || !a->watch_kb) &&
            now >= a->watch_retry_at) {
            if (!a->watch_mon) app_open_watch(a, WATCH_MON);
            if (!a->watch_cli) app_open_watch(a, WATCH_CLI);
            if (!a->watch_kb) app_open_watch(a, WATCH_KB);
            keyboard_watch_set_active(a->watch_kb != NULL);
            a->watch_retry_at = now + 2000;
            a->polling = (a->watch_mon == NULL || a->watch_cli == NULL ||
                          a->watch_kb == NULL);
        }
    }

    apply_state(a, now);
    for (int i = 0; i < a->nbars; i++) {
        bar_tick(a->bars[i], now);
        bar_render_if_dirty(a->bars[i]);
    }
    wallpaper_tick(a->wallpaper, now);
    if (a->notify) notify_tick(a->notify, now);
    if (a->toast) {
        toast_set_output(a->toast, toast_output_name(a));
        toast_sync(a->toast, now);
    }

    app_schedule_tick(a, now);
}

static void app_wl_cb(void *ud, int fd, EventMask events) {
    App *a = ud;
    (void)fd;
    if (events & EV_READ) {
        /* An event arrived: the read registration was consumed by libwayland. */
        a->wl_ready = false;
        if (!wayland_read_events(a->wl)) {
            log_warn("mbar: compositor connection lost (read)\n");
            wayland_log_error(a->wl);
            reactor_stop(a->reactor);
        }
        return;
    }
    if (events & (EV_HUP | EV_ERR)) {
        if (a->wl_ready) {
            wayland_cancel_read(a->wl);
            a->wl_ready = false;
        }
        log_warn("mbar: compositor connection lost (hup)\n");
        wayland_log_error(a->wl);
        reactor_stop(a->reactor);
    }
}

static void app_signal_cb(void *ud, int fd, EventMask events) {
    App *a = ud;
    if (!(events & EV_READ)) return;
    for (;;) {
        struct signalfd_siginfo si;
        ssize_t n = read(fd, &si, sizeof(si));
        if (n != (ssize_t)sizeof(si)) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        switch (si.ssi_signo) {
        case SIGINT:
        case SIGTERM:
            a->running = false;
            reactor_stop(a->reactor);
            break;
        case SIGUSR1:
            a->mem_requested = true;
            break;
        case SIGHUP:
            a->reload_requested = true;
            break;
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Startup / shutdown                                                  */
/* ------------------------------------------------------------------ */

static void app_cleanup(App *a) {
    if (a->tick_timer) {
        reactor_cancel_timer(a->reactor, a->tick_timer);
        a->tick_timer = 0;
    }
    if (a->ctl) {
        ctl_server_destroy(a->ctl);
        a->ctl = NULL;
    }
    if (a->lua_reloader) {
        lua_reload_destroy(a->lua_reloader);
        a->lua_reloader = NULL;
    }
    /* Remove reactor watches for IPC watches before closing them. */
    void **slots[WATCH_COUNT] = {&a->watch_mon, &a->watch_cli, &a->watch_kb};
    for (int i = 0; i < WATCH_COUNT; i++) {
        if (!*slots[i]) continue;
        int fd = backend_watch_fd(a->backend, *slots[i]);
        if (fd >= 0) reactor_del_fd(a->reactor, fd);
        backend_watch_close(a->backend, *slots[i]);
        *slots[i] = NULL;
    }
    /* D-Bus glue must be detached before their connections die. */
    if (a->notify) {
        DBusConnection *conn = notify_connection(a->notify);
        if (conn)
            dbus_connection_set_dispatch_status_function(conn, NULL, NULL, NULL);
    }
    if (tray_active()) {
        DBusConnection *conn = tray_connection();
        if (conn)
            dbus_connection_set_dispatch_status_function(conn, NULL, NULL, NULL);
    }
    if (a->notify_glue) {
        dbus_glue_detach(a->notify_glue);
        a->notify_glue = NULL;
    }
    if (a->tray_glue) {
        dbus_glue_detach(a->tray_glue);
        a->tray_glue = NULL;
    }
    if (log_enabled()) log_mem("shutdown");
    destroy_bars(a);
    if (a->bus) {
        statebus_destroy(a->bus);
        a->bus = NULL;
    }
    wallpaper_destroy(a->wallpaper);
    toast_destroy(a->toast);
    if (a->notify) {
        notify_set_global(NULL);
        notify_destroy(a->notify);
    }
    tray_shutdown();
    lua_widget_set_monitors(NULL, 0);
    lua_widget_shutdown();
    art_cache_shutdown();
    compositor_backend_destroy(a->backend);
    a->backend = NULL;
    capture_set_wayland(NULL);
    capture_set_reactor(NULL);
    wayland_destroy(a->wl);
    if (a->reactor) reactor_destroy(a->reactor);
    if (a->sigfd >= 0) close(a->sigfd);
    free(a->monitors);
    free(a->clients);
    config_arena_destroy(&a->config);
}

int app_run(ConfigArena *config, const char *config_path,
            const char *ctl_socket) {
    App a;
    memset(&a, 0, sizeof(a));
    a.config = *config;
    memset(config, 0, sizeof(*config));
    a.config_path = config_path;
    snprintf(a.theme_choice, sizeof(a.theme_choice), "%s",
             app_cfg(&a)->theme[0] ? app_cfg(&a)->theme : "none");
    a.sigfd = -1;
    a.running = true;

    a.reactor = reactor_new();
    if (!a.reactor) {
        log_warn("mbar: out of memory\n");
        config_arena_destroy(&a.config);
        return 1;
    }
    capture_set_reactor(a.reactor);

    /* Signals are consumed through a signalfd on the same poll loop as all
     * other I/O. Block them here; fork()ed Lua children reset their mask. */
    sigset_t mask, old_mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGUSR1);
    sigaddset(&mask, SIGHUP);
    bool masked = (sigprocmask(SIG_BLOCK, &mask, &old_mask) == 0);
    if (!masked)
        log_warn("mbar: warning: sigprocmask: %s\n", strerror(errno));
    signal(SIGCHLD, SIG_IGN);
    a.sigfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    bool sig_ok = false;
    if (a.sigfd >= 0) {
        sig_ok = reactor_add_fd(a.reactor, a.sigfd, EV_READ, app_signal_cb, &a);
        if (!sig_ok) {
            log_warn("mbar: warning: cannot poll signal fd\n");
            close(a.sigfd);
            a.sigfd = -1;
        }
    } else {
        log_warn("mbar: warning: signalfd: %s\n", strerror(errno));
    }
    if (!sig_ok && masked)
        sigprocmask(SIG_SETMASK, &old_mask, NULL);

    if (log_enabled())
        log_info("[startup] mbar %s starting (log opened)", MBAR_VERSION);

    char err[512];
    a.wl = wayland_init(err, sizeof(err));
    if (!a.wl) {
        log_warn("mbar: %s\n", err);
        app_cleanup(&a);
        return 1;
    }
    capture_set_wayland(a.wl);
    a.backend = mango_backend_create(err, sizeof(err));
    if (!a.backend)
        log_info("mbar: MangoWM IPC socket not found (%s); running in "
                 "generic wlr-layer-shell mode (use lua:ipc_* widgets for "
                 "workspaces/taskbar)", err);

    /* Lua state is created lazily by the first lua:<name> widget. */
    lua_widget_set_backend(a.backend);

    a.bus = statebus_new();
    if (!a.bus)
        log_warn("mbar: warning: cannot create state bus; bars will redraw fully\n");
    lua_widget_set_bus(a.bus);
    create_bars(&a);
    wayland_set_outputs_callback(a.wl, app_outputs_changed, &a);

    a.notify = notify_init(&app_cfg(&a)->notifications, err, sizeof(err));
    if (a.notify) {
        notify_set_global(a.notify);
        notify_set_callback(a.notify, app_notify_changed, &a);
    } else if (app_cfg(&a)->notifications.enabled) {
        log_warn("mbar: notifications: %s\n", err);
    }

    a.toast = (a.notify && app_cfg(&a)->toast.enabled)
                  ? toast_init(app_cfg(&a), a.wl)
                  : NULL;

    int tray = tray_init(err, sizeof(err));
    if (tray >= 0)
        tray_set_callback(app_tray_changed, &a);
    else
        log_warn("mbar: tray: %s\n", err);

    a.wallpaper = wallpaper_init(app_cfg(&a), a.wl, err, sizeof(err));
    if (!a.wallpaper && app_cfg(&a)->wallpaper.enabled)
        log_warn("mbar: wallpaper: %s\n", err);

    /* Wayland events run on the reactor. */
    int wl_fd = wayland_fd(a.wl);
    if (wl_fd >= 0 &&
        !reactor_add_fd(a.reactor, wl_fd, EV_READ, app_wl_cb, &a))
        log_warn("mbar: warning: cannot poll compositor fd\n");

    /* D-Bus watch/timeout dispatch is bridged onto the reactor for both
     * connections; dispatch status hooks ensure queued messages never stall
     * without unconditionally polling D-Bus on unrelated wakeups. */
    if (a.notify) {
        DBusConnection *conn = notify_connection(a.notify);
        if (conn) {
            a.notify_glue = dbus_glue_attach(a.reactor, conn);
            if (!a.notify_glue)
                log_warn("mbar: warning: cannot attach notification "
                         "D-Bus watches\n");
            dbus_connection_set_dispatch_status_function(conn,
                    app_notify_dbus_status, &a, NULL);
            if (dbus_connection_get_dispatch_status(conn) ==
                DBUS_DISPATCH_DATA_REMAINS)
                a.notify_dispatch_pending = true;
        }
    }
    if (tray_active()) {
        DBusConnection *conn = tray_connection();
        if (conn) {
            a.tray_glue = dbus_glue_attach(a.reactor, conn);
            if (!a.tray_glue)
                log_warn("mbar: warning: cannot attach tray D-Bus watches\n");
            dbus_connection_set_dispatch_status_function(conn,
                    app_tray_dbus_status, &a, NULL);
            if (dbus_connection_get_dispatch_status(conn) ==
                DBUS_DISPATCH_DATA_REMAINS)
                a.tray_dispatch_pending = true;
        }
        a.next_tray_housekeep = app_now() + 1000;
    }

    reactor_set_prepare(a.reactor, app_prepare, &a);
    reactor_set_after(a.reactor, app_after, &a);
    reactor_set_cancel(a.reactor, app_cancel, &a);
    reactor_set_extra_fds(a.reactor, app_extra_fill, app_extra_handle, &a);

    CtlCallbacks ctl_cb = { .on_command = app_ctl_command };
    a.ctl = ctl_server_create(a.reactor, ctl_socket, &ctl_cb, &a);
    app_lua_reloader_sync(&a);

    long long now = app_now();
    /* One synchronous snapshot so the first frame is correct, then the watch
     * streams keep the state fresh on every compositor change. */
    for (int i = 0; i < a.nbars; i++) bar_refresh(a.bars[i], now);

    if (a.backend) {
        a.polling = true;
        app_open_watch(&a, WATCH_MON);
        app_open_watch(&a, WATCH_CLI);
        app_open_watch(&a, WATCH_KB);
        keyboard_watch_set_active(a.watch_kb != NULL);
        a.polling = (a.watch_mon == NULL || a.watch_cli == NULL ||
                     a.watch_kb == NULL);
    } else {
        keyboard_watch_set_active(false);
        a.polling = false;
    }
    a.watch_retry_at = 0;
    a.next_refresh = now + app_cfg(&a)->refresh_interval_ms;
    a.next_mem_log = now + 30LL * 60LL * 1000LL;

    app_schedule_tick(&a, now);
    (void)reactor_run(a.reactor);

    app_cleanup(&a);
    return 0;
}
