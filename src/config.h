/* config.h — mbar configuration (TOML subset), arena-owned.
 *
 * [general]              font, font_icon, icons-path, refresh_interval_ms,
 *                        autohide, hide_delay_ms, theme
 * [bar-N]                output, position, height, layer, left/center/right,
 *                        background, padding, spacing, exclusive, autohide,
 *                        round, margin, margin_x, margin_y, border
 * [pill-NAME]            widgets, background/bg, bg_opacity, opacity,
 *                        round/radius, padding, spacing, margin, margin_x,
 *                        margin_y, border_color, border_width
 * [widget.NAME]          free-form per-widget options
 * [wallpaper]            enabled, folder, interval_sec, effect, animation_ms,
 *                        order, mode
 * [wallpaper.MONITOR]    per-monitor overrides (same keys as [wallpaper])
 * [notifications]        enabled, history, max_items, icon, sound, sound_low,
 *                        sound_normal, sound_critical, sound_cmd,
 *                        sound_volume, sound_cooldown_ms, respect_sound_hints
 * [toast]                enabled, position, monitor, margin, width, max_visible
 * [lua]                  dir — folder with custom Lua widget modules
 *                        ("lua:<name>" bar entries; options in [widget.lua.<name>])
 * [quick_menu]           items — list of "Label = command" or "---" entries
 *                        shown in the unused-space right-click menu
 *
 * All variable-length parsed data (bars, widget lists/options, wallpaper
 * monitor overrides and their strings) is owned by a ConfigArena: loading a
 * config is transactional — a failed load resets the arena to empty and
 * leaves nothing to free by hand. Hot reload parses a candidate into a
 * separate ConfigArena and swaps it in only when validation succeeds.
 *
 * Deprecated 0.1 keys ([monitor.*], [tags], [taskbar], [tray], ...) are
 * accepted but ignored, with a warning printed once.
 */
#ifndef MP_CONFIG_H
#define MP_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "core/arena.h"

#define MAX_STRING 256
#define MAX_ERROR 512

#ifndef OPACITY_UNSET
#define OPACITY_UNSET (-1)
#endif

typedef struct {
    char output[64];                /* monitor name, or "all"/"" = all */
    char position[16];              /* top | bottom | left | right */
    int  height;
    int  width;                     /* optional thickness override for left/right */
    char layer[16];                 /* top | bottom | overlay */
    char **left;                    /* arena array of widget names */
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
    bool border;                    /* draw a 4-sided border following bar rounding */
    char border_color[32];          /* edge/border colour, default #ffffff20 */
    int  border_width;              /* edge/border thickness in px, 1..8, default 1 */
    int  round;                     /* panel corner radius in px, 0..64 (alias: radius) */
    int  margin;                    /* shorthand for margin_x/margin_y, 0..256 */
    int  margin_x;                  /* horizontal panel margin in px, 0..256 */
    int  margin_y;                  /* vertical panel margin in px, 0..256 */
    bool margin_set;
    bool margin_x_set;
    bool margin_y_set;
    bool rotate;                    /* vertical bars: rotate content 90 deg (default true);
                                       false stacks upright full-width rows */
    int  opacity;                   /* OPACITY_UNSET (inherits [general]) or 0..100 */
    int  bg_opacity;                /* OPACITY_UNSET (inherits [general]) or 0..100 */
    int  dropdown_opacity;          /* OPACITY_UNSET (inherits [general]) or 0..100 */
    int  dropdown_bg_opacity;       /* OPACITY_UNSET (inherits [general]) or 0..100 */
} BarCfg;

