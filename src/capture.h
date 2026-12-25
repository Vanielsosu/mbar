/* capture.h — one-shot screenshot of a window or screen region.
 *
 * Uses native ext-image-copy-capture-v1 (foreign toplevel first, then visible
 * output crop) when supported by the compositor, falling back to `grim`
 * streaming binary PPM over a pipe (zero temp files, bounded downscaling). */
#ifndef MBAR_CAPTURE_H
#define MBAR_CAPTURE_H

#include <cairo/cairo.h>
#include <stdbool.h>
#include <stdint.h>

#include "core/reactor.h"

struct Wl;

typedef struct CaptureReq CaptureReq;
typedef void (*CaptureCb)(cairo_surface_t *surface, void *ud);

typedef struct CaptureTarget {
    int client_id;
    const char *foreign_id;   /* may be NULL or "" */
    const char *app_id;       /* may be NULL */
    const char *title;        /* may be NULL */
    int x, y, width, height;  /* global compositor coords */
    bool is_visible;
    bool is_minimized;
} CaptureTarget;

/* Register the Reactor used for asynchronous captures. Call with NULL before
 * reactor_destroy() to cancel and free any in-flight capture requests without
 * invoking their callbacks. */
void capture_set_reactor(Reactor *r);

/* Register the Wayland client used for native ext-image-copy-capture-v1
 * captures. Call with NULL BEFORE wayland_destroy() on shutdown to cancel and
 * free any in-flight Wayland capture requests without invoking callbacks. */
void capture_set_wayland(struct Wl *wl);

/* Asynchronously capture the region (x,y,w,h) in compositor layout
 * coordinates via grim, downscaled to fit within max_w x max_h (preserving
 * aspect ratio) when max_w > 0 && max_h > 0. Invokes cb(surface, ud) once on
 * completion (surface is a newly created CAIRO_FORMAT_ARGB32 image surface
 * owned by the caller, or NULL on error/timeout). Returns an opaque request
 * handle that may be cancelled with capture_cancel(), or NULL if the request
 * could not be started (cb is not called). timeout_ms <= 0 defaults to
 * 500 ms. */
CaptureReq *capture_region_async(int32_t x, int32_t y, int32_t w, int32_t h,
                                 int32_t max_w, int32_t max_h,
                                 int timeout_ms, CaptureCb cb, void *ud);

/* Asynchronously capture a toplevel window with automatic fallback:
 * 1. ext-image-copy-capture-v1 via ext_foreign_toplevel_handle_v1 (works for
 *    occluded, minimized, and hidden-tag windows);
 * 2. ext-image-copy-capture-v1 via wl_output cropped to window geometry (only
 *    when target->is_visible && !target->is_minimized);
 * 3. grim region capture (only when target->is_visible && !target->is_minimized).
 * Returns NULL if no backend can start (cb is not called). */
CaptureReq *capture_toplevel_async(const CaptureTarget *target,
                                   int max_w, int max_h,
                                   int timeout_ms, CaptureCb cb, void *userdata);

/* Cancel an in-flight asynchronous capture request, cleaning up Wayland
 * resources or killing the child process. Safe on NULL. Guarantees cb is never
 * called. */
void capture_cancel(CaptureReq *req);

/* Capture the region (x,y,w,h) in compositor layout coordinates synchronously.
 * Returns a newly created CAIRO_FORMAT_ARGB32 image surface (caller destroys
 * it) or NULL if the capture failed/timed out (timeout_ms <= 0 means 400 ms). */
cairo_surface_t *capture_region(int32_t x, int32_t y, int32_t w, int32_t h,
                                int timeout_ms);

/* True when either native Wayland capture or grim is available. */
bool capture_available(void);

/* True when native ext-foreign-toplevel + ext-image-copy-capture-v1 capture
 * is available (can capture occluded, minimized, or hidden-tag windows). */
bool capture_has_native_toplevel(void);

#endif
