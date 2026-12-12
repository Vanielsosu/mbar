/* wallpaper.h — per-monitor wallpaper engine with frame-synced transitions. */
#ifndef MP_WALLPAPER_H
#define MP_WALLPAPER_H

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

#endif
