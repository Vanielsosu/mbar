#include <errno.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>

#include "config.h"
#include "ipc.h"
#include "lua.h"
#include "render.h"
#include "wayland.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

/* ------------------------------------------------------------------ */
/* Globals                                                             */
/* ------------------------------------------------------------------ */

static Config g_cfg;
static Ipc *g_ipc = NULL;
static Wayland *g_wl = NULL;
static Render g_render;
static LuaModule g_lua;
static lua_State *g_L = NULL;

static bool g_running = true;
static bool g_dirty = true;
static int g_active_monitor = 0;

/* Cached state. */
static IpcMonitor g_monitors[8];
static int g_monitor_count = 0;
static IpcClient g_clients[64];
static int g_client_count = 0;

/* Auto-hide state. */
static bool g_hidden = false;
static struct timespec g_last_activity;

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static void mark_activity(void) {
    clock_gettime(CLOCK_MONOTONIC, &g_last_activity);
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static long ms_since(struct timespec *ts) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long)(now.tv_sec - ts->tv_sec) * 1000
         + (now.tv_nsec - ts->tv_nsec) / 1000000;
}

static void refresh_state(void) {
    char *json = NULL;
    if (ipc_query(g_ipc, "get all-monitors", &json)) {
        ipc_parse_monitors(json, g_monitors, 8, &g_monitor_count);
        free(json);
    }
    json = NULL;
    if (ipc_query(g_ipc, "get all-clients", &json)) {
        ipc_parse_clients(json, g_clients, 64, &g_client_count);
        free(json);
    }
    /* Find active monitor. */
    g_active_monitor = 0;
    for (int i = 0; i < g_monitor_count; i++) {
        if (g_monitors[i].active) { g_active_monitor = i; break; }
    }
    g_dirty = true;
}

/* Render the bar into a free shm buffer and attach it. Returns false when no
 * buffer is available yet (compositor still holds both), so the caller can
 * retry on the next round. */
static bool render_and_commit(void) {
    if (!g_wl || !g_wl->configured) return true;
    void *data = render_frame(&g_render, &g_cfg, g_monitors, g_monitor_count,
                              g_clients, g_client_count, g_active_monitor,
                              !g_hidden);
    if (!data) return true;

    int width = render_width(&g_render);
    int height = render_height(&g_render);
    if (width <= 0 || height <= 0) return true;

    void *dst = NULL;
    struct wl_buffer *buf = wayland_acquire_buffer(g_wl,
        (uint32_t)width, (uint32_t)height, &dst);
    if (!buf || !dst) return false;

    /* Copy the Cairo ARGB32 pixels into the shm buffer, respecting both
     * strides (Cairo pads rows; the shm buffer uses width*4). */
    int src_stride = render_stride(&g_render);
    int dst_stride = width * 4;
    if (src_stride == dst_stride) {
        memcpy(dst, data, (size_t)dst_stride * (size_t)height);
    } else {
        const unsigned char *src = (const unsigned char *)data;
        unsigned char *d = (unsigned char *)dst;
        for (int y = 0; y < height; y++) {
            memcpy(d, src, (size_t)dst_stride);
            src += src_stride;
            d += dst_stride;
        }
    }

    wayland_commit(g_wl, buf);
    return true;
}

/* ------------------------------------------------------------------ */
/* Event callbacks                                                     */
/* ------------------------------------------------------------------ */

static void on_configure(PanelGeometry geom, void *userdata) {
    (void)userdata;
    g_render.width = geom.width;
    g_render.height = geom.height;
    render_resize(&g_render, geom.width, geom.height);
    g_dirty = true;
}

static void on_button(uint32_t button, uint32_t state,
                      int32_t x, int32_t y, void *userdata) {
    (void)userdata;
    if (state != 1 /* WL_BUTTON_PRESS */) return;
    mark_activity();

    /* Left click on tag: switch to that tag. */
    int tag = render_hit_tag(&g_render, x, y);
    if (tag > 0) {
        if (button == BTN_LEFT) {
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "view,%d", 1 << (tag - 1));
            ipc_dispatch(g_ipc, cmd);
            refresh_state();
        }
        /* Right click on tag: toggle tag visibility. */
        if (button == BTN_RIGHT) {
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "toggleview,%d", 1 << (tag - 1));
            ipc_dispatch(g_ipc, cmd);
            refresh_state();
        }
        return;
    }

    /* Left click on taskbar: focus that client. */
    int cid = render_hit_taskbar(&g_render, x, y);
    if (cid > 0 && button == BTN_LEFT) {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "client,%d", cid);
        /* Use focus dispatch. */
        snprintf(cmd, sizeof(cmd), "focus,%d", cid);
        ipc_dispatch(g_ipc, cmd);
        refresh_state();
    }
}

