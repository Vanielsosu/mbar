/* capture.h — one-shot screenshot of a screen region (window previews).
 *
 * Delegates to `grim` streaming binary PPM over a pipe (zero temp files,
 * bounded downscaling) with both reactor-driven asynchronous capture and
 * a synchronous helper. */
#ifndef MBAR_CAPTURE_H
#define MBAR_CAPTURE_H

#include <cairo/cairo.h>
#include <stdbool.h>
#include <stdint.h>

#include "core/reactor.h"

typedef struct CaptureReq CaptureReq;
typedef void (*CaptureCb)(cairo_surface_t *surface, void *ud);

/* Register the Reactor used for asynchronous captures. Call with NULL before
 * reactor_destroy() to cancel and free any in-flight capture requests without
 * invoking their callbacks. */
void capture_set_reactor(Reactor *r);

/* Asynchronously capture the region (x,y,w,h) in compositor layout
 * coordinates, downscaled to fit within max_w x max_h (preserving aspect
 * ratio) when max_w > 0 && max_h > 0. Invokes cb(surface, ud) once on
 * completion (surface is a newly created CAIRO_FORMAT_ARGB32 image surface
 * owned by the caller, or NULL on error/timeout). Returns an opaque request
 * handle that may be cancelled with capture_cancel(), or NULL if the request
 * could not be started (cb is not called). timeout_ms <= 0 defaults to
 * 500 ms. */
CaptureReq *capture_region_async(int32_t x, int32_t y, int32_t w, int32_t h,
                                 int32_t max_w, int32_t max_h,
                                 int timeout_ms, CaptureCb cb, void *ud);

/* Cancel an in-flight asynchronous capture request, killing the child process
 * and releasing all resources. Safe on NULL. Guarantees cb is never called. */
void capture_cancel(CaptureReq *req);

/* Capture the region (x,y,w,h) in compositor layout coordinates synchronously.
 * Returns a newly created CAIRO_FORMAT_ARGB32 image surface (caller destroys
 * it) or NULL if the capture failed/timed out (timeout_ms <= 0 means 400 ms). */
cairo_surface_t *capture_region(int32_t x, int32_t y, int32_t w, int32_t h,
                                int timeout_ms);

/* True when the capture backend (grim) is available in PATH. */
bool capture_available(void);

#endif
