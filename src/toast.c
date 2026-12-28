/* toast.c — transient notification popups drawn on a layer-overlay surface. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/input.h>
#include <math.h>
#include <wayland-client-protocol.h>

#include "notify.h"
#include "render.h"
#include "toast.h"

#define MAX_TOASTS 8
#define TOAST_W 360
#define TOAST_H 88
#define TOAST_GAP 8
#define TOAST_MARGIN 8
#define TOAST_RADIUS 8

typedef struct {
    WlSurface *surface;
    int id;
    int height;
    int order;
    bool configured;
    bool drawn;
    char app[64];
    char summary[256];
    char body[1024];
    int urgency;
    cairo_surface_t *icon; /* refcounted notification icon surface, or NULL */
    bool icon_round;       /* raw image-data icon: draw clipped to a circle */
    bool fading_in;
    bool fading_out;
    long long anim_start;
    double anim_alpha;
} TSlot;

struct Toast {
    char font[96];      /* copy of cfg->font: no pointer into the config arena */
    PangoFontDescription *font_desc; /* cached parsed font description */
    PangoLayout *layout;             /* cached PangoLayout reused across renders */
    ToastCfg tcfg;      /* copy of cfg->toast */
    int opacity;        /* resolved whole-toast opacity 0..100 */
    int bg_opacity;     /* resolved toast bg opacity 0..100 or OPACITY_UNSET */
    bool animations;
    int animation_ms;
    Wl *wl;
    char output[64]; /* monitor the toasts appear on; "" = compositor default */
    TSlot slots[MAX_TOASTS];
};

static void toast_update_font(Toast *t) {
    if (t->font_desc) pango_font_description_free(t->font_desc);
    t->font_desc = pango_font_description_from_string(
        t->font[0] ? t->font : "sans 10");
    if (t->layout && t->font_desc)
        pango_layout_set_font_description(t->layout, t->font_desc);
}

/* --- drawing ------------------------------------------------------------ */

static void slot_render(Toast *t, TSlot *slot) {
    if (!slot->surface || !slot->configured) return;
    int w = wayland_surface_width(slot->surface);
    int h = wayland_surface_height(slot->surface);
    if (w <= 0 || h <= 0) return;
    void *data = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf =
        wayland_surface_acquire(slot->surface, (uint32_t)w, (uint32_t)h, &data,
                                &stride);
    if (!buf || !data) return; /* both buffers busy: retry on a later pass */
    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        data, CAIRO_FORMAT_ARGB32, w, h, stride);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return;
    }
    cairo_t *cr = cairo_create(surf);

    /* Background + accent stripe. */
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    double eff_alpha = opacity_to_alpha(t->opacity) * slot->anim_alpha;
    if (eff_alpha <= 0.001) {
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        wayland_surface_commit(slot->surface, buf);
        slot->drawn = true;
        return;
    }

    if (!t->layout) {
        t->layout = pango_cairo_create_layout(cr);
        if (t->layout && t->font_desc)
            pango_layout_set_font_description(t->layout, t->font_desc);
    } else {
        pango_cairo_update_layout(cr, t->layout);
    }
    PangoLayout *layout = t->layout;
    bool use_group = eff_alpha < 0.999;
    if (use_group) cairo_push_group(cr);

    double bgr = 0.11, bgg = 0.09, bgb = 0.07, bga = 0.96;
    parse_color_bg("#1d1a16f5", t->bg_opacity, &bgr, &bgg, &bgb, &bga);
    if (bga > 0.0) {
        draw_rounded_rect(cr, 0.5, 0.5, w - 1.0, h - 1.0, TOAST_RADIUS);
        cairo_set_source_rgba(cr, bgr, bgg, bgb, bga);
        cairo_fill(cr);
    }
    if (t->bg_opacity != 0) {
        double ba = t->bg_opacity >= 0 ? 0.9 * opacity_to_alpha(t->bg_opacity) : 0.9;
        draw_rounded_rect(cr, 0.5, 0.5, w - 1.0, h - 1.0, TOAST_RADIUS);
        cairo_set_line_width(cr, 1.0);
        cairo_set_source_rgba(cr, 0.25, 0.25, 0.25, ba);
        cairo_stroke(cr);
    }

    const char *accent = "#83e0f2";
    if (slot->urgency >= 2) accent = "#e06c75";
    else if (slot->urgency <= 0) accent = "#6b6b6b";
    double ar = 0.5, ag = 0.5, ab = 0.5, aa = 1.0;
    parse_color(accent, &ar, &ag, &ab, &aa);
    cairo_save(cr);
    draw_rounded_rect(cr, 1.0, 1.0, 4.0, h - 2.0, 2.0);
    cairo_set_source_rgba(cr, ar, ag, ab, aa);
    cairo_fill(cr);
    cairo_restore(cr);

    int x = 14;
    if (slot->icon) {
        int ix = 12;
        int iy = (h - 32) / 2;
        if (slot->icon_round) {
            cairo_save(cr);
            cairo_arc(cr, ix + 16, iy + 16, 16, 0, 2 * M_PI);
            cairo_clip(cr);
            render_icon_fit(cr, slot->icon, ix, iy, 32, 32);
            cairo_restore(cr);
        } else {
            render_icon_fit(cr, slot->icon, ix, iy, 32, 32);
        }
        x = 54;
    }
    int tw = w - x - 12;
    draw_text(cr, layout, slot->app[0] ? slot->app : "notification", x, 8, tw,
              18, "#8a8a8a", false);
    draw_text(cr, layout, slot->summary, x, 25, tw, 22, "#f0f0f0", false);
    if (slot->body[0]) {
        if (layout) pango_layout_set_width(layout, -1);
        draw_text(cr, layout, slot->body, x, 51, tw, 28, "#b8b8b8", false);
    }

    if (use_group) {
        cairo_pop_group_to_source(cr);
        cairo_paint_with_alpha(cr, eff_alpha);
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    wayland_surface_commit(slot->surface, buf);
    slot->drawn = true;
}

