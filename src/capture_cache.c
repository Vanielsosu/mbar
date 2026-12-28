/* capture_cache.c — LRU window thumbnail cache and SHM pixel decoder. */

#include "capture_cache.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CAPTURE_DECODE_MAX_DIM 16384

typedef struct CacheEntry {
    struct CacheEntry *prev; /* toward MRU */
    struct CacheEntry *next; /* toward LRU */
    int client_id;
    int win_w;
    int win_h;
    uint64_t captured_at_ms;
    cairo_surface_t *surface;
    size_t bytes;
} CacheEntry;

struct CaptureCache {
    int max_entries;
    size_t max_bytes;
    int count;
    size_t bytes;
    CacheEntry *head; /* MRU */
    CacheEntry *tail; /* LRU */
};

static void entry_unlink(CaptureCache *cc, CacheEntry *e) {
    if (e->prev) e->prev->next = e->next;
    else if (cc->head == e) cc->head = e->next;
    if (e->next) e->next->prev = e->prev;
    else if (cc->tail == e) cc->tail = e->prev;
    e->prev = NULL;
    e->next = NULL;
}

static void entry_push_front(CaptureCache *cc, CacheEntry *e) {
    e->prev = NULL;
    e->next = cc->head;
    if (cc->head) cc->head->prev = e;
    else cc->tail = e;
    cc->head = e;
}

static void entry_remove_and_free(CaptureCache *cc, CacheEntry *e) {
    entry_unlink(cc, e);
    if (e->surface) cairo_surface_destroy(e->surface);
    if (cc->bytes >= e->bytes) cc->bytes -= e->bytes;
    else cc->bytes = 0;
    if (cc->count > 0) cc->count--;
    free(e);
}

static CacheEntry *find_entry(const CaptureCache *cc, int client_id) {
    for (CacheEntry *e = cc->head; e; e = e->next) {
        if (e->client_id == client_id) return e;
    }
    return NULL;
}

static bool surface_byte_size(cairo_surface_t *surf, size_t *out_bytes) {
    if (!surf || !out_bytes) return false;
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) return false;
    if (cairo_surface_get_type(surf) != CAIRO_SURFACE_TYPE_IMAGE) return false;
    int w = cairo_image_surface_get_width(surf);
    int h = cairo_image_surface_get_height(surf);
    int stride = cairo_image_surface_get_stride(surf);
    if (w <= 0 || h <= 0 || stride <= 0) return false;
    if ((size_t)h > SIZE_MAX / (size_t)stride) return false;
    *out_bytes = (size_t)stride * (size_t)h;
    return true;
}

static void evict_to_limits(CaptureCache *cc) {
    while (cc->tail && (cc->count > cc->max_entries || cc->bytes > cc->max_bytes)) {
        entry_remove_and_free(cc, cc->tail);
    }
}

CaptureCache *capture_cache_create(int max_entries, size_t max_bytes) {
    CaptureCache *cc = calloc(1, sizeof(*cc));
    if (!cc) return NULL;
    cc->max_entries = max_entries > 0 ? max_entries : CAPTURE_CACHE_DEFAULT_MAX_ENTRIES;
    cc->max_bytes = max_bytes > 0 ? max_bytes : CAPTURE_CACHE_DEFAULT_MAX_BYTES;
    return cc;
}

void capture_cache_destroy(CaptureCache *cc) {
    if (!cc) return;
    while (cc->head) {
        entry_remove_and_free(cc, cc->head);
    }
    free(cc);
}

cairo_surface_t *capture_cache_get(CaptureCache *cc, int client_id,
                                   int *out_win_w, int *out_win_h,
                                   uint64_t *out_ts_ms) {
    if (!cc) return NULL;
    CacheEntry *e = find_entry(cc, client_id);
    if (!e || !e->surface) return NULL;
    if (cc->head != e) {
        entry_unlink(cc, e);
        entry_push_front(cc, e);
    }
    if (out_win_w) *out_win_w = e->win_w;
    if (out_win_h) *out_win_h = e->win_h;
    if (out_ts_ms) *out_ts_ms = e->captured_at_ms;
    return cairo_surface_reference(e->surface);
}

