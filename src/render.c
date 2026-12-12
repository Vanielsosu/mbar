#include "render.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

/* ------------------------------------------------------------------ */
/* Color parsing                                                       */
/* ------------------------------------------------------------------ */

bool render_parse_color(const char *str, double *r, double *g, double *b,
                        double *a) {
    if (!str || !*str) return false;
    unsigned int ri = 0, gi = 0, bi = 0, ai = 255;
    const char *p = str;
    if (p[0] == '#' || (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))) {
        p += (p[0] == '#') ? 1 : 2;
    }
    /* Parse as hex. Accept #RGB, #RGBA, #RRGGBB and #RRGGBBAA (the 8-digit
     * RRGGBBAA form is what the shipped config uses). */
    char *end = NULL;
    size_t len = strlen(p);
    unsigned long v = strtoul(p, &end, 16);
    if (end == p) return false;
    if (len == 3 || len == 4) {
        ri = (unsigned int)((v >> (len == 3 ? 8 : 12)) & 0xF);
        gi = (unsigned int)((v >> (len == 3 ? 4 : 8)) & 0xF);
        bi = (unsigned int)((v >> (len == 3 ? 0 : 4)) & 0xF);
        ai = (len == 4) ? (unsigned int)(v & 0xF) : 0xF;
        ri = ri * 17; gi = gi * 17; bi = bi * 17; ai = ai * 17;
    } else if (len == 6) {
        ri = (unsigned int)((v >> 16) & 0xFF);
        gi = (unsigned int)((v >> 8) & 0xFF);
        bi = (unsigned int)(v & 0xFF);
    } else if (len == 8) {
        ri = (unsigned int)((v >> 24) & 0xFF);
        gi = (unsigned int)((v >> 16) & 0xFF);
        bi = (unsigned int)((v >> 8) & 0xFF);
        ai = (unsigned int)(v & 0xFF);
    } else {
        return false;
    }
    *r = ri / 255.0;
    *g = gi / 255.0;
    *b = bi / 255.0;
    *a = ai / 255.0;
    return true;
}

static void set_source_color(cairo_t *cr, const char *str, double fallback_a) {
    double r, g, b, a;
    if (render_parse_color(str, &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
    } else {
        cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, fallback_a);
    }
}

/* ------------------------------------------------------------------ */
/* Init / destroy                                                      */
/* ------------------------------------------------------------------ */

/* Forward declaration. */
static cairo_surface_t *g_surface = NULL;
static unsigned char *g_data = NULL;
static int g_stride = 0;

bool render_init(Render *r, int width, int height, const Config *cfg) {
    memset(r, 0, sizeof(*r));
    r->width = width;
    r->height = height;

    g_surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(g_surface) != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "render: cannot create surface\n");
        return false;
    }
    r->cr = cairo_create(g_surface);
    g_data = cairo_image_surface_get_data(g_surface);
    g_stride = cairo_image_surface_get_stride(g_surface);
    r->stride = g_stride;

    PangoLayout *layout = pango_cairo_create_layout(r->cr);
    r->layout = layout;

    char font_str[128];
    snprintf(font_str, sizeof(font_str), "%s %d",
             cfg->font_primary, cfg->font_size);
    r->font_desc = pango_font_description_from_string(font_str);
    pango_layout_set_font_description(layout, r->font_desc);

    snprintf(font_str, sizeof(font_str), "%s %d",
             cfg->font_icon, cfg->font_size);
    r->icon_font_desc = pango_font_description_from_string(font_str);

    return true;
}

void render_destroy(Render *r) {
    if (r->layout) g_object_unref(r->layout);
    if (r->font_desc) pango_font_description_free(r->font_desc);
    if (r->icon_font_desc) pango_font_description_free(r->icon_font_desc);
    if (r->cr) cairo_destroy(r->cr);
    if (g_surface) cairo_surface_destroy(g_surface);
    memset(r, 0, sizeof(*r));
}

bool render_resize(Render *r, int width, int height) {
    r->width = width;
    r->height = height;
    if (g_surface) {
        cairo_surface_destroy(g_surface);
        g_surface = NULL;
    }
    g_surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(g_surface) != CAIRO_STATUS_SUCCESS) return false;
    if (r->cr) cairo_destroy(r->cr);
    r->cr = cairo_create(g_surface);
    g_data = cairo_image_surface_get_data(g_surface);
    g_stride = cairo_image_surface_get_stride(g_surface);
    r->stride = g_stride;
    if (r->layout) {
        g_object_unref(r->layout);
        r->layout = pango_cairo_create_layout(r->cr);
        pango_layout_set_font_description(r->layout, r->font_desc);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Drawing helpers                                                     */
/* ------------------------------------------------------------------ */

static void draw_rounded_rect(cairo_t *cr, double x, double y,
                              double w, double h, double radius) {
    double pi = 3.14159265358979323846;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - radius, y + radius, radius, -pi / 2, 0);
    cairo_arc(cr, x + w - radius, y + h - radius, radius, 0, pi / 2);
    cairo_arc(cr, x + radius, y + h - radius, radius, pi / 2, pi);
    cairo_arc(cr, x + radius, y + radius, radius, pi, 3 * pi / 2);
    cairo_close_path(cr);
}