/* --- Wayland callbacks -------------------------------------------------- */

static void toast_configure(WlSurface *s, int32_t w, int32_t h, void *ud) {
    TSlot *slot = ud;
    (void)s;
    slot->configured = true;
    if (h > 0) slot->height = h;
    slot->drawn = false;
    (void)w;
}

static void toast_button(WlSurface *s, uint32_t button, uint32_t state,
                         int32_t x, int32_t y, void *ud) {
    TSlot *slot = ud;
    (void)s;
    (void)x;
    (void)y;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    Notify *n = notify_global();
    if (!n) return;
    if (button == BTN_LEFT)
        notify_dismiss(n, slot->id); /* hides history entry + popup */
    else
        notify_popup_hide(n, slot->id); /* popup only, history kept */
}

static const WlCallbacks toast_callbacks = {
    .configure = toast_configure,
    .button = toast_button,
};

/* --- lifecycle ---------------------------------------------------------- */

static void slot_destroy(Toast *t, TSlot *slot);

Toast *toast_init(const Config *cfg, Wl *wl) {
    Toast *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    snprintf(t->font, sizeof(t->font), "%s", cfg->font);
    toast_update_font(t);
    t->tcfg = cfg->toast;
    t->opacity = config_toast_opacity(cfg);
    t->bg_opacity = config_toast_bg_opacity(cfg);
    t->animations = cfg->animations;
    t->animation_ms = cfg->animation_ms >= 50 ? cfg->animation_ms : 150;
    t->wl = wl;
    for (int i = 0; i < MAX_TOASTS; i++) {
        t->slots[i].height = TOAST_H;
        t->slots[i].id = -1;
        t->slots[i].order = -1;
        t->slots[i].anim_alpha = 1.0;
    }
    return t;
}

void toast_reload(Toast *t, const Config *cfg) {
    if (!t || !cfg) return;
    ToastCfg old = t->tcfg;
    int old_op = t->opacity;
    int old_bg_op = t->bg_opacity;
    char oldfont[sizeof(t->font)];
    snprintf(oldfont, sizeof(oldfont), "%s", t->font);
    snprintf(t->font, sizeof(t->font), "%s", cfg->font);
    t->tcfg = cfg->toast;
    t->opacity = config_toast_opacity(cfg);
    t->bg_opacity = config_toast_bg_opacity(cfg);
    t->animations = cfg->animations;
    t->animation_ms = cfg->animation_ms >= 50 ? cfg->animation_ms : 150;
    bool font_changed = strcmp(oldfont, t->font) != 0;
    if (font_changed || !t->font_desc)
        toast_update_font(t);
    /* Geometry/position/margin changes cannot be applied to existing
     * configured surfaces: drop them and let the next toast_sync() recreate
     * the still-popup notifications with the new layout. */
    bool geom_changed = old.position[0] != t->tcfg.position[0] ||
                        strcmp(old.position, t->tcfg.position) != 0 ||
                        old.margin != t->tcfg.margin ||
                        old.width != t->tcfg.width ||
                        old.max_visible != t->tcfg.max_visible ||
                        strcmp(old.monitor, t->tcfg.monitor) != 0 ||
                        font_changed;
    if (geom_changed) {
        for (int i = 0; i < MAX_TOASTS; i++)
            if (t->slots[i].surface) slot_destroy(t, &t->slots[i]);
    } else if (old_op != t->opacity || old_bg_op != t->bg_opacity) {
        for (int i = 0; i < MAX_TOASTS; i++)
            if (t->slots[i].surface) t->slots[i].drawn = false;
    }
}