void capture_cache_put(CaptureCache *cc, int client_id,
                       int win_w, int win_h, uint64_t now_ms,
                       cairo_surface_t *surf) {
    if (!cc) return;
    size_t bytes = 0;
    if (!surface_byte_size(surf, &bytes)) {
        capture_cache_invalidate(cc, client_id);
        return;
    }
    if (bytes > cc->max_bytes) {
        capture_cache_invalidate(cc, client_id);
        return;
    }

    CacheEntry *e = find_entry(cc, client_id);
    if (e) {
        entry_unlink(cc, e);
        if (cc->bytes >= e->bytes) cc->bytes -= e->bytes;
        else cc->bytes = 0;
        if (e->surface) cairo_surface_destroy(e->surface);
        e->surface = cairo_surface_reference(surf);
        e->bytes = bytes;
        e->win_w = win_w;
        e->win_h = win_h;
        e->captured_at_ms = now_ms;
        cc->bytes += bytes;
        entry_push_front(cc, e);
    } else {
        e = calloc(1, sizeof(*e));
        if (!e) return;
        e->client_id = client_id;
        e->win_w = win_w;
        e->win_h = win_h;
        e->captured_at_ms = now_ms;
        e->surface = cairo_surface_reference(surf);
        e->bytes = bytes;
        entry_push_front(cc, e);
        cc->count++;
        cc->bytes += bytes;
    }
    evict_to_limits(cc);
}

void capture_cache_invalidate(CaptureCache *cc, int client_id) {
    if (!cc) return;
    CacheEntry *e = find_entry(cc, client_id);
    if (e) entry_remove_and_free(cc, e);
}

void capture_cache_reconcile(CaptureCache *cc,
                             const CaptureClientSnap *snaps, int count) {
    if (!cc) return;
    if (!snaps || count <= 0) {
        while (cc->head) entry_remove_and_free(cc, cc->head);
        return;
    }
    CacheEntry *e = cc->head;
    while (e) {
        CacheEntry *next = e->next;
        bool alive = false;
        for (int i = 0; i < count; i++) {
            if (snaps[i].client_id == e->client_id) {
                alive = true;
                break;
            }
        }
        if (!alive) entry_remove_and_free(cc, e);
        e = next;
    }
}

bool capture_cache_needs_refresh(const CaptureCache *cc, int client_id,
                                 int win_w, int win_h,
                                 uint64_t now_ms, uint64_t max_age_ms) {
    if (!cc) return true;
    CacheEntry *e = find_entry(cc, client_id);
    if (!e || !e->surface) return true;
    if (e->win_w != win_w || e->win_h != win_h) return true;
    if (max_age_ms > 0 && now_ms >= e->captured_at_ms &&
        now_ms - e->captured_at_ms >= max_age_ms) {
        return true;
    }
    return false;
}

int capture_cache_count(const CaptureCache *cc) { return cc ? cc->count : 0; }
size_t capture_cache_bytes(const CaptureCache *cc) { return cc ? cc->bytes : 0; }

/* ------------------------------------------------------------------ */
/* SHM pixel format decode + wl_output_transform + area downsample     */
/* ------------------------------------------------------------------ */

static bool shm_format_supported(uint32_t wl_format) {
    return wl_format == CAPTURE_SHM_FORMAT_ARGB8888 ||
           wl_format == CAPTURE_SHM_FORMAT_XRGB8888 ||
           wl_format == CAPTURE_SHM_FORMAT_ABGR8888 ||
           wl_format == CAPTURE_SHM_FORMAT_XBGR8888;
}

