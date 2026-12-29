/* wallpaper.c — folder wallpapers with per-monitor config and frame-synced
 * fade / slide / wipe transitions. */

#include "log.h"
#include "wallpaper.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <cairo/cairo.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "icon.h"
#include "render.h"

extern char **environ;

#define MAX_FILES 512

typedef struct {
    char name[64];
    char folder[256];
    int interval_sec;
    char effect[32];
    int animation_ms;
    char order[16];
    char mode[16];
    char drag_icon[MAX_STRING];
    bool enabled;

    WlSurface *surface;
    bool configured;
    int width, height;

    char **files;
    int nfiles;
    int cur;
    int next;

    cairo_surface_t *cur_img;
    cairo_surface_t *next_img;

    bool animating;
    long long anim_start;
    long long next_cycle;
    long long last_frame_ms; /* last time a frame was committed */

    cairo_surface_t *blur_img;
    cairo_surface_t *drag_icon_img;
    bool drag_icon_owned;
    bool drag_icon_checked;
    int drag_icon_size;
    bool drag_hover;
    bool drag_animating;
    double drag_t;
    double drag_start_t;
    double drag_target;
    long long drag_anim_start;

    Wallpaper *owner;
    bool frame_pending;
} WpMonitor;

#define DRAG_ANIM_MS 220

typedef struct WpDropJob {
    pid_t pid;
    int fd;
    WpMonitor *target;
    char *buf;
    size_t len;
    size_t cap;
    bool active;
} WpDropJob;

struct Wallpaper {
    Wl *wl;
    WpMonitor mon[8];
    int nmon;
    bool active;
    WpDropJob drop;
};

static bool valid_ext(const char *n) {
    const char *dot = strrchr(n, '.');
    if (!dot) return false;
    return !strcasecmp(dot, ".png") || !strcasecmp(dot, ".jpg") ||
           !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".webp");
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void load_files(WpMonitor *m) {
    for (int i = 0; i < m->nfiles; i++) free(m->files[i]);
    free(m->files);
    m->files = NULL;
    m->nfiles = 0;
    if (!m->folder[0]) return;

    DIR *dir = opendir(m->folder);
    if (!dir) {
        log_warn("wallpaper: cannot open folder %s\n", m->folder);
        return;
    }
    struct dirent *de;
    char **list = calloc(MAX_FILES, sizeof(char *));
    if (!list) { closedir(dir); return; }
    int n = 0;
    while ((de = readdir(dir)) && n < MAX_FILES) {
        if (de->d_name[0] == '.') continue;
        if (!valid_ext(de->d_name)) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", m->folder, de->d_name);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        list[n++] = strdup(path);
    }
    closedir(dir);

    if (!strcmp(m->order, "shuffle")) {
        srand((unsigned)(render_now_ms() ^ (long long)(uintptr_t)m));
        for (int i = n - 1; i > 0; i--) {
            int j = rand() % (i + 1);
            char *t = list[i];
            list[i] = list[j];
            list[j] = t;
        }
    } else {
        qsort(list, (size_t)n, sizeof(char *), cmp_str);
    }
    m->files = list;
    m->nfiles = n;
    m->cur = 0;
    m->next = n > 1 ? 1 : 0;
}

static cairo_surface_t *load_scaled(const char *path, int w, int h,
                                    const char *mode) {
    int mode_id = RENDER_MODE_FILL;
    if (!strcmp(mode, "fit")) mode_id = RENDER_MODE_FIT;
    else if (!strcmp(mode, "stretch")) mode_id = RENDER_MODE_STRETCH;
    return render_image_load(path, w, h, mode_id);
}

/* Copy the currently displayed SHM frame into an image surface. Static
 * wallpapers drop their decoded copy after drawing, so a drag hover can
 * start from the pixels already on screen instead of decoding the file again. */
static cairo_surface_t *snapshot_surface(WpMonitor *m) {
    if (!m || !m->surface || m->width <= 0 || m->height <= 0) return NULL;
    cairo_surface_t *surf = cairo_image_surface_create(
            CAIRO_FORMAT_ARGB32, m->width, m->height);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cairo_surface_flush(surf);
    bool ok = wayland_surface_copy_current(
            m->surface, cairo_image_surface_get_data(surf),
            (size_t)cairo_image_surface_get_stride(surf),
            (uint32_t)m->width, (uint32_t)m->height);
    if (!ok) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cairo_surface_mark_dirty(surf);
    return surf;
}

/* Static wallpapers never run multi-frame transitions (single image, cycling
 * disabled, or instant-cut switches). Use single-buffered Wayland SHM and drop
 * the decoded Cairo copy right after committing to SHM. Animated slideshows
 * keep double-buffered SHM and cur_img resident for stutter-free transitions. */
static bool wp_is_static(const WpMonitor *m) {
    return m->nfiles <= 1 || m->interval_sec <= 0 || m->animation_ms <= 0 ||
           strcmp(m->effect, "none") == 0;
}

static void drop_images(WpMonitor *m) {
    if (m->cur_img) cairo_surface_destroy(m->cur_img);
    if (m->next_img) cairo_surface_destroy(m->next_img);
    m->cur_img = m->next_img = NULL;
}

static void load_current(WpMonitor *m) {
    drop_images(m);
    if (!m->nfiles || m->width <= 0) return;
    m->cur_img = load_scaled(m->files[m->cur], m->width, m->height, m->mode);
}

static void drop_blur(WpMonitor *m) {
    if (m->blur_img) {
        cairo_surface_destroy(m->blur_img);
        m->blur_img = NULL;
    }
}

static void drop_drag_icon(WpMonitor *m) {
    if (m->drag_icon_img && m->drag_icon_owned)
        cairo_surface_destroy(m->drag_icon_img);
    m->drag_icon_img = NULL;
    m->drag_icon_owned = false;
    m->drag_icon_checked = false;
    m->drag_icon_size = 0;
}

