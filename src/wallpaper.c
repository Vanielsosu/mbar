/* wallpaper.c — folder wallpapers with per-monitor config and frame-synced
 * fade / slide / wipe transitions. */

#include "log.h"
#include "wallpaper.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cairo/cairo.h>
#include <sys/stat.h>

#include "render.h"

#define MAX_FILES 512

typedef struct {
    char name[64];
    char folder[256];
    int interval_sec;
    char effect[32];
    int animation_ms;
    char order[16];
    char mode[16];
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

    Wallpaper *owner;
    bool frame_pending;
} WpMonitor;

struct Wallpaper {
    Wl *wl;
    WpMonitor mon[8];
    int nmon;
    bool active;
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
        bool is_static = wp_is_static(m);
        wayland_surface_set_single_buffer(m->surface, is_static);
        load_current(m);
        wp_draw(m, 0);
        if (is_static)
            drop_images(m);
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
    double t = (double)(now - m->anim_start) / (double)m->animation_ms;
    if (t > 1.0) t = 1.0;
    if (t < 1.0 && !m->frame_pending) {
        /* Ask for the next callback before the commit it belongs to: a
         * wl_surface.frame callback only fires for a frame presented after
         * the request, so requesting it after wp_draw's commit would stall. */
        wayland_surface_request_frame(m->surface);
        m->frame_pending = true;
    }
    wp_draw(m, t);
    if (t >= 1.0) {
        m->animating = false;
        if (m->next_img) {
            if (m->cur_img) cairo_surface_destroy(m->cur_img);
            m->cur_img = m->next_img;
            m->next_img = NULL;
            m->cur = m->next; /* advance the sequence, not just the image */
        }
        m->next_cycle = now + (long long)m->interval_sec * 1000;
    }
}

static void wp_frame(WlSurface *s, void *ud) {
    (void)s;
    WpMonitor *m = ud;
    m->frame_pending = false;
    if (m->animating) wp_advance(m);
}

static void start_cycle(WpMonitor *m, long long now_ms) {
    if (m->nfiles <= 1 || m->interval_sec <= 0) return;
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
        break;
    }
    char expanded[256];
    expand_home(out->folder, expanded, sizeof(expanded));
    snprintf(out->folder, sizeof(out->folder), "%s", expanded);
}

Wallpaper *wallpaper_init(const Config *cfg, Wl *wl, char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    if (!cfg->wallpaper.enabled) {
        if (err && errlen) snprintf(err, errlen, "wallpaper disabled");
        return NULL;
    }
    Wallpaper *wp = calloc(1, sizeof(*wp));
    if (!wp) return NULL;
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
    for (int i = 0; i < wp->nmon; i++) {
        WpMonitor *m = &wp->mon[i];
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
        if (!m->configured || m->nfiles <= 1) continue;
        if (m->animating) {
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
        if (m->animating)
            return now_ms + 200; /* frames drive; wake up as a safety net */
        if (m->next_cycle && (!best || m->next_cycle < best))
            best = m->next_cycle;
    }
    return best;
}

bool wallpaper_active(Wallpaper *wp) { return wp && wp->active; }
