#ifndef MP_RENDER_H
#define MP_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include "config.h"
#include "ipc.h"

/* Forward declarations for Cairo/Pango. */
typedef struct _cairo cairo_t;
typedef struct _PangoLayout PangoLayout;
typedef struct _PangoFontDescription PangoFontDescription;
typedef struct _PangoContext PangoContext;

/* A rendered tag button region. */
typedef struct {
    int index;        /* 1-based tag index */
    int x, y, w, h;   /* bounding box in panel coords */
    bool active;
    bool urgent;
    int client_count;
} TagRegion;

/* A rendered taskbar button region. */
typedef struct {
    int client_id;
    int x, y, w, h;
    bool focused;
    bool urgent;
} TaskbarRegion;

/* Render state: holds the surface, layout, and hit-test regions. */
typedef struct Render {
    cairo_t *cr;
    PangoLayout *layout;
    PangoFontDescription *font_desc;
    PangoFontDescription *icon_font_desc;
    int width, height;
    int stride;   /* cairo image surface stride in bytes */

    TagRegion tag_regions[32];
    int tag_count;
    TaskbarRegion taskbar_regions[64];
    int taskbar_count;

    /* current state snapshot */
    IpcMonitor monitors[8];
    int monitor_count;
    IpcClient clients[64];
    int client_count;
    int active_monitor_idx;
    bool visible;
} Render;

/* Initialize the render context. Creates a Cairo image surface of the given
 * size and a Pango layout. */
bool render_init(Render *r, int width, int height, const Config *cfg);

/* Destroy the render context. */
void render_destroy(Render *r);

/* Resize the render surface. */
bool render_resize(Render *r, int width, int height);

/* Render the full panel. Returns the Cairo surface data pointer (ARGB32). */
void *render_frame_data(Render *r);

/* Cairo stride of the backing image surface, in bytes. */
int render_stride(const Render *r);

/* Current backing surface dimensions. */
int render_width(const Render *r);
int render_height(const Render *r);

void *render_frame(Render *r, const Config *cfg,
                   const IpcMonitor *monitors, int monitor_count,
                   const IpcClient *clients, int client_count,
                   int active_monitor_idx, bool visible);

/* Hit-test: return tag index at (x,y), or 0 if none. */
int render_hit_tag(const Render *r, int x, int y);

/* Hit-test: return client id at (x,y), or 0 if none. */
int render_hit_taskbar(const Render *r, int x, int y);

/* Parse a color string "#RRGGBBAA" or "0xRRGGBBAA" into Cairo components.
 * Returns true on success. */
bool render_parse_color(const char *str, double *r, double *g, double *b,
                        double *a);

#endif /* MP_RENDER_H */