static void box_blur_argb32(uint32_t *px, int w, int h, int radius) {
    if (!px || w < 3 || h < 3 || radius < 1) return;
    int max_r = (w < h ? w : h) / 2 - 1;
    if (max_r < 1) return;
    if (radius > max_r) radius = max_r;

    uint32_t *tmp = malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!tmp) return;

    const uint32_t win = (uint32_t)(radius * 2 + 1);
    for (int pass = 0; pass < 3; pass++) {
        /* Horizontal pass: px -> tmp */
        for (int y = 0; y < h; y++) {
            const uint32_t *row = px + (size_t)y * (size_t)w;
            uint32_t *dst = tmp + (size_t)y * (size_t)w;
            uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
            for (int k = -radius; k <= radius; k++) {
                int idx = k < 0 ? 0 : (k >= w ? w - 1 : k);
                uint32_t c = row[idx];
                sa += (c >> 24) & 0xffu;
                sr += (c >> 16) & 0xffu;
                sg += (c >> 8) & 0xffu;
                sb += c & 0xffu;
            }
            for (int x = 0; x < w; x++) {
                dst[x] = ((sa / win) << 24) | ((sr / win) << 16) |
                         ((sg / win) << 8) | (sb / win);
                int add_x = x + radius + 1;
                if (add_x >= w) add_x = w - 1;
                int sub_x = x - radius;
                if (sub_x < 0) sub_x = 0;
                uint32_t ca = row[add_x];
                uint32_t cs = row[sub_x];
                sa += ((ca >> 24) & 0xffu) - ((cs >> 24) & 0xffu);
                sr += ((ca >> 16) & 0xffu) - ((cs >> 16) & 0xffu);
                sg += ((ca >> 8) & 0xffu) - ((cs >> 8) & 0xffu);
                sb += (ca & 0xffu) - (cs & 0xffu);
            }
        }
        /* Vertical pass: tmp -> px */
        for (int x = 0; x < w; x++) {
            uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
            for (int k = -radius; k <= radius; k++) {
                int idx = k < 0 ? 0 : (k >= h ? h - 1 : k);
                uint32_t c = tmp[(size_t)idx * (size_t)w + (size_t)x];
                sa += (c >> 24) & 0xffu;
                sr += (c >> 16) & 0xffu;
                sg += (c >> 8) & 0xffu;
                sb += c & 0xffu;
            }
            for (int y = 0; y < h; y++) {
                px[(size_t)y * (size_t)w + (size_t)x] =
                    ((sa / win) << 24) | ((sr / win) << 16) |
                    ((sg / win) << 8) | (sb / win);
                int add_y = y + radius + 1;
                if (add_y >= h) add_y = h - 1;
                int sub_y = y - radius;
                if (sub_y < 0) sub_y = 0;
                uint32_t ca = tmp[(size_t)add_y * (size_t)w + (size_t)x];
                uint32_t cs = tmp[(size_t)sub_y * (size_t)w + (size_t)x];
                sa += ((ca >> 24) & 0xffu) - ((cs >> 24) & 0xffu);
                sr += ((ca >> 16) & 0xffu) - ((cs >> 16) & 0xffu);
                sg += ((ca >> 8) & 0xffu) - ((cs >> 8) & 0xffu);
                sb += (ca & 0xffu) - (cs & 0xffu);
            }
        }
    }
    free(tmp);
}

static cairo_surface_t *build_blurred_surface(cairo_surface_t *src, int w, int h) {
    if (!src || w <= 0 || h <= 0) return NULL;
    int bw = w / 4;
    int bh = h / 4;
    if (bw < 16) bw = w < 16 ? w : 16;
    if (bh < 16) bh = h < 16 ? h : 16;

    cairo_surface_t *blur = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, bw, bh);
    if (cairo_surface_status(blur) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(blur);
        return NULL;
    }

    cairo_t *cr = cairo_create(blur);
    cairo_scale(cr, (double)bw / (double)w, (double)bh / (double)h);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_destroy(cr);

    cairo_surface_flush(blur);
    if (cairo_image_surface_get_stride(blur) == bw * 4) {
        uint32_t *px = (uint32_t *)cairo_image_surface_get_data(blur);
        box_blur_argb32(px, bw, bh, 6);
        cairo_surface_mark_dirty(blur);
    }
    return blur;
}

static cairo_surface_t *ensure_drag_icon(WpMonitor *m, int size) {
    if (!m || !m->drag_icon[0] || size <= 0) return NULL;
    if (m->drag_icon_img && m->drag_icon_size == size)
        return m->drag_icon_img;
    /* Negative cache: a missing/invalid icon must not re-run file decode and
     * theme lookup on every animation frame. */
    if (m->drag_icon_checked && m->drag_icon_size == size)
        return NULL;

    drop_drag_icon(m);

    cairo_surface_t *surf = NULL;
    bool owned = false;
    if (m->drag_icon[0] == '/') {
        surf = render_image_load(m->drag_icon, size, size, RENDER_MODE_FIT);
        owned = (surf != NULL);
    }
    if (!surf) {
        surf = icon_named(m->drag_icon, size);
        owned = false;
    }
    if (!surf) {
        surf = icon_lookup(m->drag_icon, size);
        owned = false;
    }
    m->drag_icon_img = surf;
    m->drag_icon_owned = owned;
    m->drag_icon_size = size;
    m->drag_icon_checked = true;
    return surf;
}

