/* config.h — mbar 0.2 configuration (TOML subset).
 *
 * [general]              font, font_icon, icons-path, refresh_interval_ms,
 *                        autohide, hide_delay_ms, theme
 * [bar-1] ... [bar-8]    output, position, height, layer, left/center/right,
 *                        background, padding, spacing, exclusive, autohide
 * [widget.NAME]          free-form per-widget options
 * [wallpaper]            enabled, folder, interval_sec, effect, animation_ms,
 *                        order, mode
 * [wallpaper.MONITOR]    per-monitor overrides (same keys as [wallpaper])
 * [notifications]        enabled, history, max_items, icon
 * [toast]                enabled, position, monitor, margin, width, max_visible
 * [lua]                  dir — folder with custom Lua widget modules
 *                        ("lua:<name>" bar entries; options in [widget.lua.<name>])
 *
 * Deprecated 0.1 keys ([monitor.*], [tags], [taskbar], [tray], ...) are
 * accepted but ignored, with a warning printed once.
 */
#ifndef MP_CONFIG_H
#define MP_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_BARS 8
#define MAX_WIDGET_TYPES 24
#define MAX_WIDGET_OPTS 16
#define MAX_WALLPAPER_MONITORS 8
#define MAX_STRING 256
#define MAX_ERROR 512

typedef struct {
    char output[64];                /* monitor name, or "all"/"" = all */
    char position[16];              /* top | bottom */
    int  height;
    char layer[16];                 /* top | bottom | overlay */
    char **left;                    /* dyn array of widget names */
    char **center;
    char **right;
    int  nleft, ncenter, nright;
    int  left_cap, center_cap, right_cap;
    char background[32];
    int  padding;
    int  spacing;
    bool exclusive;
    bool autohide;
    bool autohide_set;
    bool hover;                     /* highlight hovered interactive widgets */
    bool hover_set;
    char hover_bg[32];              /* highlight colour, default #ffffff12 */
    int  hover_radius;              /* rounded-rect radius, default 4 */
    int  hover_margin_x;            /* hover pill inset from widget left/right */
    int  hover_margin_y;            /* hover pill inset from bar top/bottom */
    int  pill_margin_x;             /* active pill inset from widget left/right */
    int  pill_margin_y;             /* active pill inset from bar top/bottom */
    bool border_top;                /* draw an inner edge line along the top */
    bool border_bottom;             /* draw an inner edge line along the bottom */
    char border_color[32];          /* edge line colour, default #ffffff20 */
    int  border_width;              /* edge line thickness in px, 1..8, default 1 */
} BarCfg;

typedef struct {
    char name[32];
    char keys[MAX_WIDGET_OPTS][32];
    char vals[MAX_WIDGET_OPTS][64];
    int  nkeys;
} WidgetTypeCfg;

typedef struct {
    bool enabled;
    char folder[MAX_STRING];
    int  interval_sec;              /* 0 = never cycle */
    char effect[32];                /* fade | slide-left | slide-up | wipe | none */
    int  animation_ms;
    char order[16];                 /* shuffle | sequential */
    char mode[16];                  /* fill | fit | stretch */
} WallpaperCfg;

typedef struct {
    char name[64];
    bool enabled, enabled_set;
    char folder[MAX_STRING];
    bool folder_set;
    char effect[32];
    bool effect_set;
    int  animation_ms;
    bool animation_ms_set;
    char order[16];
    bool order_set;
    char mode[16];
    bool mode_set;
    int  interval_sec;
    bool interval_sec_set;
} WallpaperMonitorCfg;

typedef struct {
    bool enabled;
    int  history;                   /* max stored notifications */
    int  max_items;                 /* dropdown rows */
    char icon[32];
} NotificationCfg;

typedef struct {
    bool enabled;
    char position[24];
    char monitor[64];
    int margin;
    int width;
    int max_visible;
} ToastCfg;

typedef struct {
    char font[96];                  /* e.g. "JetBrainsMono Nerd Font 12" */
    char font_icon[96];
    char icons_path[512];           /* folder with named icon files; "" = defaults */
    char theme[16];                 /* "none", "auto", "gtk" or "qt" */
    int  refresh_interval_ms;
    bool autohide;
    int  hide_delay_ms;

    int  nbar;
    BarCfg bars[MAX_BARS];

    WidgetTypeCfg widgets[MAX_WIDGET_TYPES];
    int nwidget_types;

    WallpaperCfg wallpaper;
    WallpaperMonitorCfg wallpaper_monitors[MAX_WALLPAPER_MONITORS];
    int nwallpaper_monitors;

    NotificationCfg notifications;

    ToastCfg toast;

    /* [lua] */
    char lua_dir[256];               /* module folder; "" = default */
} Config;

typedef struct {
    Config cfg;
} ConfigStore;

bool config_load(ConfigStore *store, const char *path, char *err, size_t errlen);
bool config_validate(const Config *cfg, char *err, size_t errlen);
void config_clear_widget_lists(Config *cfg);

const char *config_widget_opt(const Config *cfg, const char *type, const char *key);
int  config_widget_int(const Config *cfg, const char *type, const char *key, int dflt);
bool config_widget_bool(const Config *cfg, const char *type, const char *key, bool dflt);
const char *config_widget_str(const Config *cfg, const char *type, const char *key, const char *dflt);

/* Copy up to `max` key/value pairs of the widget type `type` into the
 * caller-provided arrays. Returns the number written, or -1 when the type
 * is unknown. Used by lua_widget.c to build the module `opts` table. */
int config_widget_keys(const Config *cfg, const char *type,
                       const char **keys, const char **vals, int max);

#endif