typedef struct {
    char name[64];                  /* full section name, e.g. "pill-clock" */
    char **widgets;                 /* arena array of child widget names */
    int  nwidgets;
    int  widgets_cap;
    char background[32];            /* fill colour (alias: bg), "" = none */
    int  bg_opacity;                /* OPACITY_UNSET or 0..100 */
    int  opacity;                   /* OPACITY_UNSET or 0..100 */
    int  round;                     /* corner radius in px, 0..64 (alias: radius) */
    int  padding;                   /* inner padding in px, 0..64, default 8 */
    int  spacing;                   /* gap between children in px, 0..64, default 6 */
    int  margin;                    /* shorthand for margin_x/margin_y, 0..64 */
    int  margin_x;                  /* horizontal margin in px, 0..64, default 0 */
    int  margin_y;                  /* vertical margin in px, 0..64, default 0 */
    bool margin_set;
    bool margin_x_set;
    bool margin_y_set;
    char border_color[32];          /* border colour, default #ffffff20 */
    int  border_width;              /* border thickness in px, 0..8, default 0 */
} PillCfg;

typedef struct {
    char *name;                     /* arena string */
    char **keys;                    /* arena array of key strings */
    char **vals;                    /* arena array of value strings */
    int  nkeys;
    int  cap;
} WidgetTypeCfg;

typedef struct {
    bool enabled;
    char folder[MAX_STRING];
    int  interval_sec;              /* 0 = never cycle */
    char effect[32];                /* fade | slide-left | slide-up | wipe | none */
    int  animation_ms;
    char order[16];                 /* shuffle | sequential */
    char mode[16];                  /* fill | fit | stretch */
    char drag_n_drop_icon[MAX_STRING];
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
    char drag_n_drop_icon[MAX_STRING];
    bool drag_n_drop_icon_set;
} WallpaperMonitorCfg;

typedef struct {
    bool enabled;
    int  history;                   /* max stored notifications */
    int  max_items;                 /* dropdown rows */
    char icon[32];
    char sound[MAX_STRING];         /* "none" | preset | file path */
    char sound_low[MAX_STRING];     /* "" = inherit sound */
    char sound_normal[MAX_STRING];  /* "" = inherit sound */
    char sound_critical[MAX_STRING];/* "" = inherit sound */
    char sound_cmd[MAX_STRING];     /* optional custom player command */
    int  sound_volume;              /* 0..100, default 100 */
    int  sound_cooldown_ms;         /* 0..10000, default 250 */
    bool respect_sound_hints;       /* honour suppress-sound / sound-* hints */
} NotificationCfg;

typedef struct {
    bool enabled;
    char position[24];
    char monitor[64];
    int margin;
    int width;
    int max_visible;
    int opacity;                    /* OPACITY_UNSET (inherits [general]) or 0..100 */
    int bg_opacity;                 /* OPACITY_UNSET (inherits [general]) or 0..100 */
} ToastCfg;

typedef struct {
    char **items;                   /* arena array of "Label = command" or "---" */
    int  nitems;
    int  items_cap;
    int  opacity;                   /* OPACITY_UNSET (inherits dropdown) or 0..100 */
    int  bg_opacity;                /* OPACITY_UNSET (inherits dropdown) or 0..100 */
} QuickMenuCfg;

enum {
    QUICK_MENU_ITEM_INVALID = 0,
    QUICK_MENU_ITEM_SEP = 1,
    QUICK_MENU_ITEM_CMD = 2,
};

/* Parse one [quick_menu] item string into a separator ("---") or a trimmed
 * (label, command) pair split on the first '='. */
int quick_menu_parse_item(const char *raw, char *label, size_t label_len,
                          char *cmd, size_t cmd_len);

/* Diff bitmask returned by config_diff() for SIGHUP hot reload: each changed
 * area is reconfigured in place; subsystems not named in the mask keep their
 * runtime state untouched. */
enum {
    CONFIG_DIFF_NONE          = 0,
    CONFIG_DIFF_BARS          = 1u << 0, /* bar sections + widget layout lists */
    CONFIG_DIFF_GENERAL       = 1u << 1, /* general scalars: fonts, refresh, autohide */
    CONFIG_DIFF_THEME         = 1u << 2, /* [general] theme / icons-path */
    CONFIG_DIFF_LUA           = 1u << 3, /* [lua] dir */
    CONFIG_DIFF_TOAST         = 1u << 4,
    CONFIG_DIFF_WALLPAPER     = 1u << 5,
    CONFIG_DIFF_NOTIFICATIONS = 1u << 6,
    CONFIG_DIFF_QUICK_MENU    = 1u << 7, /* [quick_menu] items */
};

