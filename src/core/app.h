/* app.h — the long-running panel application.
 *
 * App owns the event loop (Reactor), the compositor connection and IPC
 * watches, the D-Bus services (notifications, toast, tray), the wallpaper
 * engine and all bars. It also handles in-place SIGHUP hot reload: the new
 * configuration is parsed transactionally into a fresh arena, swapped in,
 * bars/Lua widgets are rebuilt, and stateful services (notification history,
 * tray items) are kept running when only unrelated config changed.
 */
#ifndef MP_CORE_APP_H
#define MP_CORE_APP_H

#include "config.h"

/* Run the panel until SIGINT/SIGTERM or a fatal compositor error.
 *
 * `config` must already be loaded and validated; ownership is taken and the
 * arena is destroyed before app_run() returns. `config_path` is re-loaded on
 * SIGHUP. Returns 0 on a clean exit, non-zero on a startup failure.
 *
 * The caller must have opened the log (log_open) before calling; app_run
 * does NOT close it (the caller's CLI keeps that symmetric with -p). */
int app_run(ConfigArena *config, const char *config_path,
            const char *ctl_socket);

#endif /* MP_CORE_APP_H */