static void draw_text(cairo_t *cr, PangoLayout *layout, const char *text,
                      int x, int y, int max_w, int line_h, const char *color,
                      bool center) {
    pango_layout_set_text(layout, text, -1);
    if (max_w > 0) {
        pango_layout_set_width(layout, max_w * PANGO_SCALE);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    int tw, th;
    pango_layout_get_pixel_size(layout, &tw, &th);
    int tx = x;
    if (center) tx = x + (max_w - tw) / 2;
    set_source_color(cr, color, 1.0);
    cairo_move_to(cr, tx, y + (line_h - th) / 2);
    pango_cairo_show_layout(cr, layout);
}

/* ------------------------------------------------------------------ */
/* Main render                                                         */
/* ------------------------------------------------------------------ */

void *render_frame(Render *r, const Config *cfg,
                   const IpcMonitor *monitors, int monitor_count,
                   const IpcClient *clients, int client_count,
                   int active_monitor_idx, bool visible) {
    if (!r->cr || !g_surface) return NULL;

    int W = r->width;
    int H = r->height;

    /* Clear. */
    cairo_save(r->cr);
    cairo_set_operator(r->cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(r->cr);
    cairo_restore(r->cr);

    /* Hidden bar: draw nothing, leaving a fully transparent surface. It stays
     * mapped so the pointer can still enter it and reveal the bar. */
    if (!visible) {
        cairo_surface_flush(g_surface);
        return g_data;
    }

    /* Background. */
    set_source_color(r->cr, cfg->bar_background, 0.9);
    cairo_rectangle(r->cr, 0, 0, W, H);
    cairo_fill(r->cr);

    /* Find the active monitor's tag data. */
    const IpcMonitor *mon = NULL;
    if (active_monitor_idx >= 0 && active_monitor_idx < monitor_count) {
        mon = &monitors[active_monitor_idx];
    } else if (monitor_count > 0) {
        for (int i = 0; i < monitor_count; i++) {
            if (monitors[i].active) { mon = &monitors[i]; break; }
        }
        if (!mon) mon = &monitors[0];
    }

    /* ---- Tags (left side) ---- */
    r->tag_count = 0;
    int tag_x = 8;
    int tag_y = 4;
    int tag_h = H - 8;
    int tag_w = 32;
    int gap = 4;

    if (mon) {
        int max_tags = cfg->tag_count;
        if (max_tags > 32) max_tags = 32;
        for (int i = 0; i < mon->tag_count && i < max_tags; i++) {
            const IpcTag *t = &mon->tags[i];
            /* Determine colors. */
            const char *bg, *fg;
            if (t->is_urgent) {
                bg = cfg->tag_urgent_bg;
                fg = cfg->tag_urgent_fg;
            } else if (t->is_active) {
                bg = cfg->tag_active_bg;
                fg = cfg->tag_active_fg;
            } else if (t->client_count > 0) {
                bg = cfg->tag_occupied_bg;
                fg = cfg->tag_occupied_fg;
            } else {
                bg = cfg->tag_empty_bg;
                fg = cfg->tag_empty_fg;
            }

            /* Draw tag button. */
            draw_rounded_rect(r->cr, tag_x, tag_y, tag_w, tag_h, 4.0);
            set_source_color(r->cr, bg, 1.0);
            cairo_set_operator(r->cr, CAIRO_OPERATOR_OVER);
            cairo_fill(r->cr);

            /* Tag label. */
            char label[16];
            if (strcmp(cfg->tag_mode, "dot") == 0) {
                snprintf(label, sizeof(label), "%s",
                         t->is_active ? "\xef\x90\x8f" :
                         t->client_count > 0 ? "\xef\x91\x8b" : "\xef\x91\x8a");
            } else if (strcmp(cfg->tag_mode, "both") == 0) {
                snprintf(label, sizeof(label), "%d", t->index);
            } else {
                snprintf(label, sizeof(label), "%d", t->index);
            }

            /* Use icon font for dot mode. */
            PangoFontDescription *saved = r->font_desc;
            if (strcmp(cfg->tag_mode, "dot") == 0) {
                pango_layout_set_font_description(r->layout, r->icon_font_desc);
            }
            draw_text(r->cr, r->layout, label, tag_x, tag_y, tag_w, tag_h, fg,
                      true);
            pango_layout_set_font_description(r->layout, saved);

            /* Client count badge. */
            if (cfg->tag_show_count && t->client_count > 0) {
                char badge[16];
                snprintf(badge, sizeof(badge), "%d", t->client_count);
                pango_layout_set_font_description(r->layout, r->font_desc);
                pango_layout_set_text(r->layout, badge, -1);
                int bw, bh;
                pango_layout_get_pixel_size(r->layout, &bw, &bh);
                /* Small circle at bottom-right. */
                double bx = tag_x + tag_w - 6;
                double by = tag_y + tag_h - 6;
                cairo_arc(r->cr, bx, by, 6, 0, 2 * 3.14159265358979323846);
                set_source_color(r->cr, cfg->tag_active_bg, 1.0);
                cairo_fill(r->cr);
                set_source_color(r->cr, cfg->tag_active_fg, 1.0);
                cairo_move_to(r->cr, bx - bw / 2.0, by - bh / 2.0);
                pango_cairo_show_layout(r->cr, r->layout);
            }

            /* Record hit region. */
            if (r->tag_count < 32) {
                TagRegion *tr = &r->tag_regions[r->tag_count++];
                tr->index = t->index;
                tr->x = tag_x;
                tr->y = tag_y;
                tr->w = tag_w;
                tr->h = tag_h;
                tr->active = t->is_active;
                tr->urgent = t->is_urgent;
                tr->client_count = t->client_count;
            }

            tag_x += tag_w + gap;
        }
    }

    /* ---- Taskbar (center) ---- */
    r->taskbar_count = 0;
    int task_x = tag_x + 12;
    int task_y = 4;
    int task_h = H - 8;
    int task_max_w = cfg->taskbar_max_width > 0 ? cfg->taskbar_max_width : 200;

    if (cfg->taskbar_enabled && mon) {
        for (int i = 0; i < client_count && i < 64; i++) {
            const IpcClient *c = &clients[i];
            /* Only show clients on the active monitor. */
            if (mon->name[0] && strcmp(c->monitor, mon->name) != 0) continue;
            /* Skip minimized. */
            if (c->is_minimized) continue;

            /* Keep the full title; Pango ellipsizes it when the button
             * would exceed the configured maximum width. */
            char title[256];
            snprintf(title, sizeof(title), "%s", c->title);

            const char *bg = c->is_focused ? cfg->taskbar_active_bg
                                           : cfg->taskbar_inactive_bg;
            const char *fg = c->is_focused ? cfg->taskbar_active_fg
                                           : cfg->taskbar_inactive_fg;
            if (c->is_urgent) bg = cfg->tag_urgent_bg;

            /* Measure text to size the button. Reset the layout width first:
             * the tag drawing above leaves a fixed width on the shared
             * layout, which would clip every title to the tag width. */
            pango_layout_set_font_description(r->layout, r->font_desc);
            pango_layout_set_width(r->layout, -1);
            pango_layout_set_text(r->layout, title, -1);
            int tw, th;
            pango_layout_get_pixel_size(r->layout, &tw, &th);
            int bw = tw + 24;
            if (bw > task_max_w) bw = task_max_w;
            if (bw < 40) bw = 40;

            draw_rounded_rect(r->cr, task_x, task_y, bw, task_h, 4.0);
            set_source_color(r->cr, bg, 1.0);
            cairo_fill(r->cr);

            draw_text(r->cr, r->layout, title, task_x + 10, task_y,
                      bw - 20, task_h, fg, false);

            if (r->taskbar_count < 64) {
                TaskbarRegion *tbr = &r->taskbar_regions[r->taskbar_count++];
                tbr->client_id = c->id;
                tbr->x = task_x;
                tbr->y = task_y;
                tbr->w = bw;
                tbr->h = task_h;
                tbr->focused = c->is_focused;
                tbr->urgent = c->is_urgent;
            }

            task_x += bw + 4;
        }
    }

    cairo_surface_flush(g_surface);
    return g_data;
}

void *render_frame_data(Render *r) {
    (void)r;
    return g_data;
}

int render_stride(const Render *r) {
    return r ? r->stride : 0;
}

int render_width(const Render *r) {
    return r ? r->width : 0;
}

int render_height(const Render *r) {
    return r ? r->height : 0;
}

int render_hit_tag(const Render *r, int x, int y) {
    for (int i = 0; i < r->tag_count; i++) {
        const TagRegion *tr = &r->tag_regions[i];
        if (x >= tr->x && x < tr->x + tr->w &&
            y >= tr->y && y < tr->y + tr->h) {
            return tr->index;
        }
    }
    return 0;
}

int render_hit_taskbar(const Render *r, int x, int y) {
    for (int i = 0; i < r->taskbar_count; i++) {
        const TaskbarRegion *tbr = &r->taskbar_regions[i];
        if (x >= tbr->x && x < tbr->x + tbr->w &&
            y >= tbr->y && y < tbr->y + tbr->h) {
            return tbr->client_id;
        }
    }
    return 0;
}