typedef struct {
    char font[96];                  /* e.g. "JetBrainsMono Nerd Font 12" */
    char font_icon[96];
    char icons_path[512];           /* folder with named icon files; "" = defaults */
    char theme[16];                 /* "none", "auto", "gtk" or "qt" */
    int  refresh_interval_ms;
    bool autohide;
    int  hide_delay_ms;
    bool animations;                /* opt-in micro-animations (default false) */
    int  animation_ms;              /* micro-animation duration 50..1000 (default 150) */
    int  tooltip_delay_ms;          /* hover tooltip delay 0..5000 (0 disables, default 400) */
    int  opacity;                   /* global whole-element opacity 0..100 (default 100) */
    int  bg_opacity;                /* global background opacity 0..100, or OPACITY_UNSET */
    int  dropdown_opacity;          /* global dropdown opacity 0..100, or OPACITY_UNSET */
    int  dropdown_bg_opacity;       /* global dropdown bg opacity 0..100, or OPACITY_UNSET */

    int  nbar;
    BarCfg *bars;                   /* arena array of nbar bars */

    PillCfg *pills;                 /* arena array of npills pill containers */
    int  npills;
    int  pills_cap;

    WidgetTypeCfg *widgets;         /* arena array of nwidget_types types */
    int  nwidget_types;
    int  widget_types_cap;

    WallpaperCfg wallpaper;
    WallpaperMonitorCfg *wallpaper_monitors; /* arena array */
    int  nwallpaper_monitors;
    int  wallpaper_monitors_cap;

    NotificationCfg notifications;

    ToastCfg toast;

    /* [lua] */
    char lua_dir[256];               /* module folder; "" = default */
    bool lua_hot_reload;             /* inotify targeted hot-reload (default true) */

    /* [quick_menu] */
    QuickMenuCfg quick_menu;
} Config;

/* One transactional configuration generation: the arena owns every dynamic
 * pointer reachable from cfg. Swapping ConfigArena structs by value is safe
 * (arena blocks are referenced by pointer, never by address of the struct). */
typedef struct {
    Arena arena;
    Config cfg;
} ConfigArena;

void config_arena_init(ConfigArena *ca);
void config_arena_destroy(ConfigArena *ca);

/* Parse + validate `path` into `ca`. On failure `ca` is reset to empty (no
 * allocations remain) and false is returned with `err` filled in. */
bool config_load(ConfigArena *ca, const char *path, char *err, size_t errlen);
bool config_validate(const Config *cfg, char *err, size_t errlen);

/* True when `val` is a valid [notifications] sound value ("none", a built-in
 * preset name, or a file path starting with '/', '~', "./", or "../"). When
 * `allow_empty` is true, "" is also accepted (meaning "inherit sound"). */
bool config_sound_value_valid(const char *val, bool allow_empty);

/* Look up a [pill-NAME] container by its full name (e.g. "pill-clock"). */
const PillCfg *config_find_pill(const Config *cfg, const char *name);

/* Compare two validated configs and return a CONFIG_DIFF_* bitmask. */
unsigned config_diff(const Config *oldcfg, const Config *newcfg);

const char *config_widget_opt(const Config *cfg, const char *type, const char *key);
int  config_widget_int(const Config *cfg, const char *type, const char *key, int dflt);
int  config_widget_opacity(const Config *cfg, const char *type, const char *key, int dflt);
bool config_widget_bool(const Config *cfg, const char *type, const char *key, bool dflt);
const char *config_widget_str(const Config *cfg, const char *type, const char *key, const char *dflt);

/* Look up the option table of widget type `type` (NULL when unknown).
 * Used by lua_widget.c to build the module `opts` table without a fixed
 * option-count cap. */
const WidgetTypeCfg *config_widget_type(const Config *cfg, const char *type);

