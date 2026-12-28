/* capture.c — one-shot capture of a screen region for window previews.
 *
 * The compositor in use (MangoWM) advertises wlr-screencopy but its
 * implementation currently fails for shm buffers, while the newer
 * ext-image-copy-capture path works.  To keep this component simple and
 * robust across compositors, the capture is delegated to the `grim` utility
 * streaming raw binary PPM (P6) to stdout over a non-blocking pipe registered
 * on the main Reactor — zero temporary files on disk, zero PNG encode/decode
 * CPU, and bounded downscaling straight into a CAIRO_FORMAT_ARGB32 surface.
 * If grim is not installed, previews are simply unavailable and widgets fall
 * back to the window icon/title.
 */

#include "log.h"
#include "capture.h"
#include "capture_cache.h"
#include "core/bytebuf.h"
#include "wayland.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

#define CAPTURE_DEFAULT_TIMEOUT_MS 500
#define CAPTURE_MAX_BYTES          (32u * 1024u * 1024u)
#define CAPTURE_SYNC_MAX_BYTES     (64u * 1024u * 1024u)
#define CAPTURE_MAX_DIM            16384u

static int g_checked = -1;
static char g_grim[512];

static Reactor *g_reactor = NULL;
static Wl *g_wl = NULL;
static CaptureReq *g_active_head = NULL;

typedef enum {
    CAP_MODE_NONE = 0,
    CAP_MODE_WL_TOPLEVEL,
    CAP_MODE_WL_OUTPUT,
    CAP_MODE_GRIM,
} CapMode;

struct CaptureReq {
    struct CaptureReq *prev;
    struct CaptureReq *next;
    CapMode mode;

    int timer_id;
    int32_t max_w;
    int32_t max_h;
    int timeout_ms;
    CaptureCb cb;
    void *ud;

    /* Toplevel target metadata for fallback chain */
    bool has_target;
    int client_id;
    char foreign_id[128];
    char app_id[128];
    char title[256];
    int32_t x, y, width, height;
    bool is_visible;
    bool is_minimized;
    bool tried_wl_toplevel;
    bool tried_wl_output;
    bool tried_grim;

    /* Grim backend state */
    int fd;
    pid_t pid;
    ByteBuf buf;

    /* Wayland ext-image-copy-capture-v1 backend state */
    struct ext_image_capture_source_v1 *source;
    struct ext_image_copy_capture_session_v1 *session;
    struct ext_image_copy_capture_frame_v1 *frame;
    struct wl_buffer *wl_buf;
    int shm_fd;
    void *shm_data;
    size_t shm_size;
    uint32_t buf_w, buf_h;
    uint32_t buf_stride;
    uint32_t shm_format;
    bool has_shm_format;

    bool batch_started;
    uint32_t pending_w, pending_h;
    uint32_t pending_format;
    int pending_format_prio;
    bool pending_has_format;
    uint32_t constraints_seq;
    uint32_t frame_constraints_seq;
    uint32_t frame_transform;
    bool session_stopped;
    bool buffer_constraints_retried;

    int32_t out_x, out_y;
    int32_t out_scale;
};