static void on_motion(int32_t x, int32_t y, void *userdata) {
    (void)x; (void)y; (void)userdata;
    mark_activity();
    /* Entering the hidden bar reveals it (handled by the main loop). */
    if (g_hidden) {
        g_hidden = false;
        g_dirty = true;
    }
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */

static void usage(const char *prog) {
    fprintf(stderr, "Usage: %s [options]\n"
            "  -c, --config FILE   TOML config file\n"
            "  -m, --modules DIR   Lua modules directory\n"
            "  -h, --help          Show this help\n", prog);
}

int main(int argc, char *argv[]) {
    const char *config_path = NULL;
    const char *modules_dir = "modules";

    for (int i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--config") == 0)
            && i + 1 < argc) {
            config_path = argv[++i];
        } else if ((strcmp(argv[i], "-m") == 0 || strcmp(argv[i], "--modules") == 0)
                   && i + 1 < argc) {
            modules_dir = argv[++i];
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    /* Load config. */
    char err[256];
    ConfigStore store;
    if (config_path) {
        if (!config_load(&store, config_path, err, sizeof(err))) {
            fprintf(stderr, "config error: %s\n", err);
            return 1;
        }
    } else {
        /* Use defaults. */
        memset(&store, 0, sizeof(store));
        config_load(&store, "/dev/null", err, sizeof(err));
    }
    g_cfg = store.cfg;

    /* Initialize IPC. */
    g_ipc = ipc_new();
    if (!g_ipc) {
        fprintf(stderr, "cannot connect to MangoWM IPC\n");
        return 1;
    }

    /* Initialize Lua. */
    g_L = lua_init(&g_lua, config_path, modules_dir, &store);
    if (!g_L) {
        fprintf(stderr, "warning: Lua init failed, continuing without modules\n");
    } else {
        /* Expose IPC to Lua via light userdata. */
        lua_pushlightuserdata(g_L, (void *)g_ipc);
        lua_setglobal(g_L, "panel_ipc");
    }

    /* Initialize Wayland. */
    g_wl = wayland_init("mangowm-panel", strcmp(g_cfg.bar_position, "top") == 0,
                        g_cfg.bar_height, g_cfg.exclusive,
                        g_cfg.margin_top, g_cfg.margin_right,
                        g_cfg.margin_bottom, g_cfg.margin_left,
                        on_configure, on_button, on_motion, NULL);
    if (!g_wl) {
        fprintf(stderr, "cannot create Wayland panel surface\n");
        ipc_free(g_ipc);
        return 1;
    }

    /* Initial render (retry later if no shm buffer was free yet). */
    render_init(&g_render, g_wl->geom.width, g_wl->geom.height, &g_cfg);
    refresh_state();
    if (!render_and_commit()) g_dirty = true;

    mark_activity();
    long last_refresh = now_ms();
    while (g_running) {
        /* Wait up to 50 ms for Wayland events so timers keep running even
         * when the compositor sends nothing. */
        while (wl_display_prepare_read(g_wl->display) != 0) {
            wl_display_dispatch_pending(g_wl->display);
        }
        wl_display_flush(g_wl->display);

        struct pollfd pfd = {
            .fd = wl_display_get_fd(g_wl->display),
            .events = POLLIN,
        };
        int pr = poll(&pfd, 1, 50);
        if (pr > 0) {
            if (wl_display_read_events(g_wl->display) < 0) break;
            wl_display_dispatch_pending(g_wl->display);
        } else {
            wl_display_cancel_read(g_wl->display);
            if (pr < 0 && errno != EINTR) break;
        }

        long now = now_ms();

        /* Auto-hide: when the pointer left the bar long enough ago, reserve
         * no screen space and draw it transparent. The layer surface keeps
         * its input region, so moving the pointer into the top edge reveals
         * the bar again. */
        if (g_cfg.autohide && !wayland_pointer_inside(g_wl) && !g_hidden &&
            ms_since(&g_last_activity) > g_cfg.hide_delay_ms) {
            g_hidden = true;
            g_dirty = true;
        }
        if (g_hidden && wayland_pointer_inside(g_wl)) {
            g_hidden = false;
            g_dirty = true;
        }
        int32_t want_zone = g_hidden ? 0 : (g_cfg.exclusive ? g_cfg.bar_height : 0);
        if (wayland_exclusive_zone(g_wl) != want_zone) {
            wayland_set_exclusive_zone(g_wl, want_zone);
            g_dirty = true;
        }

        /* Refresh the compositor state periodically. */
        if (now - last_refresh >= 500) {
            last_refresh = now;
            refresh_state();
        }

        if (g_dirty) {
            /* Keep the flag when both buffers are still in flight. */
            g_dirty = !render_and_commit();
        }
    }
    render_destroy(&g_render);
    wayland_destroy(g_wl);
    ipc_free(g_ipc);
    if (g_L) lua_close(g_L);

    return 0;
}