/* Copy up to `max` key/value pairs of the widget type `type` into the
 * caller-provided arrays. Returns the number written, or -1 when the type
 * is unknown. */
int config_widget_keys(const Config *cfg, const char *type,
                       const char **keys, const char **vals, int max);

/* True when a bar position is vertical ("left" or "right"). */
static inline bool bar_position_is_vertical(const char *pos) {
    return pos && (strcmp(pos, "left") == 0 || strcmp(pos, "right") == 0);
}

/* Effective bar thickness in pixels: horizontal bars use `height`; vertical
 * bars (`left`/`right`) use `width` when specified (> 0), else `height`. */
static inline int bar_cfg_thickness(const BarCfg *b) {
    if (!b) return 32;
    if (bar_position_is_vertical(b->position) && b->width > 0) return b->width;
    return b->height;
}

/* Row height for upright vertical bars (rotate = false): each widget row is
 * `height` pixels tall and `bar_cfg_thickness` pixels wide. */
static inline int bar_upright_row_height(const BarCfg *b) {
    int h = b ? b->height : 32;
    if (h < 8) h = 8;
    if (h > 512) h = 512;
    return h;
}

/* Effective opacity resolution helpers (pure, unit-tested without Wayland).
 * Values are integer percentages 0..100; OPACITY_UNSET (-1) means "inherit". */
static inline int config_bar_opacity(const Config *cfg, const BarCfg *b) {
    if (b && b->opacity >= 0) return b->opacity;
    return cfg ? cfg->opacity : 100;
}

static inline int config_bar_bg_opacity(const Config *cfg, const BarCfg *b) {
    if (b && b->bg_opacity >= 0) return b->bg_opacity;
    return cfg ? cfg->bg_opacity : OPACITY_UNSET;
}

static inline int config_dropdown_opacity(const Config *cfg, const BarCfg *b,
                                          int widget_dd_opacity) {
    if (widget_dd_opacity >= 0) return widget_dd_opacity;
    if (b && b->dropdown_opacity >= 0) return b->dropdown_opacity;
    if (cfg && cfg->dropdown_opacity >= 0) return cfg->dropdown_opacity;
    return cfg ? cfg->opacity : 100;
}

static inline int config_dropdown_bg_opacity(const Config *cfg, const BarCfg *b,
                                             int widget_dd_bg_opacity) {
    if (widget_dd_bg_opacity >= 0) return widget_dd_bg_opacity;
    if (b && b->dropdown_bg_opacity >= 0) return b->dropdown_bg_opacity;
    if (cfg && cfg->dropdown_bg_opacity >= 0) return cfg->dropdown_bg_opacity;
    return cfg ? cfg->bg_opacity : OPACITY_UNSET;
}

static inline int config_quick_menu_opacity(const Config *cfg, const BarCfg *b) {
    if (cfg && cfg->quick_menu.opacity >= 0) return cfg->quick_menu.opacity;
    return config_dropdown_opacity(cfg, b, OPACITY_UNSET);
}

static inline int config_quick_menu_bg_opacity(const Config *cfg, const BarCfg *b) {
    if (cfg && cfg->quick_menu.bg_opacity >= 0) return cfg->quick_menu.bg_opacity;
    return config_dropdown_bg_opacity(cfg, b, OPACITY_UNSET);
}

static inline int config_toast_opacity(const Config *cfg) {
    if (!cfg) return 100;
    return cfg->toast.opacity >= 0 ? cfg->toast.opacity : cfg->opacity;
}

static inline int config_toast_bg_opacity(const Config *cfg) {
    if (!cfg) return OPACITY_UNSET;
    return cfg->toast.bg_opacity >= 0 ? cfg->toast.bg_opacity : cfg->bg_opacity;
}

static inline int config_widget_bg_opacity(const Config *cfg, int widget_bg_opacity) {
    if (widget_bg_opacity >= 0) return widget_bg_opacity;
    return cfg ? cfg->bg_opacity : OPACITY_UNSET;
}

#endif