static void draw_default_drop_icon(cairo_t *cr, double cx, double cy,
                                   double sz, double alpha) {
    double s = sz * 0.42;
    cairo_save(cr);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.92 * alpha);
    cairo_set_line_width(cr, sz * 0.065);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    /* Downward arrow */
    cairo_move_to(cr, cx, cy - s * 0.75);
    cairo_line_to(cr, cx, cy + s * 0.25);
    cairo_stroke(cr);

    cairo_move_to(cr, cx - s * 0.36, cy - s * 0.08);
    cairo_line_to(cr, cx, cy + s * 0.28);
    cairo_line_to(cr, cx + s * 0.36, cy - s * 0.08);
    cairo_stroke(cr);

    /* Tray / frame base */
    cairo_move_to(cr, cx - s * 0.72, cy + s * 0.22);
    cairo_line_to(cr, cx - s * 0.72, cy + s * 0.68);
    cairo_line_to(cr, cx + s * 0.72, cy + s * 0.68);
    cairo_line_to(cr, cx + s * 0.72, cy + s * 0.22);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void wp_draw_drag_overlay(WpMonitor *m, cairo_t *cr) {
    double a = m->drag_t;
    if (a <= 0.001) return;
    if (a > 1.0) a = 1.0;

    int W = m->width, H = m->height;
    if (m->blur_img) {
        int bw = cairo_image_surface_get_width(m->blur_img);
        int bh = cairo_image_surface_get_height(m->blur_img);
        if (bw > 0 && bh > 0) {
            cairo_save(cr);
            cairo_scale(cr, (double)W / (double)bw, (double)H / (double)bh);
            cairo_set_source_surface(cr, m->blur_img, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint_with_alpha(cr, a);
            cairo_restore(cr);
        }
    }

    /* Subtle darkened scrim */
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.28 * a);
    cairo_paint(cr);

    /* Centered frosted badge + icon with gentle zoom-in */
    int min_dim = W < H ? W : H;
    int icon_sz = min_dim / 14;
    if (icon_sz < 48) icon_sz = 48;
    if (icon_sz > 96) icon_sz = 96;

    double scale = 0.90 + 0.10 * a;
    double badge = (double)icon_sz * 1.75;
    double radius = badge * 0.26;

    cairo_save(cr);
    cairo_translate(cr, (double)W * 0.5, (double)H * 0.5);
    cairo_scale(cr, scale, scale);

    draw_rounded_rect(cr, -badge * 0.5, -badge * 0.5, badge, badge, radius);
    cairo_set_source_rgba(cr, 0.10, 0.11, 0.14, 0.62 * a);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.28 * a);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    cairo_surface_t *icon = ensure_drag_icon(m, icon_sz);
    if (icon) {
        int iw = cairo_image_surface_get_width(icon);
        int ih = cairo_image_surface_get_height(icon);
        if (iw > 0 && ih > 0) {
            double sx = (double)icon_sz / (double)iw;
            double sy = (double)icon_sz / (double)ih;
            double is = sx < sy ? sx : sy;
            if (is > 1.0) is = 1.0;
            double dw = (double)iw * is;
            double dh = (double)ih * is;
            cairo_save(cr);
            cairo_translate(cr, -dw * 0.5, -dh * 0.5);
            cairo_scale(cr, is, is);
            cairo_set_source_surface(cr, icon, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint_with_alpha(cr, a);
            cairo_restore(cr);
        } else {
            draw_default_drop_icon(cr, 0.0, 0.0, (double)icon_sz, a);
        }
    } else {
        draw_default_drop_icon(cr, 0.0, 0.0, (double)icon_sz, a);
    }

    cairo_restore(cr);
}

