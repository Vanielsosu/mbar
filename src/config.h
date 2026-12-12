#ifndef MP_CONFIG_H
#define MP_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

/* Panel-wide configuration loaded from a TOML file. */

typedef struct {
    /* --- general --- */
    char bar_position[16];        /* "top" | "bottom" */
    int  bar_height;              /* px */
    int  bar_opacity;             /* 0..100 */
    char bar_background[32];      /* "#RRGGBBAA" or "0xRRGGBBAA" */
    char bar_foreground[32];
    bool exclusive;               /* reserve space (exclusive zone) */
    int  margin_top, margin_right, margin_bottom, margin_left;
    bool autohide;                /* timer-based auto hide */
    int  hide_delay_ms;           /* delay before hiding when inactive */
    int  show_delay_ms;           /* delay before showing on hover/edge */
    bool hidden_by_default;

    /* --- fonts --- */
    char font_primary[64];        /* main UI font */
    char font_icon[64];           /* icon / glyph font */
    int  font_size;               /* base size in px */

    /* --- tags --- */
    int  tag_count;               /* number of tags to display */
    char tag_mode[16];            /* "index" | "dot" | "both" */
    char tag_active_bg[32];
    char tag_active_fg[32];
    char tag_occupied_bg[32];
    char tag_occupied_fg[32];
    char tag_empty_bg[32];
    char tag_empty_fg[32];
    char tag_urgent_bg[32];
    char tag_urgent_fg[32];
    bool tag_show_count;          /* show client count badge */

    /* --- taskbar --- */
    bool taskbar_enabled;
    char taskbar_active_bg[32];
    char taskbar_active_fg[32];
    char taskbar_inactive_bg[32];
    char taskbar_inactive_fg[32];
    int  taskbar_max_width;       /* max px per window button, 0 = unlimited */

    /* --- tray --- */
    bool tray_enabled;

    /* --- per-monitor overrides --- */
    /* handled as a list of monitor sections */
} Config;

typedef struct {
    char monitor_name[64];        /* regex or exact name, e.g. "^DP-1$" */
    bool has_overrides;
    /* optional per-monitor overrides (empty string = inherit) */
    char bar_height[16];
    char bar_position[16];
    char font_primary[64];
    int  font_size;
    char tag_mode[16];
    bool taskbar_enabled;
    bool autohide;
} MonitorOverride;

#define MAX_MONITOR_OVERRIDES 8

typedef struct {
    Config cfg;
    MonitorOverride monitors[MAX_MONITOR_OVERRIDES];
    int monitor_count;
} ConfigStore;

/* Load config from path. Returns true on success. On parse error, fills err. */
bool config_load(ConfigStore *store, const char *path, char *err, size_t errlen);

/* Get override for a monitor name (exact or regex-ish match on name). */
const MonitorOverride *config_monitor_override(const ConfigStore *store,
                                               const char *monitor_name);

#endif /* MP_CONFIG_H */