static void slot_destroy(Toast *t, TSlot *slot) {
    (void)t;
    if (slot->icon) {
        cairo_surface_destroy(slot->icon);
        slot->icon = NULL;
    }
    slot->icon_round = false;
    if (slot->surface) wayland_surface_destroy(slot->surface);
    slot->surface = NULL;
    slot->id = -1;
    slot->configured = false;
    slot->drawn = false;
    slot->order = -1;
    slot->fading_in = false;
    slot->fading_out = false;
    slot->anim_start = 0;
    slot->anim_alpha = 1.0;
}

void toast_destroy(Toast *t) {
    if (!t) return;
    for (int i = 0; i < MAX_TOASTS; i++)
        slot_destroy(t, &t->slots[i]);
    if (t->layout) {
        g_object_unref(t->layout);
        t->layout = NULL;
    }
    if (t->font_desc) {
        pango_font_description_free(t->font_desc);
        t->font_desc = NULL;
    }
    free(t);
}

static TSlot *slot_by_id(Toast *t, int id) {
    for (int i = 0; i < MAX_TOASTS; i++)
        if (t->slots[i].surface && t->slots[i].id == id) return &t->slots[i];
    return NULL;
}

static TSlot *slot_free(Toast *t) {
    for (int i = 0; i < MAX_TOASTS; i++)
        if (!t->slots[i].surface) return &t->slots[i];
    return NULL;
}

static void slot_create(Toast *t, TSlot *slot, const Notification *nt, int order) {
    slot->id = nt->id;
    slot->order = order;
    slot->height = TOAST_H;
    slot->configured = false;
    slot->drawn = false;
    slot->fading_in = t->animations;
    slot->fading_out = false;
    slot->anim_start = 0;
    slot->anim_alpha = t->animations ? 0.0 : 1.0;
    snprintf(slot->app, sizeof(slot->app), "%s", nt->app_name);
    snprintf(slot->summary, sizeof(slot->summary), "%s", nt->summary);
    snprintf(slot->body, sizeof(slot->body), "%s", nt->body);
    slot->urgency = nt->urgency;

    /* Share the notification's icon surface via Cairo reference counting:
     * it stays alive even if the Notify history slot or icon cache evicts it
     * while the toast is still visible, without copying pixels. */
    slot->icon = NULL;
    slot->icon_round = false;
    Notify *n = notify_global();
    cairo_surface_t *src = n ? notify_notification_icon(n, nt) : NULL;
    if (src && cairo_surface_status(src) == CAIRO_STATUS_SUCCESS &&
        cairo_image_surface_get_width(src) > 0 &&
        cairo_image_surface_get_height(src) > 0) {
        slot->icon = cairo_surface_reference(src);
        slot->icon_round = (nt->icon_data != NULL);
    }

    int width = t->tcfg.width > 0 ? t->tcfg.width : TOAST_W;
    bool bottom = strncmp(t->tcfg.position, "bottom", 6) == 0;
    int anchor_x = 0;
    const char *pos = t->tcfg.position;
    size_t plen = strlen(pos);
    if (plen >= 6 && !strcmp(pos + plen - 6, "-right")) anchor_x = 1;
    else if (plen >= 7 && !strcmp(pos + plen - 7, "-center")) anchor_x = 2;

    WlSurfaceCfg sc;
    memset(&sc, 0, sizeof(sc));
    sc.ns = "mbar-toast";
    sc.output = t->output[0] ? t->output : NULL;
    sc.layer = 3; /* overlay: above windows and panels */
    sc.anchor_top = !bottom;
    sc.anchor_x = anchor_x;
    sc.full_width = false;
    sc.width = width;
    sc.height = TOAST_H;
    sc.exclusive = 0;
    sc.margin_x = anchor_x == 2 ? 0 : t->tcfg.margin;
    sc.margin_y = t->tcfg.margin + order * (TOAST_H + TOAST_GAP);
    sc.keyboard = false;
    WlCallbacks cb = toast_callbacks;
    cb.ud = slot;
    slot->surface = wayland_surface_create(t->wl, &sc, &cb);
    if (!slot->surface) slot_destroy(t, slot);
}