static bool wp_draw(WpMonitor *m, double t) {
    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(m->surface,
            (uint32_t)m->width, (uint32_t)m->height, &pixels, &stride);
    if (!buf || !pixels) return false;
    cairo_surface_t *cs = cairo_image_surface_create_for_data(
            pixels, CAIRO_FORMAT_ARGB32, m->width, m->height, stride);
    cairo_t *cr = cairo_create(cs);

    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0.02, 0.02, 0.02, 1.0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    const char *eff = m->effect[0] ? m->effect : "fade";
    int W = m->width, H = m->height;
    cairo_surface_t *a = m->cur_img;
    cairo_surface_t *b = m->next_img;

    if (!a && !b) {
        /* nothing to draw: leave the dark background */
    } else if (!m->animating || !b || !t) {
        if (a) {
            cairo_set_source_surface(cr, a, 0, 0);
            cairo_paint(cr);
        } else if (b) {
            cairo_set_source_surface(cr, b, 0, 0);
            cairo_paint(cr);
        }
    } else if (!strcmp(eff, "none")) {
        if (b) {
            cairo_set_source_surface(cr, b, 0, 0);
            cairo_paint(cr);
        }
    } else if (!strcmp(eff, "slide-left") || !strcmp(eff, "slide")) {
        double off = W * t;
        if (a) {
            cairo_set_source_surface(cr, a, -off, 0);
            cairo_paint(cr);
        }
        if (b) {
            cairo_set_source_surface(cr, b, W - off, 0);
            cairo_paint(cr);
        }
    } else if (!strcmp(eff, "slide-up")) {
        double off = H * t;
        if (a) {
            cairo_set_source_surface(cr, a, 0, -off);
            cairo_paint(cr);
        }
        if (b) {
            cairo_set_source_surface(cr, b, 0, H - off);
            cairo_paint(cr);
        }
    } else if (!strcmp(eff, "wipe")) {
        if (a) {
            cairo_set_source_surface(cr, a, 0, 0);
            cairo_paint(cr);
        }
        if (b) {
            cairo_save(cr);
            cairo_rectangle(cr, 0, 0, W * t, H);
            cairo_clip(cr);
            cairo_set_source_surface(cr, b, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
    } else { /* fade */
        if (a) {
            cairo_set_source_surface(cr, a, 0, 0);
            cairo_paint(cr);
        }
        if (b) {
            cairo_set_source_surface(cr, b, 0, 0);
            cairo_paint_with_alpha(cr, t);
        }
    }

    if (m->drag_t > 0.001)
        wp_draw_drag_overlay(m, cr);

    cairo_destroy(cr);
    cairo_surface_destroy(cs);
    wayland_surface_commit(m->surface, buf);
    m->last_frame_ms = render_now_ms();
    return true;
}

static void wp_configure(WlSurface *s, int32_t w, int32_t h, void *ud) {
    (void)s;
    WpMonitor *m = ud;
    if (w <= 0 || h <= 0) return;
    bool size_changed = (w != m->width || h != m->height);
    m->width = w;
    m->height = h;
    m->configured = true;
    if (size_changed) {
        if (m->animating) {
            m->animating = false;
            if (m->frame_pending) {
                wayland_surface_cancel_frame(m->surface);
                m->frame_pending = false;
            }
        }
        drop_blur(m);
        bool keep_live = m->drag_hover || m->drag_animating || m->drag_t > 0.001;
        bool is_static = wp_is_static(m) && !keep_live;
        wayland_surface_set_single_buffer(m->surface, is_static);
        load_current(m);
        if (keep_live && m->cur_img)
            m->blur_img = build_blurred_surface(m->cur_img, m->width, m->height);
        wp_draw(m, 0);
        if (is_static)
            drop_images(m);
        if (!keep_live) {
            drop_blur(m);
            drop_drag_icon(m);
        }
        /* Start the cycle clock after the first image is on screen: the
         * animation path sets next_cycle once a fade finishes, but the very
         * first image is drawn directly, so without this the wallpaper would
         * never change when there is more than one image. */
        if (m->nfiles > 1 && m->interval_sec > 0)
            m->next_cycle = render_now_ms() +
                            (long long)m->interval_sec * 1000;
        m->last_frame_ms = render_now_ms();
    }
}

/* Draw the animation at the current time, staying on the compositor's frame
 * clock while the transition runs. */
static void wp_advance(WpMonitor *m) {
    long long now = render_now_ms();
    double t = 0.0;
    bool wp_done = false;
    if (m->animating) {
        if (m->animation_ms > 0)
            t = (double)(now - m->anim_start) / (double)m->animation_ms;
        else
            t = 1.0;
        if (t >= 1.0) {
            t = 1.0;
            wp_done = true;
        }
    }

    bool drag_done = false;
    if (m->drag_animating) {
        double u = (double)(now - m->drag_anim_start) / (double)DRAG_ANIM_MS;
        if (u >= 1.0) {
            u = 1.0;
            drag_done = true;
        } else if (u < 0.0) {
            u = 0.0;
        }
        double inv = 1.0 - u;
        double ease = 1.0 - inv * inv * inv;
        m->drag_t = m->drag_start_t + (m->drag_target - m->drag_start_t) * ease;
    }

    bool more = (m->animating && !wp_done) || (m->drag_animating && !drag_done);
    if (more && !m->frame_pending) {
        /* Ask for the next callback before the commit it belongs to: a
         * wl_surface.frame callback only fires for a frame presented after
         * the request, so requesting it after wp_draw's commit would stall. */
        wayland_surface_request_frame(m->surface);
        m->frame_pending = true;
    }
    wp_draw(m, t);

    if (wp_done) {
        m->animating = false;
        if (m->next_img) {
            if (m->cur_img) cairo_surface_destroy(m->cur_img);
            m->cur_img = m->next_img;
            m->next_img = NULL;
            m->cur = m->next; /* advance the sequence, not just the image */
        }
        drop_blur(m);
        if ((m->drag_hover || m->drag_t > 0.001) && m->cur_img)
            m->blur_img = build_blurred_surface(m->cur_img, m->width, m->height);
        m->next_cycle = (m->nfiles > 1 && m->interval_sec > 0)
                            ? now + (long long)m->interval_sec * 1000
                            : 0;
    }

    if (drag_done) {
        m->drag_animating = false;
        m->drag_t = m->drag_target;
        if (!m->drag_hover && m->drag_t <= 0.001) {
            m->drag_t = 0.0;
            /* Keep the quarter-resolution blur cached for the next hover; it
             * is dropped when the displayed image, size, or monitor changes. */
            if (!m->animating && wp_is_static(m)) {
                wayland_surface_set_single_buffer(m->surface, true);
                drop_images(m);
            }
        }
    }
}

static void wp_frame(WlSurface *s, void *ud) {
    (void)s;
    WpMonitor *m = ud;
    m->frame_pending = false;
    if (m->animating || m->drag_animating) wp_advance(m);
}

static void start_cycle(WpMonitor *m, long long now_ms) {
    if (m->nfiles <= 1 || m->interval_sec <= 0) return;
    drop_blur(m);
    if (m->next_img) {
        cairo_surface_destroy(m->next_img);
        m->next_img = NULL;
    }
    m->next = (m->cur + 1) % m->nfiles;
    m->next_img = load_scaled(m->files[m->next], m->width, m->height, m->mode);
    if (!m->next_img) {
        m->next_cycle = now_ms + (long long)m->interval_sec * 1000;
        return;
    }
    if (wp_is_static(m)) {
        if (m->cur_img) cairo_surface_destroy(m->cur_img);
        m->cur_img = m->next_img;
        m->next_img = NULL;
        m->cur = m->next;
        m->next_cycle = now_ms + (long long)m->interval_sec * 1000;
        wp_draw(m, 0);
        drop_images(m);
    } else {
        m->animating = true;
        m->anim_start = now_ms;
        m->frame_pending = false;
        wp_advance(m);
    }
}

static void wp_enter(WlSurface *s, void *ud) { (void)s; (void)ud; }
static void wp_leave(WlSurface *s, void *ud) { (void)s; (void)ud; }

/* ------------------------------------------------------------------ */
/* Drag and drop: copy PNG/JPEG, convert other pictures via ffmpeg     */
/* ------------------------------------------------------------------ */

static bool is_direct_copy_ext(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    return !strcasecmp(dot, ".png") || !strcasecmp(dot, ".jpg") ||
           !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".webp");
}

static bool is_convertible_image_ext(const char *path) {
    static const char *const exts[] = {
        ".webp", ".bmp", ".gif", ".tif", ".tiff", ".avif", ".heic", ".heif",
        ".jxl", ".jp2", ".j2k", ".ppm", ".pgm", ".pbm", ".pnm", ".tga",
        ".ico", ".qoi", ".exr", ".hdr", ".svg", ".xbm", ".xpm", ".pcx",
        ".dds", ".psd", ".dng", ".cr2", ".nef", ".arw",
    };
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (strcasecmp(dot, exts[i]) == 0) return true;
    }
    return false;
}

/* Identify PNG/JPEG/WebP containers from their leading bytes. Used by the
 * forked drop worker because GLib/GdkPixbuf must not be called after fork. */
static int image_magic_kind(const char *path) {
    unsigned char head[16];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, head, sizeof(head));
    close(fd);
    if (n >= 8 && head[0] == 0x89 && head[1] == 'P' && head[2] == 'N' &&
        head[3] == 'G' && head[4] == '\r' && head[5] == '\n' &&
        head[6] == 0x1a && head[7] == '\n')
        return 1;
    if (n >= 3 && head[0] == 0xff && head[1] == 0xd8 && head[2] == 0xff)
        return 2;
    if (n >= 12 && memcmp(head, "RIFF", 4) == 0 &&
        memcmp(head + 8, "WEBP", 4) == 0)
        return 3;
    return 0;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool uri_to_local_path(const char *uri, size_t len,
                              char *out, size_t outlen) {
    if (!uri || !out || outlen < 2) return false;
    while (len > 0 && (uri[len - 1] == '\r' || uri[len - 1] == '\n'))
        len--;
    if (len < 8 || strncasecmp(uri, "file://", 7) != 0)
        return false;

    const char *p = uri + 7;
    size_t rem = len - 7;
    if (rem >= 10 && strncasecmp(p, "localhost/", 10) == 0) {
        p += 9;
        rem -= 9;
    }
    if (rem == 0 || p[0] != '/')
        return false;

    size_t oi = 0;
    for (size_t i = 0; i < rem; i++) {
        char ch = p[i];
        if (ch == '%') {
            if (i + 2 >= rem) return false;
            int hi = hex_nibble(p[i + 1]);
            int lo = hex_nibble(p[i + 2]);
            if (hi < 0 || lo < 0) return false;
            int byte = (hi << 4) | lo;
            if (byte == 0) return false;
            ch = (char)byte;
            i += 2;
        }
        if (oi + 1 >= outlen) return false;
        out[oi++] = ch;
    }
    out[oi] = '\0';
    return oi > 0 && out[0] == '/';
}

