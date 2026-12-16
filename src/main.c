/* main.c — mbar: bars, wallpaper, tray and notifications. */

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bar.h"
#include "config.h"
#include "icon.h"
#include "ipc.h"
#include "log.h"
#include "lua_widget.h"
#include "notify.h"
#include "toast.h"
#include "render.h"
#include "theme.h"
#include "tray.h"
#include "wallpaper.h"
#include "wayland.h"
#include "widgets/keyboard.h"

#define VERSION "0.6.1"
#define MAX_PANEL_BARS 64

static volatile sig_atomic_t running = 1;
static volatile sig_atomic_t g_mem_requested = 0;

struct Ctx {
    Bar *bars[MAX_PANEL_BARS];
    int nbars;
};

static void on_signal(int sig) {
    (void)sig;
    running = 0;
}

/* SIGUSR1: request an on-demand memory report from the main loop. */
static void on_sigusr1(int sig) {
    (void)sig;
    g_mem_requested = 1;
}

/* ------------------------------------------------------------------ */
/* Compositor state shared by all bars (fed by IPC watch streams)      */
/* ------------------------------------------------------------------ */

static IpcMonitor g_monitors[8];
static int g_monitor_count;
static IpcClient g_clients[64];
static int g_client_count;
static bool g_state_dirty;

static void on_monitors(const char *json, void *ud) {
    (void)ud;
    int n = 0;
    if (ipc_parse_monitors(json, g_monitors, 8, &n)) {
        g_monitor_count = n;
        g_state_dirty = true;
    }
}

static void on_clients(const char *json, void *ud) {
    (void)ud;
    int n = 0;
    if (ipc_parse_clients(json, g_clients, 64, &n)) {
        g_client_count = n;
        g_state_dirty = true;
    }
}

static void apply_state(struct Ctx *ctx, long long now) {
    if (!g_state_dirty) return;
    g_state_dirty = false;
    for (int i = 0; i < ctx->nbars; i++)
        bar_apply_state(ctx->bars[i], g_monitors, g_monitor_count, g_clients,
                        g_client_count, now);
}

/* "watch keyboardlayout" push: {"layout":"English (US)"}. Pushed to every
 * bar's keyboard widget immediately, without waiting for interval_ms. */
static void on_keyboardlayout(const char *json, void *ud) {
    struct Ctx *ctx = ud;
    char layout[64];
    if (!ipc_parse_keyboardlayout(json, layout, sizeof(layout))) return;
    for (int i = 0; i < ctx->nbars; i++)
        bar_apply_keyboard_layout(ctx->bars[i], layout);
}

/* Toasts follow the configured [toast] monitor when set; otherwise they
 * follow the focused window's monitor, then the first monitor, then the
 * compositor default output. */
static const char *toast_output_name(const Config *cfg) {
    if (cfg && cfg->toast.monitor[0]) return cfg->toast.monitor;
    for (int i = 0; i < g_client_count; i++)
        if (g_clients[i].is_focused && g_clients[i].monitor[0])
            return g_clients[i].monitor;
    if (g_monitor_count > 0) return g_monitors[0].name;
    return "";
}

static void redraw_all(void *ud) {
    struct Ctx *ctx = ud;
    for (int i = 0; i < ctx->nbars; i++) bar_request_redraw(ctx->bars[i]);
}

/* Try to open the non-blocking IPC watch streams. */
static IpcWatch *watch_open(const char *stream) {
    IpcWatch *w = ipc_watch_new(stream);
    if (!w)
        log_warn("mbar: warning: IPC watch '%s' unavailable, "
                 "falling back to polling\n", stream);
    return w;
}

static void usage(const char *argv0) {
    printf("usage: %s [-c config.toml] [-p] [--log file]\n", argv0);
    printf("  -c FILE   path to configuration (default: $XDG_CONFIG_HOME/mbar/config.toml)\n");
    printf("  -p        validate configuration and exit\n");
    printf("  -v        print version\n");
    printf("  --log FILE   write warnings and memory reports to FILE\n");
}

static const char *default_config(void) {
    static char path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0])
        snprintf(path, sizeof(path), "%s/mbar/config.toml", xdg);
    else
        snprintf(path, sizeof(path), "%s/.config/mbar/config.toml",
                 getenv("HOME") ? getenv("HOME") : ".");
    return path;
}