void toast_set_output(Toast *t, const char *output) {
    if (!t) return;
    const char *name = output ? output : "";
    if (!strcmp(t->output, name)) return;
    /* The existing surfaces are bound to the old output: drop them; the next
     * toast_sync() recreates the still-popup notifications on the new one. */
    for (int i = 0; i < MAX_TOASTS; i++)
        if (t->slots[i].surface) slot_destroy(t, &t->slots[i]);
    snprintf(t->output, sizeof(t->output), "%s", name);
}

void toast_sync(Toast *t, long long now_ms) {
    if (!t) return;
    if (!t->tcfg.enabled) {
        for (int i = 0; i < MAX_TOASTS; i++)
            if (t->slots[i].surface) slot_destroy(t, &t->slots[i]);
        return;
    }
    Notify *n = notify_global();
    if (!n) {
        for (int i = 0; i < MAX_TOASTS; i++)
            if (t->slots[i].surface) slot_destroy(t, &t->slots[i]);
        return;
    }
    int maxv = t->tcfg.max_visible;
    if (maxv < 1) maxv = 1;
    if (maxv > MAX_TOASTS) maxv = MAX_TOASTS;
    const Notification *pop[MAX_TOASTS];
    int np = notify_popup_list(n, pop, maxv);
    if (np > maxv) np = maxv;

    int dur = t->animation_ms >= 50 ? t->animation_ms : 150;

    /* Drop or fade out toasts whose notifications are gone or no longer popped. */
    for (int i = 0; i < MAX_TOASTS; i++) {
        TSlot *slot = &t->slots[i];
        if (!slot->surface) continue;
        bool keep = false;
        for (int k = 0; k < np; k++)
            if (pop[k]->id == slot->id) keep = true;
        if (!keep) {
            if (!t->animations || !slot->configured) {
                slot_destroy(t, slot);
            } else if (!slot->fading_out) {
                slot->fading_out = true;
                slot->fading_in = false;
                slot->anim_start = now_ms;
                slot->drawn = false;
            }
        }
    }
    /* Create / update the visible set, newest popup closest to the top. */
    for (int k = 0; k < np; k++) {
        TSlot *slot = slot_by_id(t, pop[k]->id);
        if (!slot) {
            slot = slot_free(t);
            if (!slot) break;
            slot_create(t, slot, pop[k], k);
            if (!slot->surface) continue;
        } else if (slot->fading_out) {
            slot->fading_out = false;
            slot->fading_in = t->animations;
            slot->anim_start = now_ms;
            slot->drawn = false;
        }
        slot->order = k;
        size_t plen = strlen(t->tcfg.position);
        int anchor_x = 0;
        if (plen >= 6 && !strcmp(t->tcfg.position + plen - 6, "-right"))
            anchor_x = 1;
        else if (plen >= 7 &&
                 !strcmp(t->tcfg.position + plen - 7, "-center"))
            anchor_x = 2;
        int margin_x = anchor_x == 2 ? 0 : t->tcfg.margin;
        /* margin_y is applied on the anchored vertical edge (top or bottom) */
        int margin_y = t->tcfg.margin + k * (TOAST_H + TOAST_GAP);
        wayland_surface_set_margin(slot->surface, margin_x, margin_y);
    }
    /* Advance fade-in / fade-out animations. */
    for (int i = 0; i < MAX_TOASTS; i++) {
        TSlot *slot = &t->slots[i];
        if (!slot->surface) continue;
        if (slot->fading_in && slot->configured) {
            if (slot->anim_start == 0) slot->anim_start = now_ms;
            double p = (double)(now_ms - slot->anim_start) / (double)dur;
            if (p >= 1.0) {
                slot->anim_alpha = 1.0;
                slot->fading_in = false;
            } else {
                slot->anim_alpha = anim_ease_out(p);
            }
            slot->drawn = false;
        } else if (slot->fading_out) {
            double p = (double)(now_ms - slot->anim_start) / (double)dur;
            if (p >= 1.0) {
                slot_destroy(t, slot);
                continue;
            }
            slot->anim_alpha = 1.0 - anim_ease_out(p);
            slot->drawn = false;
        }
    }
    for (int i = 0; i < MAX_TOASTS; i++) {
        TSlot *slot = &t->slots[i];
        if (slot->surface && slot->configured && !slot->drawn)
            slot_render(t, slot);
    }
}

long long toast_next_deadline(Toast *t) {
    if (!t) return 0;
    for (int i = 0; i < MAX_TOASTS; i++) {
        TSlot *slot = &t->slots[i];
        if (slot->surface && (slot->fading_in || slot->fading_out))
            return render_now_ms() + 16;
    }
    return 0; /* popup expiry is handled by notify_tick() */
}
