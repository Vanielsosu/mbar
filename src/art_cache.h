/* art_cache.h — bounded LRU decoded artwork cache and async HTTP(S) fetcher
 * for media headers / declarative image items in drop-downs. */
#ifndef MBAR_ART_CACHE_H
#define MBAR_ART_CACHE_H

#include <stdbool.h>
#include <poll.h>
#include <cairo/cairo.h>

/* Look up artwork for `uri` (file://, absolute path, data:image/...;base64, http://, or https://)
 * scaled to target_w x target_h (RENDER_MODE_FILL).
 * Returns a NEW cairo_surface_t reference (caller must cairo_surface_destroy()),
 * or NULL if unavailable or still downloading. When a remote download finishes,
 * `on_ready(ud)` is invoked on the main loop. */
cairo_surface_t *art_cache_get(const char *uri, int target_w, int target_h,
                               void (*on_ready)(void *ud), void *ud);

/* Remove any pending completion callbacks belonging to `ud` (safe to call
 * when a widget is destroyed). */
void art_cache_cancel_user(void *ud);

/* Main-loop poll integration (called from core/app.c extra_fill/handle). */
int  art_cache_poll_fds(struct pollfd *fds, int start, int max);
bool art_cache_handle_fd(int fd, short revents);

/* Abort active downloads and free all cached surfaces on shutdown. */
void art_cache_shutdown(void);

#endif