static bool build_unique_dest(const char *folder, const char *stem,
                              const char *ext, char *dst, size_t dstlen) {
    int n = snprintf(dst, dstlen, "%s/%s%s", folder, stem, ext);
    if (n <= 0 || (size_t)n >= dstlen) return false;
    struct stat st;
    if (stat(dst, &st) != 0 && errno == ENOENT)
        return true;
    for (int i = 1; i < 1000; i++) {
        n = snprintf(dst, dstlen, "%s/%s_%d%s", folder, stem, i, ext);
        if (n <= 0 || (size_t)n >= dstlen) return false;
        if (stat(dst, &st) != 0 && errno == ENOENT)
            return true;
    }
    return false;
}

static bool copy_file_atomic(const char *src_path, const char *folder,
                             const char *dst_path) {
    static unsigned seq = 0;
    int in_fd = open(src_path, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) {
        log_warn("wallpaper: cannot open dropped file %s: %s\n",
                 src_path, strerror(errno));
        return false;
    }

    char tmp_path[512];
    int tn = snprintf(tmp_path, sizeof(tmp_path),
                      "%s/.mbar-wp-drop-%ld-%u.tmp",
                      folder, (long)getpid(), ++seq);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
        close(in_fd);
        return false;
    }

    int out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (out_fd < 0) {
        log_warn("wallpaper: cannot create temp file %s: %s\n",
                 tmp_path, strerror(errno));
        close(in_fd);
        return false;
    }

    unsigned char buf[16384];
    bool ok = true;
    for (;;) {
        ssize_t r = read(in_fd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (r == 0) break;
        size_t off = 0;
        while (off < (size_t)r) {
            ssize_t w = write(out_fd, buf + off, (size_t)r - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            off += (size_t)w;
        }
        if (!ok) break;
    }

    if (close(out_fd) != 0) ok = false;
    close(in_fd);

    if (!ok || rename(tmp_path, dst_path) != 0) {
        log_warn("wallpaper: failed to copy %s to %s: %s\n",
                 src_path, dst_path, strerror(errno));
        unlink(tmp_path);
        return false;
    }
    return true;
}

static bool convert_image_ffmpeg(const char *src_path, const char *folder,
                                 const char *dst_path) {
    static unsigned seq = 0;
    char tmp_path[512];
    int tn = snprintf(tmp_path, sizeof(tmp_path),
                      "%s/.mbar-wp-drop-%ld-%u.png",
                      folder, (long)getpid(), ++seq);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return false;

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    if (posix_spawn_file_actions_init(&fa) != 0) return false;
    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        return false;
    }

    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    sigset_t empty, dfl;
    sigemptyset(&empty);
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGPIPE);
    sigaddset(&dfl, SIGCHLD);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setsigmask(&attr, &empty);
    posix_spawnattr_setsigdefault(&attr, &dfl);

    char *argv[] = {
        "ffmpeg",
        "-nostdin",
        "-v", "error",
        "-y",
        "-i", (char *)src_path,
        "-frames:v", "1",
        "-f", "image2",
        "-c:v", "png",
        tmp_path,
        NULL,
    };

    pid_t pid = -1;
    int rc = posix_spawnp(&pid, "ffmpeg", &fa, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        log_warn("wallpaper: ffmpeg unavailable to convert %s: %s\n",
                 src_path, strerror(rc));
        unlink(tmp_path);
        return false;
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            unlink(tmp_path);
            return false;
        }
    }

    struct stat st;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
        stat(tmp_path, &st) != 0 || st.st_size <= 0) {
        log_warn("wallpaper: ffmpeg failed to convert %s\n", src_path);
        unlink(tmp_path);
        return false;
    }

    if (rename(tmp_path, dst_path) != 0) {
        log_warn("wallpaper: cannot move converted file to %s: %s\n",
                 dst_path, strerror(errno));
        unlink(tmp_path);
        return false;
    }
    return true;
}

static bool import_dropped_file(const char *src_path, const char *folder,
                                char *dst_out, size_t dst_outlen) {
    if (!src_path || !src_path[0] || !folder || !folder[0]) return false;

    struct stat src_st;
    if (stat(src_path, &src_st) != 0 || !S_ISREG(src_st.st_mode))
        return false;

    bool direct = is_direct_copy_ext(src_path);
    bool convert = !direct && is_convertible_image_ext(src_path);
    if (!direct && !convert)
        return false; /* ignore non-picture files */

    struct stat dir_st;
    if (stat(folder, &dir_st) != 0) {
        if (mkdir(folder, 0755) != 0 && errno != EEXIST) {
            log_warn("wallpaper: cannot create folder %s: %s\n",
                     folder, strerror(errno));
            return false;
        }
    } else if (!S_ISDIR(dir_st.st_mode)) {
        log_warn("wallpaper: %s is not a directory\n", folder);
        return false;
    }

    const char *base = strrchr(src_path, '/');
    base = base ? base + 1 : src_path;
    if (!base[0] || strcmp(base, ".") == 0 || strcmp(base, "..") == 0)
        return false;

    const char *dot = strrchr(base, '.');
    if (!dot || dot == base) return false;

    char stem[256];
    size_t stem_len = (size_t)(dot - base);
    if (stem_len >= sizeof(stem)) stem_len = sizeof(stem) - 1;
    memcpy(stem, base, stem_len);
    stem[stem_len] = '\0';

    if (direct) {
        /* The drop worker is a forked child of the multithreaded UI process:
         * GLib/GdkPixbuf/Glycin locks can be held by threads that do not
         * survive fork(), so calling render_image_load() here deadlocks.
         * Validate the container by magic bytes instead (no GLib), and let
         * the parent decode/display the file after the worker reports it. */
        int magic = image_magic_kind(src_path);
        if (magic <= 0) {
            /* A WebP drop can still be converted when the pixbuf WebP loader
             * is not installed; fall back to ffmpeg instead of ignoring it. */
            if (is_convertible_image_ext(src_path)) {
                direct = false;
            } else {
                log_warn("wallpaper: ignoring unreadable image %s\n", src_path);
                return false;
            }
        }
    }

    if (direct) {
        /* If the dropped PNG/JPEG is already inside the wallpaper folder,
         * reuse it in place without copying over itself. */
        int n = snprintf(dst_out, dst_outlen, "%s/%s", folder, base);
        if (n > 0 && (size_t)n < dst_outlen) {
            struct stat dst_st;
            if (stat(dst_out, &dst_st) == 0 &&
                dst_st.st_dev == src_st.st_dev &&
                dst_st.st_ino == src_st.st_ino) {
                return true;
            }
        }
        if (!build_unique_dest(folder, stem, dot, dst_out, dst_outlen))
            return false;
        return copy_file_atomic(src_path, folder, dst_out);
    }

    if (!build_unique_dest(folder, stem, ".png", dst_out, dst_outlen))
        return false;
    return convert_image_ffmpeg(src_path, folder, dst_out);
}

