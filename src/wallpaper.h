/* wallpaper.h — per-monitor wallpaper engine with frame-synced transitions. */
#ifndef MP_WALLPAPER_H
#define MP_WALLPAPER_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>

#include "config.h"
#include "wayland.h"

typedef struct Wallpaper Wallpaper;

Wallpaper *wallpaper_init(const Config *cfg, Wl *wl, char *err, size_t errlen);
void wallpaper_destroy(Wallpaper *wp);
void wallpaper_tick(Wallpaper *wp, long long now_ms);
long long wallpaper_next_deadline(Wallpaper *wp, long long now_ms);
bool wallpaper_active(Wallpaper *wp);

/* Non-blocking import job integration for the main loop: the URI list is
 * parsed/copied/converted in a forked worker and the completed destination
 * paths are read from a pipe by the reactor, so drops never stall the UI. */
int wallpaper_poll_fds(Wallpaper *wp, struct pollfd *fds, int start, int max);
bool wallpaper_handle_fd(Wallpaper *wp, int fd, short revents);

#endif
