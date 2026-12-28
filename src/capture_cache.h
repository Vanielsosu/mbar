/* capture_cache.h — LRU window thumbnail cache and SHM pixel decoder.
 *
 * Pure C + Cairo module with no Wayland client dependency so unit tests can
 * exercise eviction, invalidation, transforms, and downsampling headlessly. */
#ifndef MBAR_CAPTURE_CACHE_H
#define MBAR_CAPTURE_CACHE_H

#include <cairo/cairo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAPTURE_CACHE_DEFAULT_MAX_ENTRIES 16
#define CAPTURE_CACHE_DEFAULT_MAX_BYTES   ((size_t)8 * 1024 * 1024)

/* Standard Wayland wl_shm format codes (matches wayland-client-protocol.h). */
#define CAPTURE_SHM_FORMAT_ARGB8888 0u
#define CAPTURE_SHM_FORMAT_XRGB8888 1u
#define CAPTURE_SHM_FORMAT_XBGR8888 0x34324258u
#define CAPTURE_SHM_FORMAT_ABGR8888 0x34324241u

/* Standard Wayland wl_output_transform values (matches wayland-client-protocol.h). */
#define CAPTURE_TRANSFORM_NORMAL      0u
#define CAPTURE_TRANSFORM_90          1u
#define CAPTURE_TRANSFORM_180         2u
#define CAPTURE_TRANSFORM_270         3u
#define CAPTURE_TRANSFORM_FLIPPED     4u
#define CAPTURE_TRANSFORM_FLIPPED_90  5u
#define CAPTURE_TRANSFORM_FLIPPED_180 6u
#define CAPTURE_TRANSFORM_FLIPPED_270 7u

typedef struct CaptureClientSnap {
    int client_id;
    int width;
    int height;
} CaptureClientSnap;

typedef struct CaptureCache CaptureCache;

CaptureCache *capture_cache_create(int max_entries, size_t max_bytes);
void capture_cache_destroy(CaptureCache *cc);

/* Look up a cached thumbnail by client_id. Bumps the entry to MRU and returns
 * a new cairo_surface_reference() owned by the caller, or NULL on miss. */
cairo_surface_t *capture_cache_get(CaptureCache *cc, int client_id,
                                   int *out_win_w, int *out_win_h,
                                   uint64_t *out_ts_ms);

/* Insert or replace the cached thumbnail for client_id. Takes its own
 * cairo_surface_reference(surf). Evicts LRU entries until both max_entries
 * and max_bytes are satisfied. If surf itself exceeds max_bytes, it is not
 * stored (any prior entry for client_id is removed). */
void capture_cache_put(CaptureCache *cc, int client_id,
                       int win_w, int win_h, uint64_t now_ms,
                       cairo_surface_t *surf);

/* Remove client_id from the cache if present. */
void capture_cache_invalidate(CaptureCache *cc, int client_id);

/* Drop entries whose client_id is no longer present in snaps[0..count-1].
 * Entries whose (width, height) changed are kept for stale-while-revalidate
 * display until replaced; check capture_cache_needs_refresh() to trigger a
 * fresh capture. */
void capture_cache_reconcile(CaptureCache *cc,
                             const CaptureClientSnap *snaps, int count);

/* True when client_id is absent, its cached window size differs from
 * (win_w, win_h), or (max_age_ms > 0 && now_ms - captured_at_ms >= max_age_ms). */
bool capture_cache_needs_refresh(const CaptureCache *cc, int client_id,
                                 int win_w, int win_h,
                                 uint64_t now_ms, uint64_t max_age_ms);

int capture_cache_count(const CaptureCache *cc);
size_t capture_cache_bytes(const CaptureCache *cc);

/* Decode a raw wl_shm buffer into a newly created CAIRO_FORMAT_ARGB32 image
 * surface. Applies wl_output_transform inverse mapping to produce upright
 * pixels, optional crop in upright pixel coordinates (crop_w <= 0 || crop_h <= 0
 * means full image), and aspect-preserving box-filter area downsampling when
 * max_w > 0 && max_h > 0.
 *
 * Supported formats: XRGB8888, ARGB8888, XBGR8888, ABGR8888.
 * Returns NULL on invalid input, unsupported format, or allocation failure. */
cairo_surface_t *capture_shm_to_cairo(const uint8_t *src, int src_w, int src_h,
                                      int stride, uint32_t wl_format,
                                      int crop_x, int crop_y,
                                      int crop_w, int crop_h,
                                      uint32_t transform,
                                      int max_w, int max_h);

/* Detect solid-black or fully-transparent padding strips along the edges of a
 * raw wl_shm toplevel capture buffer when the compositor returns a buffer
 * larger than the window's expected pixel dimensions (e.g. a scene-node
 * bounding box shifted by a stale surface offset or CSD/subsurface margin).
 *
 * Scans inward from top, bottom, left, and right in upright pixel coordinates,
 * trimming only rows/columns where every pixel is empty (RGB == 0, or alpha
 * == 0 for ARGB8888/ABGR8888), and capping horizontal/vertical trim strictly
 * to (uw - expected_w) and (uh - expected_h).
 *
 * Returns true and writes the trimmed upright crop rectangle when any edge
 * was trimmed; returns false (leaving outputs unchanged) if the buffer is not
 * oversized, inputs are invalid, or no empty edge strips are present. */
bool capture_shm_trim_padding(const uint8_t *src, int src_w, int src_h,
                              int stride, uint32_t wl_format,
                              uint32_t transform,
                              int expected_w, int expected_h,
                              int *out_x, int *out_y,
                              int *out_w, int *out_h);

#endif
