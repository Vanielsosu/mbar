/* capture.h — one-shot screenshot of a screen region (window previews).
 *
 * Uses its own short-lived Wayland connection and wlr-screencopy, so it can be
 * called from inside a pointer/button handler without re-entering the panel's
 * main event loop. */
#ifndef MBAR_CAPTURE_H
#define MBAR_CAPTURE_H

#include <cairo/cairo.h>
#include <stdbool.h>
#include <stdint.h>

/* Capture the region (x,y,w,h) in compositor layout coordinates. Returns a
 * newly created CAIRO_FORMAT_ARGB32 image surface (caller destroys it) or NULL
 * if the compositor does not support screencopy / the capture failed/timed out
 * (timeout_ms <= 0 means 300 ms). */
cairo_surface_t *capture_region(int32_t x, int32_t y, int32_t w, int32_t h,
                                int timeout_ms);

/* True once a capture attempt has succeeded at least once (screencopy support
 * detected); used to avoid repeated connection attempts when unsupported. */
bool capture_available(void);

#endif