static bool write_all_fd(int fd, const void *data, size_t len) {
    const char *p = data;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return true;
}

/* Forked child: parse the URI list, copy/convert each picture and stream the
 * NUL-delimited destination paths back to the parent. Running here keeps
 * blocking file I/O and ffmpeg waits completely off the Wayland/UI loop. */
static void wp_drop_worker_child(const char *uri_list, const char *folder,
                                 int out_fd) {
    /* The app blocks SIGINT/SIGTERM/SIGHUP/SIGUSR1 and ignores SIGCHLD; reset
     * them so ffmpeg can be reaped normally with waitpid(). */
    sigset_t empty;
    sigemptyset(&empty);
    sigprocmask(SIG_SETMASK, &empty, NULL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    signal(SIGHUP, SIG_DFL);
    signal(SIGUSR1, SIG_DFL);
    (void)setpgid(0, 0); /* own process group, so cancel also stops ffmpeg */

    const char *p = uri_list;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && p[0] != '#') {
            char src_path[512];
            if (uri_to_local_path(p, len, src_path, sizeof(src_path))) {
                char dst_path[512];
                if (import_dropped_file(src_path, folder, dst_path,
                                        sizeof(dst_path))) {
                    if (!write_all_fd(out_fd, dst_path, strlen(dst_path) + 1)) {
                        break;
                    }
                } else {
                }
            } else {
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    close(out_fd);
}

static int wp_register_file(WpMonitor *m, const char *path) {
    for (int i = 0; i < m->nfiles; i++) {
        if (strcmp(m->files[i], path) == 0)
            return i;
    }
    if (!m->files) {
        m->files = calloc(MAX_FILES, sizeof(char *));
        if (!m->files) return -1;
    }
    char *dup = strdup(path);
    if (!dup) return -1;
    if (m->nfiles < MAX_FILES) {
        int idx = m->nfiles++;
        m->files[idx] = dup;
        return idx;
    }
    /* List is at MAX_FILES cap: reuse a non-current slot so the dropped file
     * can still be displayed immediately. */
    int slot = (m->cur == MAX_FILES - 1) ? 0 : MAX_FILES - 1;
    free(m->files[slot]);
    m->files[slot] = dup;
    return slot;
}

static void wp_switch_to_file(WpMonitor *m, const char *path) {
    if (!m || !path || !path[0]) return;
    const char *prev_path = (m->files && m->cur >= 0 && m->cur < m->nfiles)
                                ? m->files[m->cur] : NULL;
    int idx = wp_register_file(m, path);
    if (idx < 0) return;

    if (!m->configured || m->width <= 0 || m->height <= 0) {
        m->cur = idx;
        m->next = m->nfiles > 1 ? (m->cur + 1) % m->nfiles : 0;
        return;
    }

    cairo_surface_t *img = load_scaled(m->files[idx], m->width, m->height, m->mode);
    if (!img) return;

    if (m->animating) {
        m->animating = false;
        if (m->frame_pending) {
            wayland_surface_cancel_frame(m->surface);
            m->frame_pending = false;
        }
    }
    if (m->next_img) {
        cairo_surface_destroy(m->next_img);
        m->next_img = NULL;
    }

    /* Clear any lingering drag hover overlay cleanly before presenting the new wallpaper. */
    m->drag_hover = false;
    m->drag_animating = false;
    m->drag_t = 0.0;
    m->drag_target = 0.0;
    drop_blur(m);

    bool is_static = wp_is_static(m);
    wayland_surface_set_single_buffer(m->surface, is_static);
    long long now_ms = render_now_ms();

    if (is_static) {
        if (m->cur_img) cairo_surface_destroy(m->cur_img);
        m->cur_img = img;
        m->cur = idx;
        m->next = m->nfiles > 1 ? (m->cur + 1) % m->nfiles : 0;
        m->next_cycle = (m->nfiles > 1 && m->interval_sec > 0)
                            ? now_ms + (long long)m->interval_sec * 1000
                            : 0;
        wp_draw(m, 0);
        drop_images(m);
    } else {
        if (!m->cur_img && prev_path)
            m->cur_img = load_scaled(prev_path, m->width, m->height, m->mode);
        m->next = idx;
        m->next_img = img;
        m->animating = true;
        m->anim_start = now_ms;
        m->frame_pending = false;
        wp_advance(m);
    }
}

/* ---- Non-blocking drag-and-drop import job ------------------------- */

static bool wp_job_append(WpDropJob *j, const char *data, size_t n) {
    if (j->len + n + 1 > 262144) return false;
    if (j->len + n + 1 > j->cap) {
        size_t cap = j->cap ? j->cap : 1024;
        while (cap < j->len + n + 1) cap *= 2;
        char *nb = realloc(j->buf, cap);
        if (!nb) return false;
        j->buf = nb;
        j->cap = cap;
    }
    memcpy(j->buf + j->len, data, n);
    j->len += n;
    j->buf[j->len] = '\0';
    return true;
}

static void wp_job_cancel(Wallpaper *wp) {
    WpDropJob *j = &wp->drop;
    if (j->pid > 0) {
        kill(-j->pid, SIGTERM);
        kill(j->pid, SIGTERM);
    }
    if (j->fd >= 0) {
        close(j->fd);
        j->fd = -1;
    }
    free(j->buf);
    j->buf = NULL;
    j->len = j->cap = 0;
    j->pid = 0;
    j->target = NULL;
    j->active = false;
}

static void wp_job_finish(Wallpaper *wp) {
    WpDropJob *j = &wp->drop;
    WpMonitor *m = j->target;
    if (j->fd >= 0) {
        close(j->fd);
        j->fd = -1;
    }
    char last[512] = "";
    if (m && j->buf) {
        size_t i = 0;
        while (i < j->len) {
            size_t rem = j->len - i;
            size_t plen = 0;
            while (plen < rem && j->buf[i + plen]) plen++;
            if (plen == 0) {
                i++;
                continue;
            }
            if (plen == rem) break; /* incomplete trailing record */
            const char *path = j->buf + i;
            wp_register_file(m, path);
            snprintf(last, sizeof(last), "%.*s", (int)plen, path);
            i += plen + 1;
        }
    }
    free(j->buf);
    j->buf = NULL;
    j->len = j->cap = 0;
    j->pid = 0;
    j->target = NULL;
    j->active = false;
    if (m && last[0])
        wp_switch_to_file(m, last);
}

static void wp_job_start(Wallpaper *wp, WpMonitor *m, const char *uri_list) {
    wp_job_cancel(wp);
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) {
        log_warn("wallpaper: drop pipe failed: %s\n", strerror(errno));
        return;
    }
    char *copy = strdup(uri_list);
    if (!copy) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        log_warn("wallpaper: drop fork failed: %s\n", strerror(errno));
        close(pfd[0]);
        close(pfd[1]);
        free(copy);
        return;
    }
    if (pid == 0) {
        close(pfd[0]);
        wp_drop_worker_child(copy, m->folder, pfd[1]);
        _exit(0);
    }
    close(pfd[1]);
    free(copy);
    (void)setpgid(pid, pid); /* ignore EACCES race with the child's setpgid */
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    wp->drop.pid = pid;
    wp->drop.fd = pfd[0];
    wp->drop.target = m;
    wp->drop.buf = NULL;
    wp->drop.len = 0;
    wp->drop.cap = 0;
    wp->drop.active = true;
}

