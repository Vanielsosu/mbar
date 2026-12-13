/* widget.h — widget interface and registry. */
#ifndef MP_WIDGET_H
#define MP_WIDGET_H

#include <stdbool.h>
#include <stdint.h>

#include <cairo/cairo.h>

#include "config.h"

struct Bar;

struct Widget {
    char name[32];
    struct Bar *bar;
    const struct WidgetOps *ops;
    void *data;
    int x;
    int width;
    int width_min;
    int height;
    bool align_center;
    long long next_tick;   /* 0 = no timer */
};

struct WidgetOps {
    void (*init)(struct Widget *w);
    int  (*measure)(struct Widget *w, int h);
    void (*draw)(struct Widget *w, cairo_t *cr, int x, int y, int h);
    bool (*click)(struct Widget *w, uint32_t button, int x, int y);
    void (*scroll)(struct Widget *w, int axis, int delta);
    void (*tick)(struct Widget *w, long long now_ms);
    /* Drop-down: size it, then draw/click it. */
    void (*dropdown_size)(struct Widget *w, int *width, int *height);
    void (*dropdown_draw)(struct Widget *w, cairo_t *cr, int width, int height);
    bool (*dropdown_click)(struct Widget *w, uint32_t button, int x, int y);
    void (*dropdown_close)(struct Widget *w);
    /* Pointer hover inside the widget's own bar area (no button pressed). */
    void (*hover_enter)(struct Widget *w, int x, int y);
    void (*hover_leave)(struct Widget *w);
    void (*destroy)(struct Widget *w);
};

struct Widget *widget_create(const char *name, struct Bar *bar);
void widget_free(struct Widget *w);

int  widget_opt_int(const Config *cfg, const char *type, const char *key, int dflt);
bool widget_opt_bool(const Config *cfg, const char *type, const char *key, bool dflt);
const char *widget_opt_str(const Config *cfg, const char *type, const char *key,
                           const char *dflt);

#endif
