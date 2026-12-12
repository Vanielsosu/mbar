/* main.c — mangowm-panel: bars, wallpaper, tray and notifications. */

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bar.h"
#include "config.h"
#include "ipc.h"
#include "notify.h"
#include "render.h"
#include "tray.h"
#include "wallpaper.h"
#include "wayland.h"

#define VERSION "0.2.0"
#define MAX_PANEL_BARS 64

static volatile sig_atomic_t running = 1;

struct Ctx {
    Bar *bars[MAX_PANEL_BARS];
    int nbars;
};

static void on_signal(int sig) {
    (void)sig;
    running = 0;
}

static void redraw_all(void *ud) {
    struct Ctx *ctx = ud;
    for (int i = 0; i < ctx->nbars; i++) bar_request_redraw(ctx->bars[i]);
}

static void usage(const char *argv0) {
    printf("usage: %s [-c config.toml] [-p]\n", argv0);
    printf("  -c FILE   path to configuration (default: $XDG_CONFIG_HOME/mangowm-panel/config.toml)\n");
    printf("  -p        validate configuration and exit\n");
    printf("  -v        print version\n");
}

static const char *default_config(void) {
    static char path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0])
        snprintf(path, sizeof(path), "%s/mangowm-panel/config.toml", xdg);
    else
        snprintf(path, sizeof(path), "%s/.config/mangowm-panel/config.toml",
                 getenv("HOME") ? getenv("HOME") : ".");
    return path;
}

int main(int argc, char **argv) {
    const char *config_path = NULL;
    bool check_only = false;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) config_path = argv[++i];
        else if (!strcmp(argv[i], "-p")) check_only = true;
        else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) {
            printf("mangowm-panel %s\n", VERSION);
            return 0;
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "mangowm-panel: unknown argument '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }
    if (!config_path) config_path = default_config();

    ConfigStore store;
    Config cfg;
    char err[512];
    if (!config_load(&store, config_path, err, sizeof(err))) {
        fprintf(stderr, "mangowm-panel: %s\n", err);
        return 1;
    }
    cfg = store.cfg;
    if (check_only) {
        if (!config_validate(&cfg, err, sizeof(err))) {
            fprintf(stderr, "mangowm-panel: %s\n", err);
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

    Wl *wl = wayland_init(err, sizeof(err));
    if (!wl) {
        fprintf(stderr, "mangowm-panel: %s\n", err);
        return 1;
    }
    Ipc *ipc = ipc_new();
    if (!ipc)
        fprintf(stderr, "mangowm-panel: warning: mango IPC unavailable, "
                        "widgets will show no window state\n");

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
                fprintf(stderr, "mangowm-panel: bar-%d: monitor '%s' not found, "
                                "using compositor default output\n", b + 1, bc->output);
            if (ctx.nbars < MAX_PANEL_BARS) {
                Bar *bar = bar_create(&cfg, bc, bc->output[0] ? bc->output : "", ipc, wl);
                if (bar) ctx.bars[ctx.nbars++] = bar;
            }
        }
    }
    if (ctx.nbars == 0)
        fprintf(stderr, "mangowm-panel: warning: no bars created\n");

    Notify *notify = notify_init(&cfg.notifications, err, sizeof(err));
    if (notify) {
        notify_set_global(notify);
        notify_set_callback(notify, redraw_all, &ctx);
    } else if (cfg.notifications.enabled) {
        fprintf(stderr, "mangowm-panel: notifications: %s\n", err);
    }

    int tray = tray_init(err, sizeof(err));
    if (tray >= 0)
        tray_set_callback(redraw_all, &ctx);
    else
        fprintf(stderr, "mangowm-panel: tray: %s\n", err);

    Wallpaper *wp = wallpaper_init(&cfg, wl, err, sizeof(err));
    if (!wp && cfg.wallpaper.enabled)
        fprintf(stderr, "mangowm-panel: wallpaper: %s\n", err);

    long long now = render_now_ms();
    for (int i = 0; i < ctx.nbars; i++) bar_refresh(ctx.bars[i], now);
    long long next_refresh = now + cfg.refresh_interval_ms;

    int wl_fd = wayland_fd(wl);
    int ndbus_fd = notify ? notify_fd(notify) : -1;
    int tdbus_fd = tray >= 0 ? tray_fd() : -1;

    while (running) {
        /* Register as the Wayland reader before poll(); a blocking poll() must
         * never sit between prepare_read and read_events or the compositor
         * connection stalls. */
        if (!wayland_prepare_read(wl)) {
            fprintf(stderr, "mangowm-panel: compositor connection lost\n");
            break;
        }
        now = render_now_ms();
        long long deadline = next_refresh;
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

        struct pollfd fds[3];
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

        int rc = poll(fds, (nfds_t)nfds, timeout);
        if (rc < 0) {
            wayland_cancel_read(wl);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[i_wl].revents & POLLIN) {
            if (!wayland_read_events(wl)) {
                fprintf(stderr, "mangowm-panel: compositor connection lost\n");
                break;
            }
        } else {
            wayland_cancel_read(wl);
        }
        if (fds[i_wl].revents & POLLHUP) {
            if (!(fds[i_wl].revents & POLLIN)) {
                fprintf(stderr, "mangowm-panel: compositor connection lost\n");
                break;
            }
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
        if (now >= next_refresh) {
            for (int i = 0; i < ctx.nbars; i++) bar_refresh(ctx.bars[i], now);
            next_refresh = now + cfg.refresh_interval_ms;
        }
        for (int i = 0; i < ctx.nbars; i++) {
            bar_tick(ctx.bars[i], now);
            bar_render_if_dirty(ctx.bars[i]);
        }
        wallpaper_tick(wp, now);
        if (notify) notify_tick(notify, now);
    }

    for (int i = 0; i < ctx.nbars; i++) bar_destroy(ctx.bars[i]);
    wallpaper_destroy(wp);
    if (notify) notify_destroy(notify);
    tray_shutdown();
    ipc_free(ipc);
    wayland_destroy(wl);
    return 0;
}
