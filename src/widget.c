/* widget.c — widget registry and config option helpers. */

#include "log.h"
#include "widget.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bar.h"
#include "lua_widget.h"
#include "widgets/caffeine.h"
#include "widgets/keyboard.h"
#include "widgets/widget_int.h"

struct Widget *widget_create(const char *name, struct Bar *bar) {
    const Config *cfg = bar_config(bar);
    struct Widget *w = NULL;

    /* Every widget kind goes through the same lifecycle: the factory only
     * allocates and initialises state, then widget_create() calls ops->init
     * exactly once (Lua widgets load/init their module in that hook too). */
    bool is_pill = (strncmp(name, "pill-", 5) == 0);

    if (is_pill)                            w = pill_widget_create(bar, cfg, name);
    else if (strncmp(name, "lua:", 4) == 0) w = lua_widget_create(bar, cfg, name + 4);
    else if (strcmp(name, "taglist") == 0)  w = taglist_widget_create(bar, cfg);
    else if (strcmp(name, "taskbar") == 0)  w = taskbar_widget_create(bar, cfg);
    else if (strcmp(name, "tray") == 0)     w = tray_widget_create(bar, cfg);
    else if (strcmp(name, "clock") == 0)    w = clock_widget_create(bar, cfg);
    else if (strcmp(name, "weather") == 0)  w = weather_widget_create(bar, cfg);
    else if (strcmp(name, "sysmon") == 0)   w = sysmon_widget_create(bar, cfg);
    else if (strcmp(name, "notifications") == 0)
        w = notifications_widget_create(bar, cfg);
    else if (strcmp(name, "caffeine") == 0) w = caffeine_widget_create(bar, cfg);
    else if (strcmp(name, "keyboard") == 0) w = keyboard_widget_create(bar, cfg);
    else
        log_warn("widget: unknown widget '%s' ignored\n", name);

    if (w) {
        if (is_pill) {
            const PillCfg *pc = config_find_pill(cfg, name);
            w->opacity = (pc && pc->opacity >= 0) ? pc->opacity : 100;
            w->bg_opacity = pc ? pc->bg_opacity : OPACITY_UNSET;
            w->dropdown_opacity = OPACITY_UNSET;
            w->dropdown_bg_opacity = OPACITY_UNSET;
        } else {
            char opt_type[WIDGET_NAME_MAX];
            if (strncmp(name, "lua:", 4) == 0)
                snprintf(opt_type, sizeof(opt_type), "lua.%s", name + 4);
            else
                snprintf(opt_type, sizeof(opt_type), "%s", name);
            w->opacity = widget_opt_opacity(cfg, opt_type, "opacity", 100);
            w->bg_opacity = widget_opt_opacity(cfg, opt_type, "bg_opacity",
                                               OPACITY_UNSET);
            w->dropdown_opacity = widget_opt_opacity(cfg, opt_type,
                                                     "dropdown_opacity",
                                                     OPACITY_UNSET);
            w->dropdown_bg_opacity = widget_opt_opacity(cfg, opt_type,
                                                        "dropdown_bg_opacity",
                                                        OPACITY_UNSET);
        }
        w->topics = w->ops ? w->ops->topics : 0;
        if (w->ops && w->ops->init) w->ops->init(w);
    }
    return w;
}

void widget_free(struct Widget *w) {
    if (!w) return;
    if (w->ops && w->ops->destroy) w->ops->destroy(w);
    free(w);
}

const char *widget_opt_str(const Config *cfg, const char *type, const char *key,
                           const char *dflt) {
    return config_widget_str(cfg, type, key, dflt);
}

int widget_opt_int(const Config *cfg, const char *type, const char *key, int dflt) {
    return config_widget_int(cfg, type, key, dflt);
}

int widget_opt_opacity(const Config *cfg, const char *type, const char *key, int dflt) {
    return config_widget_opacity(cfg, type, key, dflt);
}

bool widget_opt_bool(const Config *cfg, const char *type, const char *key, bool dflt) {
    return config_widget_bool(cfg, type, key, dflt);
}