static bool grim_path(void) {
    if (g_checked >= 0) return g_checked == 1;
    g_checked = 0;
    const char *env = getenv("PATH");
    if (env) {
        char copy[2048];
        snprintf(copy, sizeof(copy), "%s", env);
        char *save = NULL;
        for (char *tok = strtok_r(copy, ":", &save); tok;
             tok = strtok_r(NULL, ":", &save)) {
            snprintf(g_grim, sizeof(g_grim), "%s/grim", tok);
            if (access(g_grim, X_OK) == 0) {
                g_checked = 1;
                return true;
            }
        }
    }
    snprintf(g_grim, sizeof(g_grim), "/usr/bin/grim");
    if (access(g_grim, X_OK) == 0) {
        g_checked = 1;
        return true;
    }
    g_grim[0] = '\0';
    return false;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

#define CAP_DBG(fmt, ...) \
    do { if (getenv("MBAR_DEBUG")) \
        log_warn("[capture] " fmt "\n", ##__VA_ARGS__); } while (0)

/* ------------------------------------------------------------------ */
/* Binary PPM (P6) decoder + direct ARGB32 area downsampler            */
/* ------------------------------------------------------------------ */

static bool ppm_is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\v' || c == '\f';
}

static void ppm_skip_ws_and_comments(const unsigned char *buf, size_t len,
                                     size_t *pos) {
    while (*pos < len) {
        unsigned char c = buf[*pos];
        if (ppm_is_space(c)) {
            (*pos)++;
        } else if (c == '#') {
            (*pos)++;
            while (*pos < len && buf[*pos] != '\n' && buf[*pos] != '\r')
                (*pos)++;
        } else {
            break;
        }
    }
}

static bool ppm_read_uint(const unsigned char *buf, size_t len, size_t *pos,
                          uint32_t *out) {
    ppm_skip_ws_and_comments(buf, len, pos);
    if (*pos >= len || buf[*pos] < '0' || buf[*pos] > '9')
        return false;
    uint64_t val = 0;
    while (*pos < len && buf[*pos] >= '0' && buf[*pos] <= '9') {
        val = val * 10u + (uint64_t)(buf[*pos] - '0');
        if (val > 100000u) return false;
        (*pos)++;
    }
    *out = (uint32_t)val;
    return true;
}

/* Decode binary PPM (P6, maxval == 255) directly into a CAIRO_FORMAT_ARGB32
 * surface. When max_w > 0 && max_h > 0 and the decoded image exceeds those
 * bounds, area-average (box-filter) downsample in a single pass while
 * preserving aspect ratio, without allocating an intermediate full-size
 * Cairo surface. */
static cairo_surface_t *capture_decode_ppm(const unsigned char *data,
                                           size_t len,
                                           int32_t max_w, int32_t max_h) {
    if (!data || len < 14) return NULL;
    if (data[0] != 'P' || data[1] != '6') return NULL;

    size_t pos = 2;
    if (pos >= len || (!ppm_is_space(data[pos]) && data[pos] != '#'))
        return NULL;

    uint32_t sw = 0, sh = 0, maxval = 0;
    if (!ppm_read_uint(data, len, &pos, &sw)) return NULL;
    if (pos >= len || (!ppm_is_space(data[pos]) && data[pos] != '#'))
        return NULL;
    if (!ppm_read_uint(data, len, &pos, &sh)) return NULL;
    if (pos >= len || (!ppm_is_space(data[pos]) && data[pos] != '#'))
        return NULL;
    if (!ppm_read_uint(data, len, &pos, &maxval)) return NULL;

    /* Optional comment after maxval before the single terminating whitespace
     * byte; consume strictly ONE whitespace byte because raw RGB pixels begin
     * immediately after it and may start with whitespace or '#'. */
    if (pos < len && data[pos] == '#') {
        while (pos < len && data[pos] != '\n' && data[pos] != '\r')
            pos++;
    }
    if (pos >= len || !ppm_is_space(data[pos])) return NULL;
    pos++;

    if (sw == 0 || sh == 0 || sw > CAPTURE_MAX_DIM || sh > CAPTURE_MAX_DIM)
        return NULL;
    if (maxval != 255u) return NULL;

    uint64_t npixels = (uint64_t)sw * (uint64_t)sh;
    if (npixels == 0 || npixels > SIZE_MAX / 3u) return NULL;
    size_t rgb_bytes = (size_t)(npixels * 3u);
    if (len - pos < rgb_bytes) return NULL;

    const unsigned char *rgb = data + pos;
    bool downscale = (max_w > 0 && max_h > 0 &&
                      (sw > (uint32_t)max_w || sh > (uint32_t)max_h));

    int dw, dh;
    if (downscale) {
        double sx = (double)max_w / (double)sw;
        double sy = (double)max_h / (double)sh;
        double s = sx < sy ? sx : sy;
        dw = (int)((double)sw * s + 0.5);
        dh = (int)((double)sh * s + 0.5);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        if (dw > max_w) dw = max_w;
        if (dh > max_h) dh = max_h;
    } else {
        dw = (int)sw;
        dh = (int)sh;
    }

    cairo_surface_t *surf =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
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

    if (!downscale) {
        for (uint32_t y = 0; y < sh; y++) {
            const unsigned char *srow = rgb + (size_t)y * (size_t)sw * 3u;
            uint32_t *drow =
                (uint32_t *)(void *)(dst_base + (size_t)y * (size_t)dst_stride);
            for (uint32_t x = 0; x < sw; x++) {
                uint32_t r = srow[x * 3u + 0u];
                uint32_t g = srow[x * 3u + 1u];
                uint32_t b = srow[x * 3u + 2u];
                drow[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    } else {
        size_t src_row_bytes = (size_t)sw * 3u;
        for (int dy = 0; dy < dh; dy++) {
            uint32_t sy0 = (uint32_t)(((uint64_t)dy * (uint64_t)sh) /
                                      (uint64_t)dh);
            uint32_t sy1 = (uint32_t)(((uint64_t)(dy + 1) * (uint64_t)sh) /
                                      (uint64_t)dh);
            if (sy1 <= sy0) sy1 = sy0 + 1u;
            if (sy1 > sh) sy1 = sh;
            uint32_t *drow =
                (uint32_t *)(void *)(dst_base + (size_t)dy * (size_t)dst_stride);
            for (int dx = 0; dx < dw; dx++) {
                uint32_t sx0 = (uint32_t)(((uint64_t)dx * (uint64_t)sw) /
                                          (uint64_t)dw);
                uint32_t sx1 = (uint32_t)(((uint64_t)(dx + 1) * (uint64_t)sw) /
                                          (uint64_t)dw);
                if (sx1 <= sx0) sx1 = sx0 + 1u;
                if (sx1 > sw) sx1 = sw;

                uint64_t sr = 0, sg = 0, sb = 0;
                uint64_t cnt = (uint64_t)(sx1 - sx0) * (uint64_t)(sy1 - sy0);
                for (uint32_t sy = sy0; sy < sy1; sy++) {
                    const unsigned char *srow =
                        rgb + (size_t)sy * src_row_bytes;
                    for (uint32_t sx = sx0; sx < sx1; sx++) {
                        sr += srow[sx * 3u + 0u];
                        sg += srow[sx * 3u + 1u];
                        sb += srow[sx * 3u + 2u];
                    }
                }
                uint32_t r = (uint32_t)((sr + cnt / 2u) / cnt);
                uint32_t g = (uint32_t)((sg + cnt / 2u) / cnt);
                uint32_t b = (uint32_t)((sb + cnt / 2u) / cnt);
                drow[dx] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }

    cairo_surface_mark_dirty(surf);
    return surf;
}

/* ------------------------------------------------------------------ */
/* Spawn `grim -g <geom> -t ppm [-s <scale>] -` writing to a pipe     */
/* ------------------------------------------------------------------ */

static int capture_spawn_grim(int32_t x, int32_t y, int32_t w, int32_t h,
                              int32_t max_w, int32_t max_h, pid_t *pid_out) {
    if (w <= 0 || h <= 0 || !pid_out) return -1;
    if (!grim_path()) {
        CAP_DBG("grim not found");
        return -1;
    }

    char geom[64];
    snprintf(geom, sizeof(geom), "%d,%d %dx%d", (int)x, (int)y, (int)w, (int)h);

    char scale_str[32];
    char *argv[10];
    int argc = 0;
    argv[argc++] = "grim";
    argv[argc++] = "-g";
    argv[argc++] = geom;
    argv[argc++] = "-t";
    argv[argc++] = "ppm";

    if (max_w > 0 && max_h > 0) {
        double sx = (double)max_w / (double)w;
        double sy = (double)max_h / (double)h;
        double scale = sx < sy ? sx : sy;
        if (scale < 0.05) scale = 0.05;
        if ((double)w * scale < 1.0) scale = 1.0 / (double)w;
        if ((double)h * scale < 1.0) scale = 1.0 / (double)h;
        if (scale > 1.0) scale = 1.0;

        if (scale >= 0.999) {
            snprintf(scale_str, sizeof(scale_str), "1");
        } else {
            /* Format with integer arithmetic so LC_NUMERIC never emits ','.
             * Floor to avoid 1px overshoot past max_w/max_h, while ensuring
             * grim always receives >= 1px on both axes. */
            int scaled = (int)(scale * 10000.0);
            if (scaled < 1) scaled = 1;
            if ((int64_t)w * scaled < 10000)
                scaled = (int)((10000 + (int64_t)w - 1) / (int64_t)w);
            if ((int64_t)h * scaled < 10000)
                scaled = (int)((10000 + (int64_t)h - 1) / (int64_t)h);
            if (scaled >= 10000)
                snprintf(scale_str, sizeof(scale_str), "1");
            else
                snprintf(scale_str, sizeof(scale_str), "0.%04d", scaled);
        }
        argv[argc++] = "-s";
        argv[argc++] = scale_str;
    }

    argv[argc++] = "-";
    argv[argc] = NULL;

    /* Create pipe with O_CLOEXEC; set O_NONBLOCK only on the parent's read
     * end so grim's stdout remains blocking and cannot fail with EAGAIN. */
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return -1;
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl < 0 || fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK) < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGUSR1, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);

        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        close(pfd[0]);
        if (pfd[1] != STDOUT_FILENO) {
            if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
            close(pfd[1]);
        } else {
            (void)fcntl(STDOUT_FILENO, F_SETFD, 0);
        }
        execv(g_grim, argv);
        _exit(127);
    }

    close(pfd[1]);
    *pid_out = pid;
    return pfd[0];
}

/* ------------------------------------------------------------------ */
/* Asynchronous reactor-driven capture                                 */
/* ------------------------------------------------------------------ */

static void capture_req_link(CaptureReq *req) {
    req->prev = NULL;
    req->next = g_active_head;
    if (g_active_head) g_active_head->prev = req;
    g_active_head = req;
}

static void capture_req_unlink(CaptureReq *req) {
    if (req->prev) req->prev->next = req->next;
    else if (g_active_head == req) g_active_head = req->next;
    if (req->next) req->next->prev = req->prev;
    req->prev = NULL;
    req->next = NULL;
}

static void capture_wl_free_buffer(CaptureReq *req) {
    if (req->wl_buf) {
        wl_buffer_destroy(req->wl_buf);
        req->wl_buf = NULL;
    }
    if (req->shm_data && req->shm_size > 0) {
        munmap(req->shm_data, req->shm_size);
        req->shm_data = NULL;
    }
    if (req->shm_fd >= 0) {
        close(req->shm_fd);
        req->shm_fd = -1;
    }
    req->shm_size = 0;
    req->buf_stride = 0;
}

static void capture_wl_cleanup(CaptureReq *req) {
    if (req->frame) {
        ext_image_copy_capture_frame_v1_destroy(req->frame);
        req->frame = NULL;
    }
    if (req->session) {
        ext_image_copy_capture_session_v1_destroy(req->session);
        req->session = NULL;
    }
    if (req->source) {
        ext_image_capture_source_v1_destroy(req->source);
        req->source = NULL;
    }
    capture_wl_free_buffer(req);
    req->buf_w = 0;
    req->buf_h = 0;
    req->shm_format = 0;
    req->has_shm_format = false;
    req->batch_started = false;
    req->pending_w = 0;
    req->pending_h = 0;
    req->pending_format = 0;
    req->pending_format_prio = 0;
    req->pending_has_format = false;
    req->constraints_seq = 0;
    req->frame_constraints_seq = 0;
    req->frame_transform = 0;
    req->session_stopped = false;
    req->buffer_constraints_retried = false;
    if (req->mode == CAP_MODE_WL_TOPLEVEL || req->mode == CAP_MODE_WL_OUTPUT)
        req->mode = CAP_MODE_NONE;
}

static void capture_req_cleanup(CaptureReq *req, bool kill_child) {
    capture_req_unlink(req);
    capture_wl_cleanup(req);
    if (req->fd >= 0) {
        if (g_reactor) reactor_del_fd(g_reactor, req->fd);
        close(req->fd);
        req->fd = -1;
    }
    if (req->timer_id > 0) {
        if (g_reactor) reactor_cancel_timer(g_reactor, req->timer_id);
        req->timer_id = 0;
    }
    if (req->pid > 0) {
        if (kill_child) kill(req->pid, SIGKILL);
        (void)waitpid(req->pid, NULL, WNOHANG);
        req->pid = -1;
    }
    req->mode = CAP_MODE_NONE;
    bytebuf_free(&req->buf);
}

static void capture_finish(CaptureReq *req, cairo_surface_t *surf,
                           bool kill_child) {
    CaptureCb cb = req->cb;
    void *ud = req->ud;
    req->cb = NULL;
    capture_req_cleanup(req, kill_child);
    free(req);
    if (cb)
        cb(surf, ud);
    else if (surf)
        cairo_surface_destroy(surf);
}

static void capture_on_fd(void *ud, int fd, EventMask events);
static void capture_on_timeout(void *ud, int timer_id);

/* ------------------------------------------------------------------ */
/* Native ext-image-copy-capture-v1 backend                            */
/* ------------------------------------------------------------------ */

static int shm_format_priority(uint32_t format) {
    switch (format) {
    case CAPTURE_SHM_FORMAT_ARGB8888: return 4;
    case CAPTURE_SHM_FORMAT_XRGB8888: return 3;
    case CAPTURE_SHM_FORMAT_ABGR8888: return 2;
    case CAPTURE_SHM_FORMAT_XBGR8888: return 1;
    default:                          return 0;
    }
}

static bool capture_wl_alloc_buffer(CaptureReq *req) {
    struct wl_shm *shm = g_wl ? wayland_shm(g_wl) : NULL;
    if (!shm || req->buf_w == 0 || req->buf_h == 0 ||
        req->buf_w > CAPTURE_MAX_DIM || req->buf_h > CAPTURE_MAX_DIM ||
        !req->has_shm_format) {
        return false;
    }
    size_t stride = (size_t)req->buf_w * 4u;
    if ((size_t)req->buf_h > (size_t)INT32_MAX / stride) return false;
    size_t size = stride * (size_t)req->buf_h;
    if (size == 0 || size > CAPTURE_SYNC_MAX_BYTES) return false;

    capture_wl_free_buffer(req);

    int fd = memfd_create("mbar-capture", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return false;
    }
    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        close(fd);
        return false;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    if (!pool) {
        munmap(ptr, size);
        close(fd);
        return false;
    }
    struct wl_buffer *buf = wl_shm_pool_create_buffer(
        pool, 0, (int32_t)req->buf_w, (int32_t)req->buf_h,
        (int32_t)stride, req->shm_format);
    wl_shm_pool_destroy(pool);
    if (!buf) {
        munmap(ptr, size);
        close(fd);
        return false;
    }

    req->shm_fd = fd;
    req->shm_data = ptr;
    req->shm_size = size;
    req->buf_stride = (uint32_t)stride;
    req->wl_buf = buf;
    return true;
}

static bool capture_try_fallback(CaptureReq *req);

static void capture_wl_fail_or_fallback(CaptureReq *req, const char *why) {
    CAP_DBG("wl capture failed (mode=%d): %s", (int)req->mode, why);
    capture_wl_cleanup(req);
    if (capture_try_fallback(req)) return;
    capture_finish(req, NULL, false);
}

static void frame_transform(void *data,
                            struct ext_image_copy_capture_frame_v1 *frame,
                            uint32_t transform) {
    (void)frame;
    CaptureReq *req = data;
    req->frame_transform = transform;
}

static void frame_damage(void *data,
                         struct ext_image_copy_capture_frame_v1 *frame,
                         int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)data; (void)frame; (void)x; (void)y; (void)width; (void)height;
}

static void frame_presentation_time(void *data,
                                    struct ext_image_copy_capture_frame_v1 *frame,
                                    uint32_t tv_sec_hi, uint32_t tv_sec_lo,
                                    uint32_t tv_nsec) {
    (void)data; (void)frame; (void)tv_sec_hi; (void)tv_sec_lo; (void)tv_nsec;
}

static void frame_ready(void *data,
                        struct ext_image_copy_capture_frame_v1 *frame) {
    (void)frame;
    CaptureReq *req = data;
    int crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0;
    if (req->mode == CAP_MODE_WL_OUTPUT) {
        int scale = req->out_scale > 0 ? req->out_scale : 1;
        crop_x = (req->x - req->out_x) * scale;
        crop_y = (req->y - req->out_y) * scale;
        crop_w = req->width * scale;
        crop_h = req->height * scale;
    } else if (req->mode == CAP_MODE_WL_TOPLEVEL &&
               req->shm_data && req->buf_w > 0 && req->buf_h > 0 &&
               req->buf_stride >= req->buf_w * 4u &&
               req->width > 0 && req->height > 0) {
        int scale = req->out_scale > 0 ? req->out_scale : 1;
        if (scale > 16) scale = 16;
        int64_t exp_w = (int64_t)req->width * scale;
        int64_t exp_h = (int64_t)req->height * scale;
        if (exp_w > 0 && exp_w <= CAPTURE_MAX_DIM &&
            exp_h > 0 && exp_h <= CAPTURE_MAX_DIM) {
            if (capture_shm_trim_padding(
                    (const uint8_t *)req->shm_data,
                    (int)req->buf_w, (int)req->buf_h, (int)req->buf_stride,
                    req->shm_format, req->frame_transform,
                    (int)exp_w, (int)exp_h,
                    &crop_x, &crop_y, &crop_w, &crop_h)) {
                CAP_DBG("wl toplevel trimmed padding: %ux%u -> crop %d,%d %dx%d (win %dx%d@%dx)",
                        req->buf_w, req->buf_h, crop_x, crop_y, crop_w, crop_h,
                        req->width, req->height, scale);
            }
        }
    }

    cairo_surface_t *surf = NULL;
    if (req->shm_data && req->buf_w > 0 && req->buf_h > 0 &&
        req->buf_stride >= req->buf_w * 4u) {
        surf = capture_shm_to_cairo(
            (const uint8_t *)req->shm_data,
            (int)req->buf_w, (int)req->buf_h, (int)req->buf_stride,
            req->shm_format, crop_x, crop_y, crop_w, crop_h,
            req->frame_transform, req->max_w, req->max_h);
    }
    CAP_DBG("wl capture ready (mode=%d %ux%u fmt=0x%x tr=%u ok=%d)",
            (int)req->mode, req->buf_w, req->buf_h, req->shm_format,
            req->frame_transform, surf != NULL);
    if (!surf) {
        capture_wl_fail_or_fallback(req, "decode failed");
        return;
    }
    capture_finish(req, surf, false);
}

static bool capture_wl_start_frame(CaptureReq *req);

static void frame_failed(void *data,
                         struct ext_image_copy_capture_frame_v1 *frame,
                         uint32_t reason) {
    CaptureReq *req = data;
    if (req->frame == frame) {
        ext_image_copy_capture_frame_v1_destroy(req->frame);
        req->frame = NULL;
    }
    if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS &&
        !req->buffer_constraints_retried && !req->session_stopped) {
        req->buffer_constraints_retried = true;
        if (req->constraints_seq != req->frame_constraints_seq) {
            if (capture_wl_start_frame(req)) return;
            capture_wl_fail_or_fallback(req, "constraint retry failed");
            return;
        }
        /* Wait for the compositor's new constraint batch + done event. */
        return;
    }
    capture_wl_fail_or_fallback(req, reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED
                                         ? "frame stopped" : "frame failed");
}

static const struct ext_image_copy_capture_frame_v1_listener frame_listener = {
    .transform = frame_transform,
    .damage = frame_damage,
    .presentation_time = frame_presentation_time,
    .ready = frame_ready,
    .failed = frame_failed,
};

static bool capture_wl_start_frame(CaptureReq *req) {
    if (!req->session || req->frame || req->session_stopped) return false;
    if (!capture_wl_alloc_buffer(req)) return false;

    req->frame_transform = 0;
    req->frame_constraints_seq = req->constraints_seq;
    req->frame = ext_image_copy_capture_session_v1_create_frame(req->session);
    if (!req->frame) {
        capture_wl_free_buffer(req);
        return false;
    }
    ext_image_copy_capture_frame_v1_add_listener(req->frame, &frame_listener, req);
    ext_image_copy_capture_frame_v1_attach_buffer(req->frame, req->wl_buf);
    ext_image_copy_capture_frame_v1_damage_buffer(req->frame, 0, 0,
                                                  (int32_t)req->buf_w,
                                                  (int32_t)req->buf_h);
    ext_image_copy_capture_frame_v1_capture(req->frame);
    wayland_flush(g_wl);
    return true;
}

static void session_begin_batch(CaptureReq *req) {
    if (!req->batch_started) {
        req->batch_started = true;
        req->pending_w = 0;
        req->pending_h = 0;
        req->pending_format = 0;
        req->pending_format_prio = 0;
        req->pending_has_format = false;
    }
}

static void session_buffer_size(void *data,
                                struct ext_image_copy_capture_session_v1 *session,
                                uint32_t width, uint32_t height) {
    (void)session;
    CaptureReq *req = data;
    session_begin_batch(req);
    req->pending_w = width;
    req->pending_h = height;
}

static void session_shm_format(void *data,
                               struct ext_image_copy_capture_session_v1 *session,
                               uint32_t format) {
    (void)session;
    CaptureReq *req = data;
    session_begin_batch(req);
    int prio = shm_format_priority(format);
    if (prio > 0 && (!req->pending_has_format || prio > req->pending_format_prio)) {
        req->pending_format = format;
        req->pending_format_prio = prio;
        req->pending_has_format = true;
    }
}

static void session_dmabuf_device(void *data,
                                  struct ext_image_copy_capture_session_v1 *session,
                                  struct wl_array *device) {
    (void)data; (void)session; (void)device;
}

static void session_dmabuf_format(void *data,
                                  struct ext_image_copy_capture_session_v1 *session,
                                  uint32_t format, struct wl_array *modifiers) {
    (void)data; (void)session; (void)format; (void)modifiers;
}

static void session_done(void *data,
                         struct ext_image_copy_capture_session_v1 *session) {
    (void)session;
    CaptureReq *req = data;
    req->batch_started = false;
    if (req->pending_w > 0 && req->pending_h > 0) {
        req->buf_w = req->pending_w;
        req->buf_h = req->pending_h;
    }
    if (req->pending_has_format) {
        req->shm_format = req->pending_format;
        req->has_shm_format = true;
    }
    req->constraints_seq++;
    if (req->session_stopped || req->frame) return;
    if (!req->has_shm_format || req->buf_w == 0 || req->buf_h == 0) {
        capture_wl_fail_or_fallback(req, "no supported shm format or size");
        return;
    }
    if (!capture_wl_start_frame(req)) {
        capture_wl_fail_or_fallback(req, "buffer/frame creation failed");
    }
}

static void session_stopped(void *data,
                            struct ext_image_copy_capture_session_v1 *session) {
    (void)session;
    CaptureReq *req = data;
    req->session_stopped = true;
    capture_wl_fail_or_fallback(req, "session stopped");
}

static const struct ext_image_copy_capture_session_v1_listener session_listener = {
    .buffer_size = session_buffer_size,
    .shm_format = session_shm_format,
    .dmabuf_device = session_dmabuf_device,
    .dmabuf_format = session_dmabuf_format,
    .done = session_done,
    .stopped = session_stopped,
};

static bool capture_wl_begin_session(CaptureReq *req, CapMode mode,
                                     struct ext_image_capture_source_v1 *source) {
    struct ext_image_copy_capture_manager_v1 *mgr =
        g_wl ? wayland_copy_capture_mgr(g_wl) : NULL;
    if (!mgr || !source) {
        if (source) ext_image_capture_source_v1_destroy(source);
        return false;
    }
    struct ext_image_copy_capture_session_v1 *session =
        ext_image_copy_capture_manager_v1_create_session(mgr, source, 0);
    if (!session) {
        ext_image_capture_source_v1_destroy(source);
        return false;
    }
    req->mode = mode;
    req->source = source;
    req->session = session;
    ext_image_copy_capture_session_v1_add_listener(session, &session_listener, req);
    wayland_flush(g_wl);
    return true;
}

static bool capture_ensure_timer(CaptureReq *req) {
    if (req->timer_id > 0) return true;
    if (!g_reactor) return false;
    int tmo = req->timeout_ms > 0 ? req->timeout_ms : CAPTURE_DEFAULT_TIMEOUT_MS;
    req->timer_id = reactor_add_timer(g_reactor, tmo, false,
                                      capture_on_timeout, req);
    return req->timer_id > 0;
}

static bool capture_try_fallback(CaptureReq *req) {
    if (!req->has_target || !g_reactor) return false;

    if (!req->tried_wl_toplevel) {
        req->tried_wl_toplevel = true;
        if (g_wl && wayland_shm(g_wl) && wayland_copy_capture_mgr(g_wl) &&
            wayland_toplevel_source_mgr(g_wl) && wayland_has_toplevel_list(g_wl)) {
            bool ambiguous = false;
            struct ext_foreign_toplevel_handle_v1 *tl = wayland_find_toplevel(
                g_wl, req->foreign_id, req->app_id, req->title, &ambiguous);
            if (tl) {
                int oscale = 1;
                if (req->width > 0 && req->height > 0) {
                    if (!wayland_find_output_for_rect(
                            g_wl, req->x, req->y, req->width, req->height,
                            NULL, NULL, &oscale) &&
                        wayland_output_count(g_wl) == 1) {
                        const WlOutputInfo *oi = wayland_output(g_wl, 0);
                        if (oi && oi->scale > 0) oscale = oi->scale;
                    }
                }
                req->out_scale = oscale > 0 ? oscale : 1;
                struct ext_image_capture_source_v1 *src =
                    ext_foreign_toplevel_image_capture_source_manager_v1_create_source(
                        wayland_toplevel_source_mgr(g_wl), tl);
                if (src && capture_wl_begin_session(req, CAP_MODE_WL_TOPLEVEL, src) &&
                    capture_ensure_timer(req)) {
                    CAP_DBG("started wl toplevel capture for client %d", req->client_id);
                    return true;
                }
                capture_wl_cleanup(req);
            } else {
                CAP_DBG("no unique foreign toplevel for client %d (ambiguous=%d)",
                        req->client_id, (int)ambiguous);
            }
        }
    }

    if (req->is_visible && !req->is_minimized &&
        req->width > 0 && req->height > 0 && !req->tried_wl_output) {
        req->tried_wl_output = true;
        if (g_wl && wayland_shm(g_wl) && wayland_copy_capture_mgr(g_wl) &&
            wayland_output_source_mgr(g_wl)) {
            int ox = 0, oy = 0, oscale = 1;
            struct wl_output *out = wayland_find_output_for_rect(
                g_wl, req->x, req->y, req->width, req->height,
                &ox, &oy, &oscale);
            if (out) {
                req->out_x = ox;
                req->out_y = oy;
                req->out_scale = oscale;
                struct ext_image_capture_source_v1 *src =
                    ext_output_image_capture_source_manager_v1_create_source(
                        wayland_output_source_mgr(g_wl), out);
                if (src && capture_wl_begin_session(req, CAP_MODE_WL_OUTPUT, src) &&
                    capture_ensure_timer(req)) {
                    CAP_DBG("started wl output-crop capture for client %d", req->client_id);
                    return true;
                }
                capture_wl_cleanup(req);
            }
        }
    }

    if (req->is_visible && !req->is_minimized &&
        req->width > 0 && req->height > 0 && !req->tried_grim) {
        req->tried_grim = true;
        pid_t pid = -1;
        int fd = capture_spawn_grim(req->x, req->y, req->width, req->height,
                                    req->max_w, req->max_h, &pid);
        if (fd >= 0) {
            req->fd = fd;
            req->pid = pid;
            req->mode = CAP_MODE_GRIM;
            if (reactor_add_fd(g_reactor, req->fd, EV_READ, capture_on_fd, req) &&
                capture_ensure_timer(req)) {
                CAP_DBG("started grim fallback capture for client %d", req->client_id);
                return true;
            }
            if (req->fd >= 0) {
                reactor_del_fd(g_reactor, req->fd);
                close(req->fd);
                req->fd = -1;
            }
            if (req->pid > 0) {
                kill(req->pid, SIGKILL);
                (void)waitpid(req->pid, NULL, WNOHANG);
                req->pid = -1;
            }
            req->mode = CAP_MODE_NONE;
        }
    }

    return false;
}

static void capture_on_fd(void *ud, int fd, EventMask events) {
    CaptureReq *req = ud;
    char tmp[16384];

    for (;;) {
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n > 0) {
            if (req->buf.len > CAPTURE_MAX_BYTES - (size_t)n ||
                !bytebuf_append(&req->buf, tmp, (size_t)n)) {
                CAP_DBG("async capture exceeded %u byte cap or OOM",
                        (unsigned)CAPTURE_MAX_BYTES);
                capture_finish(req, NULL, true);
                return;
            }
            continue;
        }
        if (n == 0) {
            cairo_surface_t *surf = NULL;
            if (req->buf.len > 0) {
                surf = capture_decode_ppm((const unsigned char *)req->buf.data,
                                          req->buf.len,
                                          req->max_w, req->max_h);
            }
            CAP_DBG("async grim eof bytes=%zu ok=%d",
                    req->buf.len, surf != NULL);
            capture_finish(req, surf, false);
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (events & EV_ERR) {
                capture_finish(req, NULL, true);
                return;
            }
            return;
        }
        capture_finish(req, NULL, true);
        return;
    }
}

static void capture_on_timeout(void *ud, int timer_id) {
    CaptureReq *req = ud;
    (void)timer_id;
    req->timer_id = 0; /* already popped by reactor */
    if (req->mode == CAP_MODE_WL_TOPLEVEL || req->mode == CAP_MODE_WL_OUTPUT) {
        CAP_DBG("async wl capture timed out (mode=%d)", (int)req->mode);
        capture_wl_fail_or_fallback(req, "timeout");
        return;
    }
    CAP_DBG("async grim timed out (pid=%d)", (int)req->pid);
    capture_finish(req, NULL, true);
}

void capture_set_reactor(Reactor *r) {
    if (g_reactor == r) return;
    while (g_active_head) {
        CaptureReq *req = g_active_head;
        req->cb = NULL;
        capture_req_cleanup(req, true);
        free(req);
    }
    g_reactor = r;
}

void capture_set_wayland(struct Wl *wl) {
    if (g_wl == wl) return;
    if (!wl) {
        CaptureReq *req = g_active_head;
        while (req) {
            CaptureReq *next = req->next;
            if (req->mode == CAP_MODE_WL_TOPLEVEL ||
                req->mode == CAP_MODE_WL_OUTPUT) {
                req->cb = NULL;
                capture_req_cleanup(req, false);
                free(req);
            }
            req = next;
        }
    }
    g_wl = wl;
}

CaptureReq *capture_region_async(int32_t x, int32_t y, int32_t w, int32_t h,
                                 int32_t max_w, int32_t max_h,
                                 int timeout_ms, CaptureCb cb, void *ud) {
    if (w <= 0 || h <= 0 || !cb || !g_reactor) return NULL;
    if (timeout_ms <= 0) timeout_ms = CAPTURE_DEFAULT_TIMEOUT_MS;

    pid_t pid = -1;
    int fd = capture_spawn_grim(x, y, w, h, max_w, max_h, &pid);
    if (fd < 0) return NULL;

    CaptureReq *req = calloc(1, sizeof(*req));
    if (!req) {
        close(fd);
        kill(pid, SIGKILL);
        (void)waitpid(pid, NULL, WNOHANG);
        return NULL;
    }
    req->mode = CAP_MODE_GRIM;
    req->fd = fd;
    req->pid = pid;
    req->shm_fd = -1;
    req->max_w = max_w;
    req->max_h = max_h;
    req->timeout_ms = timeout_ms;
    req->cb = cb;
    req->ud = ud;
    bytebuf_init(&req->buf);

    if (!reactor_add_fd(g_reactor, req->fd, EV_READ, capture_on_fd, req)) {
        capture_req_cleanup(req, true);
        free(req);
        return NULL;
    }
    req->timer_id = reactor_add_timer(g_reactor, timeout_ms, false,
                                      capture_on_timeout, req);
    if (req->timer_id <= 0) {
        capture_req_cleanup(req, true);
        free(req);
        return NULL;
    }

    capture_req_link(req);
    return req;
}

CaptureReq *capture_toplevel_async(const CaptureTarget *target,
                                   int max_w, int max_h,
                                   int timeout_ms, CaptureCb cb, void *userdata) {
    if (!target || !cb || !g_reactor) return NULL;
    if (timeout_ms <= 0) timeout_ms = CAPTURE_DEFAULT_TIMEOUT_MS;

    CaptureReq *req = calloc(1, sizeof(*req));
    if (!req) return NULL;
    req->fd = -1;
    req->pid = -1;
    req->shm_fd = -1;
    req->max_w = max_w;
    req->max_h = max_h;
    req->timeout_ms = timeout_ms;
    req->cb = cb;
    req->ud = userdata;
    req->has_target = true;
    req->client_id = target->client_id;
    snprintf(req->foreign_id, sizeof(req->foreign_id), "%s",
             target->foreign_id ? target->foreign_id : "");
    snprintf(req->app_id, sizeof(req->app_id), "%s",
             target->app_id ? target->app_id : "");
    snprintf(req->title, sizeof(req->title), "%s",
             target->title ? target->title : "");
    req->x = target->x;
    req->y = target->y;
    req->width = target->width;
    req->height = target->height;
    req->is_visible = target->is_visible;
    req->is_minimized = target->is_minimized;
    bytebuf_init(&req->buf);

    capture_req_link(req);
    if (!capture_try_fallback(req)) {
        req->cb = NULL;
        capture_req_cleanup(req, true);
        free(req);
        return NULL;
    }
    return req;
}

void capture_cancel(CaptureReq *req) {
    if (!req) return;
    req->cb = NULL;
    capture_req_cleanup(req, true);
    free(req);
}

/* ------------------------------------------------------------------ */
/* Synchronous fallback capture (zero temp files, direct ARGB32)       */
/* ------------------------------------------------------------------ */

static cairo_surface_t *capture_region_sync_bounded(int32_t x, int32_t y,
                                                    int32_t w, int32_t h,
                                                    int32_t max_w,
                                                    int32_t max_h,
                                                    int timeout_ms) {
    if (w <= 0 || h <= 0) return NULL;
    if (timeout_ms <= 0) timeout_ms = 400;

    pid_t pid = -1;
    int fd = capture_spawn_grim(x, y, w, h, max_w, max_h, &pid);
    if (fd < 0) return NULL;

    ByteBuf buf;
    bytebuf_init(&buf);
    size_t max_bytes =
        (max_w > 0 && max_h > 0) ? CAPTURE_MAX_BYTES : CAPTURE_SYNC_MAX_BYTES;
    long long deadline = now_ms() + timeout_ms;
    bool eof = false;
    bool failed = false;

    while (!eof && !failed) {
        long long rem = deadline - now_ms();
        if (rem <= 0) {
            CAP_DBG("grim timed out after %d ms", timeout_ms);
            failed = true;
            break;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int wait = rem > INT_MAX ? INT_MAX : (int)rem;
        int rc = poll(&pfd, 1, wait);
        if (rc < 0) {
            if (errno == EINTR) continue;
            failed = true;
            break;
        }
        if (rc == 0) {
            CAP_DBG("grim timed out after %d ms", timeout_ms);
            failed = true;
            break;
        }

        char tmp[16384];
        for (;;) {
            ssize_t n = read(fd, tmp, sizeof(tmp));
            if (n > 0) {
                if (buf.len > max_bytes - (size_t)n ||
                    !bytebuf_append(&buf, tmp, (size_t)n)) {
                    failed = true;
                    break;
                }
                continue;
            }
            if (n == 0) {
                eof = true;
                break;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (pfd.revents & POLLERR) failed = true;
                break;
            }
            failed = true;
            break;
        }
    }

    close(fd);
    if (failed) kill(pid, SIGKILL);
    (void)waitpid(pid, NULL, WNOHANG);

    cairo_surface_t *surf = NULL;
    if (!failed && buf.len > 0) {
        surf = capture_decode_ppm((const unsigned char *)buf.data, buf.len,
                                  max_w, max_h);
    }
    bytebuf_free(&buf);
    return surf;
}

cairo_surface_t *capture_region(int32_t x, int32_t y, int32_t w, int32_t h,
                                int timeout_ms) {
    return capture_region_sync_bounded(x, y, w, h, 0, 0, timeout_ms);
}

bool capture_available(void) {
    return wayland_capture_available(g_wl) || grim_path();
}

bool capture_has_native_toplevel(void) {
    return g_wl && wayland_shm(g_wl) && wayland_copy_capture_mgr(g_wl) &&
           wayland_toplevel_source_mgr(g_wl) && wayland_has_toplevel_list(g_wl);
}