static void wp_drag_enter(WlSurface *s, void *ud) {
    (void)s;
    WpMonitor *m = ud;
    if (!m || !m->configured || m->width <= 0 || m->height <= 0) return;
    m->drag_hover = true;
    if (!m->cur_img && m->nfiles > 0 && m->cur >= 0 && m->cur < m->nfiles) {
        /* Snapshot the displayed frame before single-buffer is turned off
         * (which retires the old pool), then fall back to a disk decode. */
        m->cur_img = snapshot_surface(m);
        if (!m->cur_img)
            m->cur_img = load_scaled(m->files[m->cur], m->width, m->height,
                                     m->mode);
    }
    wayland_surface_set_single_buffer(m->surface, false);
    if (!m->blur_img && m->cur_img)
        m->blur_img = build_blurred_surface(m->cur_img, m->width, m->height);
    m->drag_start_t = m->drag_t;
    m->drag_target = 1.0;
    m->drag_anim_start = render_now_ms();
    m->drag_animating = true;
    wp_advance(m);
}

static void wp_drag_leave(WlSurface *s, void *ud) {
    (void)s;
    WpMonitor *m = ud;
    if (!m || !m->configured || m->width <= 0 || m->height <= 0) return;
    m->drag_hover = false;
    if (m->drag_t <= 0.001 && !m->drag_animating)
        return;
    m->drag_start_t = m->drag_t;
    m->drag_target = 0.0;
    m->drag_anim_start = render_now_ms();
    m->drag_animating = true;
    wp_advance(m);
}

static void wp_drop_uris(WlSurface *s, const char *uri_list, void *ud) {
    (void)s;
    WpMonitor *m = ud;
    if (!m || !uri_list || !m->folder[0] || !m->owner) return;
    wp_job_start(m->owner, m, uri_list);
}

static void expand_home(const char *in, char *out, size_t outlen) {
    const char *home = getenv("HOME");
    const char *rest = NULL;
    if (home && home[0]) {
        if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) rest = in + 1;
        else if (strncmp(in, "$HOME", 5) == 0 && (in[5] == '/' || in[5] == '\0')) rest = in + 5;
    }
    if (rest) {
        size_t hl = strlen(home);
        if (hl >= outlen) hl = outlen - 1;
        memcpy(out, home, hl);
        size_t rl = strlen(rest);
        if (hl + rl >= outlen) rl = outlen - hl - 1;
        memcpy(out + hl, rest, rl);
        out[hl + rl] = '\0';
        return;
    }
    size_t n = strlen(in);
    if (n >= outlen) n = outlen - 1;
    memcpy(out, in, n);
    out[n] = '\0';
}

static void resolve_monitor_cfg(const Config *cfg, const char *name,
                                WallpaperMonitorCfg *out) {
    *out = (WallpaperMonitorCfg){0};
    snprintf(out->name, sizeof(out->name), "%s", name);
    snprintf(out->folder, sizeof(out->folder), "%s", cfg->wallpaper.folder);
    out->interval_sec = cfg->wallpaper.interval_sec;
    snprintf(out->effect, sizeof(out->effect), "%s", cfg->wallpaper.effect);
    out->animation_ms = cfg->wallpaper.animation_ms;
    snprintf(out->order, sizeof(out->order), "%s", cfg->wallpaper.order);
    snprintf(out->mode, sizeof(out->mode), "%s", cfg->wallpaper.mode);
    snprintf(out->drag_n_drop_icon, sizeof(out->drag_n_drop_icon), "%s",
             cfg->wallpaper.drag_n_drop_icon);
    out->enabled = cfg->wallpaper.enabled;

    for (int i = 0; i < cfg->nwallpaper_monitors; i++) {
        const WallpaperMonitorCfg *mc = &cfg->wallpaper_monitors[i];
        if (strcmp(mc->name, name) != 0) continue;
        if (mc->enabled_set) out->enabled = mc->enabled;
        if (mc->folder_set)
            snprintf(out->folder, sizeof(out->folder), "%s", mc->folder);
        if (mc->effect_set)
            snprintf(out->effect, sizeof(out->effect), "%s", mc->effect);
        if (mc->animation_ms_set) out->animation_ms = mc->animation_ms;
        if (mc->order_set)
            snprintf(out->order, sizeof(out->order), "%s", mc->order);
        if (mc->mode_set)
            snprintf(out->mode, sizeof(out->mode), "%s", mc->mode);
        if (mc->interval_sec_set) out->interval_sec = mc->interval_sec;
        if (mc->drag_n_drop_icon_set)
            snprintf(out->drag_n_drop_icon, sizeof(out->drag_n_drop_icon), "%s",
                     mc->drag_n_drop_icon);
        break;
    }
    char expanded[256];
    expand_home(out->folder, expanded, sizeof(expanded));
    snprintf(out->folder, sizeof(out->folder), "%s", expanded);
    if (out->drag_n_drop_icon[0]) {
        char icon_exp[MAX_STRING];
        expand_home(out->drag_n_drop_icon, icon_exp, sizeof(icon_exp));
        snprintf(out->drag_n_drop_icon, sizeof(out->drag_n_drop_icon), "%s",
                 icon_exp);
    }
}

