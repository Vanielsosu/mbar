/* widget_int.h — internal API shared by the built-in widgets. */
#ifndef MP_WIDGET_INT_H
#define MP_WIDGET_INT_H

#include <stdbool.h>
#include <stdint.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "bar.h"
#include "widget.h"
#include "platform/backend.h"
#include "render.h"

const Config *bar_config(Bar *bar);
const BarCfg *bar_bcfg(Bar *bar);
CompositorBackend *bar_backend(Bar *bar);
cairo_t *bar_cairo(Bar *bar);
PangoLayout *bar_layout(Bar *bar);
PangoFontDescription *bar_font(Bar *bar);
PangoFontDescription *bar_icon_font(Bar *bar);
int bar_width(Bar *bar);
int bar_height(Bar *bar);
int bar_dd_opacity(Bar *bar, const struct Widget *owner);
int bar_dd_bg_opacity(Bar *bar, const struct Widget *owner);
void bar_redraw(Bar *bar);

static inline int widget_eff_bg_opacity(const struct Widget *w) {
    if (!w) return OPACITY_UNSET;
    return config_widget_bg_opacity(w->bar ? bar_config(w->bar) : NULL,
                                    w->bg_opacity);
}
const BarState *bar_state(Bar *bar);
void bar_dropdown_toggle(Bar *bar, struct Widget *owner);
void bar_dropdown_open_at(Bar *bar, struct Widget *owner, int anchor_x);
void bar_dropdown_close(Bar *bar);
bool bar_dropdown_is_open(Bar *bar);
void bar_dropdown_cancel_close(Bar *bar);
void bar_dropdown_set_autohide_delay(Bar *bar, int delay_ms);

/* Widget constructors. */
struct Widget *taglist_widget_create(struct Bar *bar, const Config *cfg);
struct Widget *taskbar_widget_create(struct Bar *bar, const Config *cfg);
struct Widget *tray_widget_create(struct Bar *bar, const Config *cfg);
struct Widget *clock_widget_create(struct Bar *bar, const Config *cfg);
struct Widget *pill_widget_create(struct Bar *bar, const Config *cfg,
                                  const char *name);
struct Widget *weather_widget_create(struct Bar *bar, const Config *cfg);
struct Widget *sysmon_widget_create(struct Bar *bar, const Config *cfg);
struct Widget *notifications_widget_create(struct Bar *bar, const Config *cfg);
struct Widget *caffeine_widget_create(struct Bar *bar, const Config *cfg);
struct Widget *keyboard_widget_create(struct Bar *bar, const Config *cfg);

#endif