int main(int argc, char **argv) {
    const char *config_path = NULL;
    const char *log_path = NULL;
    bool check_only = false;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) config_path = argv[++i];
        else if (!strcmp(argv[i], "-p")) check_only = true;
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) log_path = argv[++i];
        else if (!strncmp(argv[i], "--log=", 6)) log_path = argv[i] + 6;
        else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) {
            printf("mbar %s\n", VERSION);
            return 0;
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(argv[0]);
            return 0;
        } else {
            log_warn("mbar: unknown argument '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }
    if (!config_path) config_path = default_config();

    /* Open the log file early so config errors are logged too. */
    if (log_path) log_open(log_path);

    ConfigStore store;
    Config cfg;
    char err[512];
    if (!config_load(&store, config_path, err, sizeof(err))) {
        log_warn("mbar: %s\n", err);
        return 1;
    }
    cfg = store.cfg;
    icon_set_path(cfg.icons_path);
    theme_load(cfg.theme);
    if (check_only) {
        if (!config_validate(&cfg, err, sizeof(err))) {
            log_warn("mbar: %s\n", err);
            return 1;
        }
        printf("config ok: %s\n", config_path);
        return 0;
    }

    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGCHLD, SIG_IGN);
    signal(SIGUSR1, on_sigusr1);

    if (log_enabled())
        log_info("[startup] mbar %s starting (log opened)", VERSION);

    Wl *wl = wayland_init(err, sizeof(err));
    if (!wl) {
        log_warn("mbar: %s\n", err);
        return 1;
    }
    Ipc *ipc = ipc_new();
    if (!ipc)
        log_warn("mbar: warning: mango IPC unavailable, "
                        "widgets will show no window state\n");

    /* Lua state is created lazily by the first lua:<name> widget. */
    lua_widget_set_ipc(ipc);

    struct Ctx ctx = {0};
    int nout = wayland_output_count(wl);
    for (int b = 0; b < cfg.nbar; b++) {
        const BarCfg *bc = &cfg.bars[b];
        if (!bc->output[0] || !strcmp(bc->output, "all")) {
            for (int o = 0; o < nout && ctx.nbars < MAX_PANEL_BARS; o++) {
                const WlOutputInfo *oi = wayland_output(wl, o);
                Bar *bar = bar_create(&cfg, bc, oi->name, ipc, wl);
                if (bar) ctx.bars[ctx.nbars++] = bar;
            }
            if (nout == 0) {
                Bar *bar = bar_create(&cfg, bc, "", ipc, wl);
                if (bar) ctx.bars[ctx.nbars++] = bar;
            }
        } else {
            bool found = false;
            for (int o = 0; o < nout; o++)
                if (!strcmp(wayland_output(wl, o)->name, bc->output)) found = true;
            if (!found)
                log_warn("mbar: bar-%d: monitor '%s' not found, "
                                "using compositor default output\n", b + 1, bc->output);
            if (ctx.nbars < MAX_PANEL_BARS) {
                Bar *bar = bar_create(&cfg, bc, bc->output[0] ? bc->output : "", ipc, wl);
                if (bar) ctx.bars[ctx.nbars++] = bar;
            }
        }
    }
    if (ctx.nbars == 0)
        log_warn("mbar: warning: no bars created\n");

    Notify *notify = notify_init(&cfg.notifications, err, sizeof(err));
    if (notify) {
        notify_set_global(notify);
        notify_set_callback(notify, redraw_all, &ctx);
    } else if (cfg.notifications.enabled) {
        log_warn("mbar: notifications: %s\n", err);
    }

    Toast *toast = (notify && cfg.toast.enabled) ? toast_init(&cfg, wl) : NULL;

    int tray = tray_init(err, sizeof(err));
    if (tray >= 0)
        tray_set_callback(redraw_all, &ctx);
    else
        log_warn("mbar: tray: %s\n", err);

    Wallpaper *wp = wallpaper_init(&cfg, wl, err, sizeof(err));
    if (!wp && cfg.wallpaper.enabled)
        log_warn("mbar: wallpaper: %s\n", err);

    long long now = render_now_ms();
    /* One synchronous snapshot so the first frame is correct, then the watch
     * streams keep the state fresh on every compositor change. */
    for (int i = 0; i < ctx.nbars; i++) bar_refresh(ctx.bars[i], now);

    IpcWatch *watch_mon = ipc ? watch_open("watch all-monitors") : NULL;
    IpcWatch *watch_cli = ipc ? watch_open("watch all-clients") : NULL;
    IpcWatch *watch_kb = ipc ? watch_open("watch keyboardlayout") : NULL;
    /* The keyboard widget polls only while its watch stream is unavailable. */
    keyboard_watch_set_active(watch_kb != NULL);
    long long watch_retry_at = 0;
    bool polling = (watch_mon == NULL || watch_cli == NULL || watch_kb == NULL);
    long long next_refresh = now + cfg.refresh_interval_ms;
    long long next_mem_log = now + 30LL * 60LL * 1000LL;

    int wl_fd = wayland_fd(wl);
    int ndbus_fd = notify ? notify_fd(notify) : -1;
    int tdbus_fd = tray >= 0 ? tray_fd() : -1;

    while (running) {
        /* Register as the Wayland reader before poll(); a blocking poll() must
         * never sit between prepare_read and read_events or the compositor
         * connection stalls. */
        if (!wayland_prepare_read(wl)) {
            log_warn("mbar: compositor connection lost (prepare)\n");
            wayland_log_error(wl);
            break;
        }
        now = render_now_ms();
        long long deadline = polling ? next_refresh : 0;
        for (int i = 0; i < ctx.nbars; i++) {
            long long d = bar_next_deadline(ctx.bars[i], now);
            if (d && (!deadline || d < deadline)) deadline = d;
        }
        long long wd = wallpaper_next_deadline(wp, now);
        if (wd && (!deadline || wd < deadline)) deadline = wd;
        long long nd = notify ? notify_next_deadline(notify) : 0;
        if (nd && (!deadline || nd < deadline)) deadline = nd;

        int timeout = 250;
        if (deadline) {
            long long ms = deadline - now;
            if (ms < 0) ms = 0;
            if (ms < timeout) timeout = (int)ms;
        }
        /* Also wake up in time for the periodic memory report. */
        if (log_enabled()) {
            long long ms = next_mem_log - now;
            if (ms < 0) ms = 0;
            if (ms < timeout) timeout = (int)ms;
        }

        /* Lua widget watch pipes (panel.watch) are polled alongside the
         * compositor/D-Bus fds; they may appear or disappear at runtime. */
        struct pollfd fds[6 + LUA_WATCH_MAX_FDS];
        int nfds = 0;
        int i_wl = nfds;
        fds[nfds].fd = wl_fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        nfds++;
        if (ndbus_fd >= 0) {
            fds[nfds].fd = ndbus_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        if (tdbus_fd >= 0) {
            fds[nfds].fd = tdbus_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }

        int i_wmon = -1, i_wcli = -1, i_wkb = -1;
        if (watch_mon) {
            i_wmon = nfds;
            fds[nfds].fd = ipc_watch_fd(watch_mon);
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        if (watch_cli) {
            i_wcli = nfds;
            fds[nfds].fd = ipc_watch_fd(watch_cli);
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        if (watch_kb) {
            i_wkb = nfds;
            fds[nfds].fd = ipc_watch_fd(watch_kb);
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }

        /* Lua widget watch pipes: also respawns dead watches lazily. */
        int i_lw = nfds;
        int n_lw = lua_widget_watch_fds(fds, nfds, LUA_WATCH_MAX_FDS);
        nfds += n_lw;

        int rc = poll(fds, (nfds_t)nfds, timeout);
        if (rc < 0) {
            wayland_cancel_read(wl);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[i_wl].revents & POLLIN) {
            if (!wayland_read_events(wl)) {
                log_warn("mbar: compositor connection lost (read)\n");
                wayland_log_error(wl);
                break;
            }
        } else {
            wayland_cancel_read(wl);
        }
        if (fds[i_wl].revents & POLLHUP) {
            if (!(fds[i_wl].revents & POLLIN)) {
                log_warn("mbar: compositor connection lost (hup)\n");
                wayland_log_error(wl);
                break;
            }
        }
        if (i_wmon >= 0 && (fds[i_wmon].revents & (POLLIN | POLLHUP | POLLERR))) {
            if (!ipc_watch_drain(watch_mon, on_monitors, NULL) ||
                (fds[i_wmon].revents & (POLLHUP | POLLERR))) {
                ipc_watch_free(watch_mon);
                watch_mon = NULL;
                polling = true;
                watch_retry_at = render_now_ms() + 2000;
            }
        }
        if (i_wcli >= 0 && (fds[i_wcli].revents & (POLLIN | POLLHUP | POLLERR))) {
            if (!ipc_watch_drain(watch_cli, on_clients, NULL) ||
                (fds[i_wcli].revents & (POLLHUP | POLLERR))) {
                ipc_watch_free(watch_cli);
                watch_cli = NULL;
                polling = true;
                watch_retry_at = render_now_ms() + 2000;
            }
        }
        if (i_wkb >= 0 && (fds[i_wkb].revents & (POLLIN | POLLHUP | POLLERR))) {
            if (!ipc_watch_drain(watch_kb, on_keyboardlayout, &ctx) ||
                (fds[i_wkb].revents & (POLLHUP | POLLERR))) {
                ipc_watch_free(watch_kb);
                watch_kb = NULL;
                keyboard_watch_set_active(false);
                polling = true;
                watch_retry_at = render_now_ms() + 2000;
            }
        }
        /* Lua widget watch pipes: drain lines into the widget callbacks. */
        for (int i = 0; i < n_lw; i++) {
            if (fds[i_lw + i].revents & (POLLIN | POLLHUP | POLLERR))
                lua_widget_watch_handle(fds[i_lw + i].fd,
                                        fds[i_lw + i].revents);
        }

        /* Pump the D-Bus connections on every iteration, not only when
         * poll() reported POLLIN: a message can be read from the socket
         * without being dispatched (leaving it stranded until the next
         * unrelated event), which makes callers like notification daemons
         * wait for their reply. read_write_dispatch(...,0) is non-blocking. */
        if (notify)
            notify_dispatch(notify);
        if (tray >= 0)
            tray_dispatch();

        now = render_now_ms();
        if (g_mem_requested) {
            log_mem("signal");
            log_info("[cache] icons=%d lua=%ld kB", icon_cache_count(),
                     lua_widget_memory_kb());
            g_mem_requested = 0;
        }
        if (log_enabled() && now >= next_mem_log) {
            log_mem("periodic");
            log_info("[cache] icons=%d lua=%ld kB", icon_cache_count(),
                     lua_widget_memory_kb());
            next_mem_log = now + 30LL * 60LL * 1000LL;
        }
        if (polling) {
            if (now >= next_refresh) {
                for (int i = 0; i < ctx.nbars; i++) bar_refresh(ctx.bars[i], now);
                next_refresh = now + cfg.refresh_interval_ms;
            }
            if ((!watch_mon || !watch_cli || !watch_kb) && now >= watch_retry_at) {
                if (!watch_mon) watch_mon = ipc ? watch_open("watch all-monitors") : NULL;
                if (!watch_cli) watch_cli = ipc ? watch_open("watch all-clients") : NULL;
                if (!watch_kb) watch_kb = ipc ? watch_open("watch keyboardlayout") : NULL;
                keyboard_watch_set_active(watch_kb != NULL);
                watch_retry_at = now + 2000;
                polling = (watch_mon == NULL || watch_cli == NULL || watch_kb == NULL);
            }
        }
        apply_state(&ctx, now);
        for (int i = 0; i < ctx.nbars; i++) {
            bar_tick(ctx.bars[i], now);
            bar_render_if_dirty(ctx.bars[i]);
        }
        wallpaper_tick(wp, now);
        if (notify) notify_tick(notify, now);
        if (toast) {
            toast_set_output(toast, toast_output_name(&cfg));
            toast_sync(toast, now);
        }
    }

    ipc_watch_free(watch_mon);
    ipc_watch_free(watch_cli);
    ipc_watch_free(watch_kb);
    if (log_enabled()) log_mem("shutdown");
    for (int i = 0; i < ctx.nbars; i++) bar_destroy(ctx.bars[i]);
    wallpaper_destroy(wp);
    toast_destroy(toast);
    if (notify) notify_destroy(notify);
    tray_shutdown();
    lua_widget_shutdown();
    ipc_free(ipc);
    wayland_destroy(wl);
    log_close();
    return 0;
}