Wallpaper *wallpaper_init(const Config *cfg, Wl *wl, char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    if (!cfg->wallpaper.enabled) {
        if (err && errlen) snprintf(err, errlen, "wallpaper disabled");
        return NULL;
    }
    Wallpaper *wp = calloc(1, sizeof(*wp));
    if (!wp) return NULL;
    wp->drop.fd = -1;
    wp->wl = wl;

    int nout = wayland_output_count(wl);
    if (nout > 8) nout = 8;
    for (int i = 0; i < nout; i++) {
        const WlOutputInfo *oi = wayland_output(wl, i);
        WallpaperMonitorCfg mc;
        resolve_monitor_cfg(cfg, oi->name, &mc);
        if (!mc.enabled) continue;
        WpMonitor *m = &wp->mon[wp->nmon];
        m->owner = wp;
        snprintf(m->name, sizeof(m->name), "%s", oi->name);
        snprintf(m->folder, sizeof(m->folder), "%s", mc.folder);
        m->interval_sec = mc.interval_sec;
        snprintf(m->effect, sizeof(m->effect), "%s", mc.effect);
        m->animation_ms = mc.animation_ms;
        snprintf(m->order, sizeof(m->order), "%s", mc.order);
        snprintf(m->mode, sizeof(m->mode), "%s", mc.mode);
        snprintf(m->drag_icon, sizeof(m->drag_icon), "%s", mc.drag_n_drop_icon);
        m->enabled = true;

        load_files(m);

        WlSurfaceCfg sc = {
            .ns = "mbar-wallpaper",
            .output = m->name,
            .layer = 0,
            .anchor_top = true,
            .full_width = true,
            .width = 0,
            .height = 0,
            /* -1: ignore other surfaces' exclusive zones (e.g. the bar's
             * reserved strip) so the wallpaper never shifts/resizes when a
             * bar hides or shows itself. */
            .exclusive = -1,
            .margin_x = 0,
            .margin_y = 0,
            .keyboard = false,
            .single_buffer = wp_is_static(m),
        };
        WlCallbacks cb = {
            .configure = wp_configure,
            .enter = wp_enter,
            .leave = wp_leave,
            .frame = wp_frame,
            .drag_enter = wp_drag_enter,
            .drag_leave = wp_drag_leave,
            .drop_uris = wp_drop_uris,
            .ud = m,
        };
        m->surface = wayland_surface_create(wl, &sc, &cb);
        if (m->surface) {
            wp->nmon++;
        } else {
            log_warn("wallpaper: cannot create surface for %s\n", m->name);
            for (int f = 0; f < m->nfiles; f++) free(m->files[f]);
            free(m->files);
            memset(m, 0, sizeof(*m));
        }
    }
    wp->active = wp->nmon > 0;
    if (!wp->active) {
        if (err && errlen) snprintf(err, errlen, "no wallpaper monitors");
        free(wp);
        return NULL;
    }
    return wp;
}

void wallpaper_destroy(Wallpaper *wp) {
    if (!wp) return;
    wp_job_cancel(wp);
    for (int i = 0; i < wp->nmon; i++) {
        WpMonitor *m = &wp->mon[i];
        drop_blur(m);
        drop_drag_icon(m);
        drop_images(m);
        for (int f = 0; f < m->nfiles; f++) free(m->files[f]);
        free(m->files);
        if (m->surface) wayland_surface_destroy(m->surface);
    }
    free(wp);
}

void wallpaper_tick(Wallpaper *wp, long long now_ms) {
    if (!wp) return;
    for (int i = 0; i < wp->nmon; i++) {
        WpMonitor *m = &wp->mon[i];
        if (!m->configured) continue;
        if (m->animating || m->drag_animating) {
            /* Frames normally drive the animation; if a frame callback was
             * lost (for example both shm buffers were still busy when the
             * next frame was drawn), recover instead of freezing mid-fade. */
            if (now_ms - m->last_frame_ms > 120) {
                if (m->frame_pending) {
                    wayland_surface_cancel_frame(m->surface);
                    m->frame_pending = false;
                }
                wp_advance(m);
            }
            continue;
        }
        if (m->nfiles <= 1) continue;
        if (m->next_cycle && now_ms >= m->next_cycle)
            start_cycle(m, now_ms);
    }
}

long long wallpaper_next_deadline(Wallpaper *wp, long long now_ms) {
    (void)now_ms;
    long long best = 0;
    if (!wp) return 0;
    for (int i = 0; i < wp->nmon; i++) {
        WpMonitor *m = &wp->mon[i];
        if (m->animating || m->drag_animating)
            return now_ms + 200; /* frames drive; wake up as a safety net */
        if (m->next_cycle && (!best || m->next_cycle < best))
            best = m->next_cycle;
    }
    return best;
}

int wallpaper_poll_fds(Wallpaper *wp, struct pollfd *fds, int start, int max) {
    if (!wp || !fds || max <= 0) return 0;
    WpDropJob *j = &wp->drop;
    if (!j->active || j->fd < 0) return 0;
    fds[start].fd = j->fd;
    fds[start].events = POLLIN;
    fds[start].revents = 0;
    return 1;
}

bool wallpaper_handle_fd(Wallpaper *wp, int fd, short revents) {
    (void)revents;
    if (!wp || !wp->drop.active || fd < 0 || fd != wp->drop.fd) return false;
    char tmp[4096];
    bool eof = false;
    for (;;) {
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n > 0) {
            if (!wp_job_append(&wp->drop, tmp, (size_t)n)) {
                eof = true;
                break;
            }
        } else if (n == 0) {
            eof = true;
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else {
            eof = true;
            break;
        }
    }
    if (eof) wp_job_finish(wp);
    return true;
}

bool wallpaper_active(Wallpaper *wp) { return wp && wp->active; }