static inline uint32_t shm_pixel_to_argb32(uint32_t px, uint32_t wl_format) {
    switch (wl_format) {
    case CAPTURE_SHM_FORMAT_ARGB8888:
        return px;
    case CAPTURE_SHM_FORMAT_XRGB8888:
        return px | 0xFF000000u;
    case CAPTURE_SHM_FORMAT_ABGR8888:
        return (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) |
               ((px & 0x00FF0000u) >> 16);
    case CAPTURE_SHM_FORMAT_XBGR8888:
        return 0xFF000000u | ((px & 0x000000FFu) << 16) |
               (px & 0x0000FF00u) | ((px & 0x00FF0000u) >> 16);
    default:
        return 0;
    }
}

/* Map upright pixel coordinates (ux, uy) in [0, uw) x [0, uh) back to raw
 * buffer coordinates (bx, by) in [0, src_w) x [0, src_h). */
static inline void map_upright_to_buf(int ux, int uy, int uw, int uh,
                                      uint32_t transform,
                                      int *bx, int *by) {
    switch (transform) {
    case CAPTURE_TRANSFORM_90:
        *bx = uy;
        *by = uw - 1 - ux;
        break;
    case CAPTURE_TRANSFORM_180:
        *bx = uw - 1 - ux;
        *by = uh - 1 - uy;
        break;
    case CAPTURE_TRANSFORM_270:
        *bx = uh - 1 - uy;
        *by = ux;
        break;
    case CAPTURE_TRANSFORM_FLIPPED:
        *bx = uw - 1 - ux;
        *by = uy;
        break;
    case CAPTURE_TRANSFORM_FLIPPED_90:
        *bx = uy;
        *by = ux;
        break;
    case CAPTURE_TRANSFORM_FLIPPED_180:
        *bx = ux;
        *by = uh - 1 - uy;
        break;
    case CAPTURE_TRANSFORM_FLIPPED_270:
        *bx = uh - 1 - uy;
        *by = uw - 1 - ux;
        break;
    case CAPTURE_TRANSFORM_NORMAL:
    default:
        *bx = ux;
        *by = uy;
        break;
    }
}

static inline uint32_t load_u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

cairo_surface_t *capture_shm_to_cairo(const uint8_t *src, int src_w, int src_h,
                                      int stride, uint32_t wl_format,
                                      int crop_x, int crop_y,
                                      int crop_w, int crop_h,
                                      uint32_t transform,
                                      int max_w, int max_h) {
    if (!src || src_w <= 0 || src_h <= 0 ||
        src_w > CAPTURE_DECODE_MAX_DIM || src_h > CAPTURE_DECODE_MAX_DIM) {
        return NULL;
    }
    if (stride < src_w * 4 || !shm_format_supported(wl_format)) {
        return NULL;
    }
    if (transform > CAPTURE_TRANSFORM_FLIPPED_270) {
        transform = CAPTURE_TRANSFORM_NORMAL;
    }

    bool swapped = (transform == CAPTURE_TRANSFORM_90 ||
                    transform == CAPTURE_TRANSFORM_270 ||
                    transform == CAPTURE_TRANSFORM_FLIPPED_90 ||
                    transform == CAPTURE_TRANSFORM_FLIPPED_270);
    int uw = swapped ? src_h : src_w;
    int uh = swapped ? src_w : src_h;

    int64_t cx0, cy0, cx1, cy1;
    if (crop_w <= 0 || crop_h <= 0) {
        cx0 = 0;
        cy0 = 0;
        cx1 = uw;
        cy1 = uh;
    } else {
        cx0 = crop_x;
        cy0 = crop_y;
        cx1 = (int64_t)crop_x + (int64_t)crop_w;
        cy1 = (int64_t)crop_y + (int64_t)crop_h;
        if (cx0 < 0) cx0 = 0;
        if (cy0 < 0) cy0 = 0;
        if (cx1 > uw) cx1 = uw;
        if (cy1 > uh) cy1 = uh;
    }
    if (cx1 <= cx0 || cy1 <= cy0) return NULL;

    int ox = (int)cx0;
    int oy = (int)cy0;
    int rw = (int)(cx1 - cx0);
    int rh = (int)(cy1 - cy0);

    bool downscale = (max_w > 0 && max_h > 0 && (rw > max_w || rh > max_h));
    int dw, dh;
    if (downscale) {
        double sx = (double)max_w / (double)rw;
        double sy = (double)max_h / (double)rh;
        double s = sx < sy ? sx : sy;
        dw = (int)((double)rw * s + 0.5);
        dh = (int)((double)rh * s + 0.5);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        if (dw > max_w) dw = max_w;
        if (dh > max_h) dh = max_h;
    } else {
        dw = rw;
        dh = rh;
    }

    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    unsigned char *dst_base = cairo_image_surface_get_data(surf);
    int dst_stride = cairo_image_surface_get_stride(surf);
    if (!dst_base || dst_stride < dw * 4) {
        cairo_surface_destroy(surf);
        return NULL;
    }

    size_t sstride = (size_t)stride;
    if (!downscale && transform == CAPTURE_TRANSFORM_NORMAL) {
        for (int y = 0; y < dh; y++) {
            const uint8_t *srow = src + (size_t)(oy + y) * sstride +
                                  (size_t)ox * 4u;
            uint32_t *drow =
                (uint32_t *)(void *)(dst_base + (size_t)y * (size_t)dst_stride);
            if (wl_format == CAPTURE_SHM_FORMAT_ARGB8888) {
                memcpy(drow, srow, (size_t)dw * 4u);
            } else {
                for (int x = 0; x < dw; x++) {
                    drow[x] = shm_pixel_to_argb32(load_u32(srow + (size_t)x * 4u),
                                                  wl_format);
                }
            }
        }
    } else if (!downscale) {
        for (int y = 0; y < dh; y++) {
            uint32_t *drow =
                (uint32_t *)(void *)(dst_base + (size_t)y * (size_t)dst_stride);
            for (int x = 0; x < dw; x++) {
                int bx = 0, by = 0;
                map_upright_to_buf(ox + x, oy + y, uw, uh, transform, &bx, &by);
                const uint8_t *p = src + (size_t)by * sstride + (size_t)bx * 4u;
                drow[x] = shm_pixel_to_argb32(load_u32(p), wl_format);
            }
        }
    } else {
        bool opaque = (wl_format == CAPTURE_SHM_FORMAT_XRGB8888 ||
                       wl_format == CAPTURE_SHM_FORMAT_XBGR8888);
        for (int dy = 0; dy < dh; dy++) {
            int sy0 = (int)(((uint64_t)dy * (uint64_t)rh) / (uint64_t)dh);
            int sy1 = (int)(((uint64_t)(dy + 1) * (uint64_t)rh) / (uint64_t)dh);
            if (sy1 <= sy0) sy1 = sy0 + 1;
            if (sy1 > rh) sy1 = rh;
            uint32_t *drow =
                (uint32_t *)(void *)(dst_base + (size_t)dy * (size_t)dst_stride);
            for (int dx = 0; dx < dw; dx++) {
                int sx0 = (int)(((uint64_t)dx * (uint64_t)rw) / (uint64_t)dw);
                int sx1 = (int)(((uint64_t)(dx + 1) * (uint64_t)rw) / (uint64_t)dw);
                if (sx1 <= sx0) sx1 = sx0 + 1;
                if (sx1 > rw) sx1 = rw;

                uint64_t sa = 0, sr = 0, sg = 0, sb = 0;
                uint64_t cnt = (uint64_t)(sx1 - sx0) * (uint64_t)(sy1 - sy0);
                if (transform == CAPTURE_TRANSFORM_NORMAL) {
                    for (int sy = sy0; sy < sy1; sy++) {
                        const uint8_t *srow =
                            src + (size_t)(oy + sy) * sstride + (size_t)ox * 4u;
                        for (int sx = sx0; sx < sx1; sx++) {
                            uint32_t argb = shm_pixel_to_argb32(
                                load_u32(srow + (size_t)sx * 4u), wl_format);
                            sa += (argb >> 24) & 0xFFu;
                            sr += (argb >> 16) & 0xFFu;
                            sg += (argb >> 8) & 0xFFu;
                            sb += argb & 0xFFu;
                        }
                    }
                } else {
                    for (int sy = sy0; sy < sy1; sy++) {
                        for (int sx = sx0; sx < sx1; sx++) {
                            int bx = 0, by = 0;
                            map_upright_to_buf(ox + sx, oy + sy, uw, uh,
                                               transform, &bx, &by);
                            const uint8_t *p = src + (size_t)by * sstride +
                                               (size_t)bx * 4u;
                            uint32_t argb = shm_pixel_to_argb32(load_u32(p),
                                                                wl_format);
                            sa += (argb >> 24) & 0xFFu;
                            sr += (argb >> 16) & 0xFFu;
                            sg += (argb >> 8) & 0xFFu;
                            sb += argb & 0xFFu;
                        }
                    }
                }
                uint32_t a = opaque ? 0xFFu
                                    : (uint32_t)((sa + cnt / 2u) / cnt);
                uint32_t r = (uint32_t)((sr + cnt / 2u) / cnt);
                uint32_t g = (uint32_t)((sg + cnt / 2u) / cnt);
                uint32_t b = (uint32_t)((sb + cnt / 2u) / cnt);
                drow[dx] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }

    cairo_surface_mark_dirty(surf);
    return surf;
}

static inline bool shm_pixel_is_empty(uint32_t px, uint32_t wl_format) {
    uint32_t argb = shm_pixel_to_argb32(px, wl_format);
    return (argb & 0xFF000000u) == 0u || (argb & 0x00FFFFFFu) == 0u;
}

static bool shm_row_is_empty(const uint8_t *src, size_t sstride,
                             int uw, int uh, uint32_t wl_format,
                             uint32_t transform, int uy) {
    if (transform == CAPTURE_TRANSFORM_NORMAL) {
        const uint8_t *row = src + (size_t)uy * sstride;
        for (int x = 0; x < uw; x++) {
            if (!shm_pixel_is_empty(load_u32(row + (size_t)x * 4u), wl_format))
                return false;
        }
        return true;
    }
    for (int x = 0; x < uw; x++) {
        int bx = 0, by = 0;
        map_upright_to_buf(x, uy, uw, uh, transform, &bx, &by);
        const uint8_t *p = src + (size_t)by * sstride + (size_t)bx * 4u;
        if (!shm_pixel_is_empty(load_u32(p), wl_format)) return false;
    }
    return true;
}

bool capture_shm_trim_padding(const uint8_t *src, int src_w, int src_h,
                              int stride, uint32_t wl_format,
                              uint32_t transform,
                              int expected_w, int expected_h,
                              int *out_x, int *out_y,
                              int *out_w, int *out_h) {
    if (!src || src_w <= 0 || src_h <= 0 ||
        src_w > CAPTURE_DECODE_MAX_DIM || src_h > CAPTURE_DECODE_MAX_DIM) {
        return false;
    }
    if (stride < src_w * 4 || !shm_format_supported(wl_format)) {
        return false;
    }
    if (!out_x || !out_y || !out_w || !out_h) return false;
    if (transform > CAPTURE_TRANSFORM_FLIPPED_270) {
        transform = CAPTURE_TRANSFORM_NORMAL;
    }

    bool swapped = (transform == CAPTURE_TRANSFORM_90 ||
                    transform == CAPTURE_TRANSFORM_270 ||
                    transform == CAPTURE_TRANSFORM_FLIPPED_90 ||
                    transform == CAPTURE_TRANSFORM_FLIPPED_270);
    int uw = swapped ? src_h : src_w;
    int uh = swapped ? src_w : src_h;

    int max_trim_x = (expected_w > 0 && uw > expected_w) ? (uw - expected_w) : 0;
    int max_trim_y = (expected_h > 0 && uh > expected_h) ? (uh - expected_h) : 0;
    if (max_trim_x == 0 && max_trim_y == 0) return false;

    size_t sstride = (size_t)stride;
    int pad_top = 0, pad_bottom = 0;
    if (max_trim_y > 0) {
        while (pad_top < max_trim_y &&
               shm_row_is_empty(src, sstride, uw, uh, wl_format, transform,
                                pad_top)) {
            pad_top++;
        }
        while (pad_bottom < max_trim_y &&
               uh - 1 - pad_bottom > pad_top &&
               shm_row_is_empty(src, sstride, uw, uh, wl_format, transform,
                                uh - 1 - pad_bottom)) {
            pad_bottom++;
        }
        if (pad_top + pad_bottom > max_trim_y) {
            if (pad_bottom > pad_top) {
                pad_top = max_trim_y - pad_bottom;
                if (pad_top < 0) pad_top = 0;
            } else {
                pad_bottom = max_trim_y - pad_top;
                if (pad_bottom < 0) pad_bottom = 0;
            }
        }
    }

    int pad_left = 0, pad_right = 0;
    if (max_trim_x > 0) {
        pad_left = max_trim_x;
        pad_right = max_trim_x;
        int y0 = pad_top;
        int y1 = uh - pad_bottom;
        for (int y = y0; y < y1 && (pad_left > 0 || pad_right > 0); y++) {
            if (transform == CAPTURE_TRANSFORM_NORMAL) {
                const uint8_t *row = src + (size_t)y * sstride;
                for (int x = 0; x < pad_left; x++) {
                    if (!shm_pixel_is_empty(load_u32(row + (size_t)x * 4u),
                                            wl_format)) {
                        pad_left = x;
                        break;
                    }
                }
                for (int k = 0; k < pad_right; k++) {
                    int x = uw - 1 - k;
                    if (!shm_pixel_is_empty(load_u32(row + (size_t)x * 4u),
                                            wl_format)) {
                        pad_right = k;
                        break;
                    }
                }
            } else {
                for (int x = 0; x < pad_left; x++) {
                    int bx = 0, by = 0;
                    map_upright_to_buf(x, y, uw, uh, transform, &bx, &by);
                    const uint8_t *p = src + (size_t)by * sstride + (size_t)bx * 4u;
                    if (!shm_pixel_is_empty(load_u32(p), wl_format)) {
                        pad_left = x;
                        break;
                    }
                }
                for (int k = 0; k < pad_right; k++) {
                    int x = uw - 1 - k;
                    int bx = 0, by = 0;
                    map_upright_to_buf(x, y, uw, uh, transform, &bx, &by);
                    const uint8_t *p = src + (size_t)by * sstride + (size_t)bx * 4u;
                    if (!shm_pixel_is_empty(load_u32(p), wl_format)) {
                        pad_right = k;
                        break;
                    }
                }
            }
        }
        if (pad_left + pad_right > max_trim_x) {
            if (pad_right > pad_left) {
                pad_left = max_trim_x - pad_right;
                if (pad_left < 0) pad_left = 0;
            } else {
                pad_right = max_trim_x - pad_left;
                if (pad_right < 0) pad_right = 0;
            }
        }
    }

    if (pad_left == 0 && pad_top == 0 && pad_right == 0 && pad_bottom == 0)
        return false;
    int rw = uw - pad_left - pad_right;
    int rh = uh - pad_top - pad_bottom;
    if (rw <= 0 || rh <= 0) return false;

    *out_x = pad_left;
    *out_y = pad_top;
    *out_w = rw;
    *out_h = rh;
    return true;
}
