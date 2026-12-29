/* config.c — table-driven TOML-subset parser & validator for mbar, arena-owned.
 *
 * Every dynamic allocation made while parsing (bars, widget lists/options,
 * wallpaper monitor overrides and their strings) lives in the ConfigArena
 * passed to config_load(). Loading is transactional: a parse or validation
 * error resets the arena, so there is no manual cleanup path and a SIGHUP
 * candidate can simply be discarded.
 */

#include "log.h"
#include "config.h"
#include "core/arena.h"

#include <ctype.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARRAY_LEN(a)     (sizeof(a) / sizeof((a)[0]))
#define MEM(T, m)        .off = offsetof(T, m), .size = sizeof(((T *)0)->m)
#define LIST(T, a, n, c) .off = offsetof(T, a), .len_off = offsetof(T, n), .cap_off = offsetof(T, c)

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void __attribute__((format(printf, 3, 4)))
set_err(char *err, size_t errlen, const char *fmt, ...) {
    if (!err || errlen == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static void set_str_n(char *dst, size_t dst_len, const char *src, size_t n) {
    if (!dst || dst_len == 0) return;
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void set_str(char *dst, size_t n, const char *v) {
    if (!v) v = "";
    set_str_n(dst, n, v, strlen(v));
}

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) e--;
    *e = '\0';
    return s;
}

/* Unquote a TOML value into out. Handles "..." with simple escapes and bare
 * tokens (colors, words, numbers). */
static void unquote(const char *raw, char *out, size_t n) {
    out[0] = '\0';
    if (!raw) return;
    while (*raw && isspace((unsigned char)*raw)) raw++;
    size_t i = 0;
    if (*raw == '"' || *raw == '\'') {
        char q = *raw++;
        while (*raw && *raw != q) {
            char c = *raw++;
            if (c == '\\' && q == '"' && *raw) {
                char e = *raw++;
                c = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
            }
            if (i + 1 < n) out[i++] = c;
        }
        out[i] = '\0';
    } else {
        while (*raw && i + 1 < n) out[i++] = *raw++;
        while (i > 0 && isspace((unsigned char)out[i - 1])) i--;
        out[i] = '\0';
    }
}

static bool parse_bool(const char *v) {
    return v && (strcmp(v, "true") == 0 || strcmp(v, "1") == 0 ||
                 strcmp(v, "yes") == 0 || strcmp(v, "on") == 0);
}

static int parse_int(const char *v) { return v ? atoi(v) : 0; }

/* Parse an opacity percentage (0..100, optional trailing '%').
 * Returns -2 for non-numeric or malformed input so config_validate() flags it. */
static int parse_opacity(const char *v) {
    if (!v) return -2;
    while (*v && isspace((unsigned char)*v)) v++;
    if (!*v) return -2;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (end == v) return -2;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end == '%') {
        end++;
        while (*end && isspace((unsigned char)*end)) end++;
    }
    if (*end != '\0') return -2;
    return n < -1000 ? -1000 : n > 1000 ? 1000 : (int)n;
}

static bool opacity_valid(int v, bool allow_unset) {
    return (allow_unset && v == OPACITY_UNSET) || (v >= 0 && v <= 100);
}

/* True when `val` exactly matches one token in pipe-delimited `choices`. */
static bool enum_match(const char *choices, const char *val) {
    if (!choices || !val) return false;
    size_t vlen = strlen(val);
    for (const char *p = choices; *p; ) {
        const char *bar = strchr(p, '|');
        size_t len = bar ? (size_t)(bar - p) : strlen(p);
        if (len == vlen && memcmp(p, val, len) == 0) return true;
        p = bar ? bar + 1 : p + len;
    }
    return false;
}

static void warn_ignored(const char *section, const char *key) {
    log_warn("config: warning: unknown/deprecated key %s.%s ignored\n",
             section, key);
}

/* ------------------------------------------------------------------ */
/* Arena collection helpers                                            */
/* ------------------------------------------------------------------ */

static void *arena_grow_zero(Arena *a, void *old, int *cap,
                             size_t elem, int init_cap) {
    int nc = *cap ? *cap * 2 : init_cap;
    void *na = arena_realloc(a, old, (size_t)(*cap) * elem, (size_t)nc * elem);
    if (!na) return NULL;
    memset((unsigned char *)na + (size_t)(*cap) * elem, 0,
           (size_t)(nc - *cap) * elem);
    *cap = nc;
    return na;
}

static void side_append(Arena *a, char ***arr, int *n, int *cap, const char *item) {
    if (*n >= *cap) {
        char **na = arena_grow_zero(a, *arr, cap, sizeof(char *), 8);
        if (!na) return;
        *arr = na;
    }
    char *s = arena_strdup(a, item);
    if (s) (*arr)[(*n)++] = s;
}

/* Parse a TOML array of strings: ["a", "b", ...] into an arena list.
 * Replaces any previous contents of *arr (old entries are abandoned in arena). */
static void parse_string_array(Arena *a, const char *raw, char ***arr, int *n, int *cap) {
    *n = 0;
    if (!raw) return;
    while (*raw && isspace((unsigned char)*raw)) raw++;
    if (*raw != '[') return;
    raw++;
    while (*raw) {
        while (*raw && (isspace((unsigned char)*raw) || *raw == ',')) raw++;
        if (*raw == ']' || !*raw) break;
        char item[512] = {0};
        unquote(raw, item, sizeof(item));
        side_append(a, arr, n, cap, item);
        if (*raw == '"' || *raw == '\'') {
            char q = *raw++;
            while (*raw && *raw != q) { if (*raw == '\\' && q == '"' && raw[1]) raw++; raw++; }
            if (*raw == q) raw++;
        } else {
            while (*raw && *raw != ',' && *raw != ']') raw++;
        }
    }
}

static BarCfg *bar_slot(Arena *a, Config *cfg, int idx) {
    if (idx < 0) return NULL;
    if (idx >= cfg->nbar) {
        int newn = idx + 1;
        BarCfg *nb = arena_realloc(a, cfg->bars,
                                   (size_t)cfg->nbar * sizeof(BarCfg),
                                   (size_t)newn * sizeof(BarCfg));
        if (!nb) return NULL;
        memset(nb + cfg->nbar, 0, (size_t)(newn - cfg->nbar) * sizeof(BarCfg));
        cfg->bars = nb;
        cfg->nbar = newn;
    }
    return &cfg->bars[idx];
}

static WidgetTypeCfg *widget_slot(Arena *a, Config *cfg, const char *name) {
    for (int i = 0; i < cfg->nwidget_types; i++)
        if (strcmp(cfg->widgets[i].name, name) == 0) return &cfg->widgets[i];
    if (cfg->nwidget_types >= cfg->widget_types_cap) {
        WidgetTypeCfg *nw = arena_grow_zero(a, cfg->widgets, &cfg->widget_types_cap,
                                            sizeof(WidgetTypeCfg), 4);
        if (!nw) return NULL;
        cfg->widgets = nw;
    }
    char *dup = arena_strdup(a, name);
    if (!dup) return NULL;
    WidgetTypeCfg *w = &cfg->widgets[cfg->nwidget_types++];
    w->name = dup;
    return w;
}

static WallpaperMonitorCfg *wallpaper_mon_slot(Arena *a, Config *cfg, const char *name) {
    for (int i = 0; i < cfg->nwallpaper_monitors; i++)
        if (strcmp(cfg->wallpaper_monitors[i].name, name) == 0)
            return &cfg->wallpaper_monitors[i];
    if (cfg->nwallpaper_monitors >= cfg->wallpaper_monitors_cap) {
        WallpaperMonitorCfg *nm = arena_grow_zero(a, cfg->wallpaper_monitors,
                                                  &cfg->wallpaper_monitors_cap,
                                                  sizeof(WallpaperMonitorCfg), 4);
        if (!nm) return NULL;
        cfg->wallpaper_monitors = nm;
    }
    WallpaperMonitorCfg *m = &cfg->wallpaper_monitors[cfg->nwallpaper_monitors++];
    set_str(m->name, sizeof(m->name), name);
    return m;
}

static bool pill_section_name_valid(const char *sec) {
    if (!sec || strncmp(sec, "pill-", 5) != 0) return false;
    size_t len = strlen(sec);
    if (len <= 5 || len >= sizeof(((PillCfg *)0)->name)) return false;
    for (const char *p = sec + 5; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!isalnum(c) && c != '-' && c != '_') return false;
    }
    return true;
}

static bool pill_child_builtin_valid(const char *name) {
    static const char *const builtins[] = {
        "taglist", "taskbar", "tray", "clock", "weather",
        "sysmon", "notifications", "caffeine", "keyboard",
    };
    for (size_t i = 0; i < ARRAY_LEN(builtins); i++)
        if (strcmp(name, builtins[i]) == 0) return true;
    return false;
}

static void widget_put(Arena *a, WidgetTypeCfg *w, const char *key, const char *val) {
    for (int i = 0; i < w->nkeys; i++) {
        if (strcmp(w->keys[i], key) == 0) {
            char *nv = arena_strdup(a, val);
            if (nv) w->vals[i] = nv;
            return;
        }
    }
    if (w->nkeys >= w->cap) {
        int nc = w->cap ? w->cap * 2 : 8;
        size_t ob = (size_t)w->cap * sizeof(char *), nb = (size_t)nc * sizeof(char *);
        char **nk = arena_realloc(a, w->keys, ob, nb);
        if (!nk) return;
        w->keys = nk;
        char **nv = arena_realloc(a, w->vals, ob, nb);
        if (!nv) return;
        w->vals = nv;
        w->cap = nc;
    }
    char *k = arena_strdup(a, key), *v = arena_strdup(a, val);
    if (!k || !v) return;
    w->keys[w->nkeys] = k;
    w->vals[w->nkeys++] = v;
}

/* ------------------------------------------------------------------ */
/* Declarative schema tables                                           */
/* ------------------------------------------------------------------ */

typedef enum { FT_STR, FT_INT, FT_BOOL, FT_OPACITY, FT_STR_LIST, FT_IGNORE } FieldType;

enum {
    FF_NONE          = 0,
    FF_NONEMPTY      = 1u << 0, /* FT_STR: reject empty string */
    FF_MIN           = 1u << 1, /* FT_INT: require v >= min */
    FF_RANGE         = 1u << 2, /* FT_INT: require min <= v <= max */
    FF_ALLOW_ZERO    = 1u << 3, /* FT_INT: allow 0 alongside FF_RANGE */
    FF_CLAMP_SET     = 1u << 4, /* FT_INT: clamp parsed value to min..max */
    FF_ENUM_FALLBACK = 1u << 5, /* FT_STR: warn & fall back to dflt_str on parse */
    FF_REQUIRED      = 1u << 6, /* FT_OPACITY: OPACITY_UNSET is rejected */
    FF_HAS_SET       = 1u << 7, /* set *(bool *)(base + set_off) = true on parse */
};

typedef struct {
    const char *key;
    FieldType   type;
    size_t      off, size, set_off, len_off, cap_off;
    unsigned    flags;
    int         min, max;
    const char *choices;    /* pipe-delimited enum, e.g. "top|bottom|left|right" */
    const char *alias;      /* optional alternate key name */
    const char *dflt_str;   /* FT_STR default (NULL => "") */
    int         dflt_int;   /* FT_INT / FT_BOOL / FT_OPACITY default */
    unsigned    diff_bit;   /* optional CONFIG_DIFF_* override */
} FieldSpec;

static const FieldSpec general_fields[] = {
    { "font",                FT_STR,     MEM(Config, font),                .flags = FF_NONEMPTY, .dflt_str = "JetBrainsMono Nerd Font 12" },
    { "font_icon",           FT_STR,     MEM(Config, font_icon),           .dflt_str = "JetBrainsMono Nerd Font 12" },
    { "icons-path",          FT_STR,     MEM(Config, icons_path),          .alias = "icons_path", .diff_bit = CONFIG_DIFF_THEME },
    { "refresh_interval_ms", FT_INT,     MEM(Config, refresh_interval_ms), .flags = FF_MIN, .min = 100, .dflt_int = 1000 },
    { "autohide",            FT_BOOL,    MEM(Config, autohide) },
    { "hide_delay_ms",       FT_INT,     MEM(Config, hide_delay_ms),       .dflt_int = 600 },
    { "animations",          FT_BOOL,    MEM(Config, animations) },
    { "animation_ms",        FT_INT,     MEM(Config, animation_ms),        .flags = FF_RANGE | FF_CLAMP_SET, .min = 50, .max = 1000, .dflt_int = 150 },
    { "tooltip_delay_ms",    FT_INT,     MEM(Config, tooltip_delay_ms),    .flags = FF_RANGE, .min = 0, .max = 5000, .dflt_int = 400 },
    { "opacity",             FT_OPACITY, MEM(Config, opacity),             .flags = FF_REQUIRED, .dflt_int = 100 },
    { "bg_opacity",          FT_OPACITY, MEM(Config, bg_opacity),          .dflt_int = OPACITY_UNSET },
    { "dropdown_opacity",    FT_OPACITY, MEM(Config, dropdown_opacity),    .dflt_int = OPACITY_UNSET },
    { "dropdown_bg_opacity", FT_OPACITY, MEM(Config, dropdown_bg_opacity), .dflt_int = OPACITY_UNSET },
    { "theme",               FT_STR,     MEM(Config, theme),               .flags = FF_ENUM_FALLBACK,
      .choices = "none|auto|gtk|qt", .dflt_str = "none", .diff_bit = CONFIG_DIFF_THEME },
    { .key = "bars",         .type = FT_IGNORE },
};

static const FieldSpec bar_fields[] = {
    { "output",              FT_STR,      MEM(BarCfg, output) },
    { "height",              FT_INT,      MEM(BarCfg, height),              .flags = FF_RANGE, .min = 8, .max = 512, .dflt_int = 32 },
    { "width",               FT_INT,      MEM(BarCfg, width),               .flags = FF_RANGE | FF_ALLOW_ZERO, .min = 8, .max = 512 },
    { "position",            FT_STR,      MEM(BarCfg, position),            .choices = "top|bottom|left|right", .dflt_str = "top" },
    { "layer",               FT_STR,      MEM(BarCfg, layer),               .choices = "top|bottom|overlay|background", .dflt_str = "top" },
    { "left",                FT_STR_LIST, LIST(BarCfg, left, nleft, left_cap) },
    { "center",              FT_STR_LIST, LIST(BarCfg, center, ncenter, center_cap) },
    { "right",               FT_STR_LIST, LIST(BarCfg, right, nright, right_cap) },
    { "background",          FT_STR,      MEM(BarCfg, background),          .dflt_str = "#201b14e6" },
    { "padding",             FT_INT,      MEM(BarCfg, padding),             .flags = FF_RANGE, .min = 0, .max = 64, .dflt_int = 8 },
    { "spacing",             FT_INT,      MEM(BarCfg, spacing),             .flags = FF_RANGE, .min = 0, .max = 64, .dflt_int = 6 },
    { "exclusive",           FT_BOOL,     MEM(BarCfg, exclusive),           .dflt_int = 1 },
    { "autohide",            FT_BOOL,     MEM(BarCfg, autohide),            .flags = FF_HAS_SET, .set_off = offsetof(BarCfg, autohide_set) },
    { "hover",               FT_BOOL,     MEM(BarCfg, hover),               .flags = FF_HAS_SET, .set_off = offsetof(BarCfg, hover_set), .dflt_int = 1 },
    { "hover_bg",            FT_STR,      MEM(BarCfg, hover_bg),            .dflt_str = "#ffffff12" },
    { "hover_radius",        FT_INT,      MEM(BarCfg, hover_radius),        .flags = FF_RANGE, .min = 0, .max = 64, .dflt_int = 4 },
    { "hover_margin_x",      FT_INT,      MEM(BarCfg, hover_margin_x),      .flags = FF_RANGE, .min = 0, .max = 32 },
    { "hover_margin_y",      FT_INT,      MEM(BarCfg, hover_margin_y),      .flags = FF_RANGE, .min = 0, .max = 32 },
    { "pill_margin_x",       FT_INT,      MEM(BarCfg, pill_margin_x),       .flags = FF_RANGE, .min = 0, .max = 32 },
    { "pill_margin_y",       FT_INT,      MEM(BarCfg, pill_margin_y),       .flags = FF_RANGE, .min = 0, .max = 32 },
    { "border_top",          FT_BOOL,     MEM(BarCfg, border_top) },
    { "border_bottom",       FT_BOOL,     MEM(BarCfg, border_bottom) },
    { "border",              FT_BOOL,     MEM(BarCfg, border) },
    { "border_color",        FT_STR,      MEM(BarCfg, border_color),        .dflt_str = "#ffffff20" },
    { "border_width",        FT_INT,      MEM(BarCfg, border_width),        .flags = FF_RANGE | FF_CLAMP_SET, .min = 1, .max = 8, .dflt_int = 1 },
    { "round",               FT_INT,      MEM(BarCfg, round),               .flags = FF_RANGE, .min = 0, .max = 64, .alias = "radius" },
    { "margin",              FT_INT,      MEM(BarCfg, margin),              .flags = FF_RANGE | FF_HAS_SET, .set_off = offsetof(BarCfg, margin_set),   .min = 0, .max = 256 },
    { "margin_x",            FT_INT,      MEM(BarCfg, margin_x),            .flags = FF_RANGE | FF_HAS_SET, .set_off = offsetof(BarCfg, margin_x_set), .min = 0, .max = 256 },
    { "margin_y",            FT_INT,      MEM(BarCfg, margin_y),            .flags = FF_RANGE | FF_HAS_SET, .set_off = offsetof(BarCfg, margin_y_set), .min = 0, .max = 256 },
    { "rotate",              FT_BOOL,     MEM(BarCfg, rotate),              .dflt_int = 1 },
    { "opacity",             FT_OPACITY,  MEM(BarCfg, opacity),             .dflt_int = OPACITY_UNSET },
    { "bg_opacity",          FT_OPACITY,  MEM(BarCfg, bg_opacity),          .dflt_int = OPACITY_UNSET },
    { "dropdown_opacity",    FT_OPACITY,  MEM(BarCfg, dropdown_opacity),    .dflt_int = OPACITY_UNSET },
    { "dropdown_bg_opacity", FT_OPACITY,  MEM(BarCfg, dropdown_bg_opacity), .dflt_int = OPACITY_UNSET },
};

static const FieldSpec pill_fields[] = {
    { "widgets",      FT_STR_LIST, LIST(PillCfg, widgets, nwidgets, widgets_cap) },
    { "background",   FT_STR,      MEM(PillCfg, background),   .alias = "bg" },
    { "bg_opacity",   FT_OPACITY,  MEM(PillCfg, bg_opacity),   .dflt_int = OPACITY_UNSET },
    { "opacity",      FT_OPACITY,  MEM(PillCfg, opacity),      .dflt_int = OPACITY_UNSET },
    { "round",        FT_INT,      MEM(PillCfg, round),        .flags = FF_RANGE, .min = 0, .max = 64, .alias = "radius" },
    { "padding",      FT_INT,      MEM(PillCfg, padding),      .flags = FF_RANGE, .min = 0, .max = 64, .dflt_int = 8 },
    { "spacing",      FT_INT,      MEM(PillCfg, spacing),      .flags = FF_RANGE, .min = 0, .max = 64, .dflt_int = 6 },
    { "margin",       FT_INT,      MEM(PillCfg, margin),       .flags = FF_RANGE | FF_HAS_SET, .set_off = offsetof(PillCfg, margin_set),   .min = 0, .max = 64 },
    { "margin_x",     FT_INT,      MEM(PillCfg, margin_x),     .flags = FF_RANGE | FF_HAS_SET, .set_off = offsetof(PillCfg, margin_x_set), .min = 0, .max = 64 },
    { "margin_y",     FT_INT,      MEM(PillCfg, margin_y),     .flags = FF_RANGE | FF_HAS_SET, .set_off = offsetof(PillCfg, margin_y_set), .min = 0, .max = 64 },
    { "border_color", FT_STR,      MEM(PillCfg, border_color), .dflt_str = "#ffffff20" },
    { "border_width", FT_INT,      MEM(PillCfg, border_width), .flags = FF_RANGE, .min = 0, .max = 8 },
};

static void schema_defaults(void *obj, const FieldSpec *specs, size_t nspecs);

static PillCfg *pill_slot(Arena *a, Config *cfg, const char *name) {
    for (int i = 0; i < cfg->npills; i++)
        if (strcmp(cfg->pills[i].name, name) == 0) return &cfg->pills[i];
    if (cfg->npills >= cfg->pills_cap) {
        PillCfg *np = arena_grow_zero(a, cfg->pills, &cfg->pills_cap,
                                      sizeof(PillCfg), 4);
        if (!np) return NULL;
        cfg->pills = np;
    }
    PillCfg *p = &cfg->pills[cfg->npills++];
    schema_defaults(p, pill_fields, ARRAY_LEN(pill_fields));
    set_str(p->name, sizeof(p->name), name);
    return p;
}

static const FieldSpec wallpaper_fields[] = {
    { "enabled",      FT_BOOL, MEM(WallpaperCfg, enabled) },
    { "folder",       FT_STR,  MEM(WallpaperCfg, folder) },
    { "interval_sec", FT_INT,  MEM(WallpaperCfg, interval_sec), .dflt_int = 300 },
    { "effect",       FT_STR,  MEM(WallpaperCfg, effect),       .choices = "fade|slide-left|slide-up|wipe|none", .dflt_str = "fade" },
    { "mode",         FT_STR,  MEM(WallpaperCfg, mode),         .choices = "fill|fit|stretch", .dflt_str = "fill" },
    { "order",        FT_STR,  MEM(WallpaperCfg, order),        .choices = "shuffle|sequential", .dflt_str = "shuffle" },
    { "animation_ms",     FT_INT,  MEM(WallpaperCfg, animation_ms),     .flags = FF_RANGE, .min = 0, .max = 10000, .dflt_int = 600 },
    { "drag-n-drop-icon", FT_STR,  MEM(WallpaperCfg, drag_n_drop_icon), .alias = "drag_n_drop_icon" },
};

static const FieldSpec wallpaper_mon_fields[] = {
    { "enabled",      FT_BOOL, MEM(WallpaperMonitorCfg, enabled),      .flags = FF_HAS_SET, .set_off = offsetof(WallpaperMonitorCfg, enabled_set) },
    { "folder",       FT_STR,  MEM(WallpaperMonitorCfg, folder),       .flags = FF_HAS_SET, .set_off = offsetof(WallpaperMonitorCfg, folder_set) },
    { "interval_sec", FT_INT,  MEM(WallpaperMonitorCfg, interval_sec), .flags = FF_HAS_SET, .set_off = offsetof(WallpaperMonitorCfg, interval_sec_set) },
    { "effect",       FT_STR,  MEM(WallpaperMonitorCfg, effect),       .flags = FF_HAS_SET, .set_off = offsetof(WallpaperMonitorCfg, effect_set),
      .choices = "fade|slide-left|slide-up|wipe|none" },
    { "animation_ms", FT_INT,  MEM(WallpaperMonitorCfg, animation_ms), .flags = FF_HAS_SET | FF_RANGE, .set_off = offsetof(WallpaperMonitorCfg, animation_ms_set),
      .min = 0, .max = 10000 },
    { "order",        FT_STR,  MEM(WallpaperMonitorCfg, order),        .flags = FF_HAS_SET, .set_off = offsetof(WallpaperMonitorCfg, order_set),
      .choices = "shuffle|sequential" },
    { "mode",             FT_STR,  MEM(WallpaperMonitorCfg, mode),             .flags = FF_HAS_SET, .set_off = offsetof(WallpaperMonitorCfg, mode_set),
      .choices = "fill|fit|stretch" },
    { "drag-n-drop-icon", FT_STR,  MEM(WallpaperMonitorCfg, drag_n_drop_icon), .alias = "drag_n_drop_icon",
      .flags = FF_HAS_SET, .set_off = offsetof(WallpaperMonitorCfg, drag_n_drop_icon_set) },
};

static const FieldSpec notifications_fields[] = {
    { "enabled",             FT_BOOL, MEM(NotificationCfg, enabled),             .dflt_int = 1 },
    { "history",             FT_INT,  MEM(NotificationCfg, history),             .flags = FF_RANGE, .min = 1, .max = 128,   .dflt_int = 100 },
    { "max_items",           FT_INT,  MEM(NotificationCfg, max_items),           .flags = FF_RANGE, .min = 1, .max = 32,    .dflt_int = 10 },
    { "icon",                FT_STR,  MEM(NotificationCfg, icon),                .dflt_str = "bell" },
    { "sound",               FT_STR,  MEM(NotificationCfg, sound),               .dflt_str = "none" },
    { "sound_low",           FT_STR,  MEM(NotificationCfg, sound_low) },
    { "sound_normal",        FT_STR,  MEM(NotificationCfg, sound_normal) },
    { "sound_critical",      FT_STR,  MEM(NotificationCfg, sound_critical) },
    { "sound_cmd",           FT_STR,  MEM(NotificationCfg, sound_cmd) },
    { "sound_volume",        FT_INT,  MEM(NotificationCfg, sound_volume),        .flags = FF_RANGE, .min = 0, .max = 100,   .dflt_int = 100 },
    { "sound_cooldown_ms",   FT_INT,  MEM(NotificationCfg, sound_cooldown_ms),   .flags = FF_RANGE, .min = 0, .max = 10000, .dflt_int = 250 },
    { "respect_sound_hints", FT_BOOL, MEM(NotificationCfg, respect_sound_hints), .dflt_int = 1 },
};

static const FieldSpec toast_fields[] = {
    { "enabled",     FT_BOOL,    MEM(ToastCfg, enabled),     .dflt_int = 1 },
    { "position",    FT_STR,     MEM(ToastCfg, position),
      .choices = "top-left|top-center|top-right|bottom-left|bottom-center|bottom-right",
      .dflt_str = "top-right" },
    { "monitor",     FT_STR,     MEM(ToastCfg, monitor) },
    { "margin",      FT_INT,     MEM(ToastCfg, margin),      .flags = FF_RANGE, .min = 0,   .max = 128, .dflt_int = 8 },
    { "width",       FT_INT,     MEM(ToastCfg, width),       .flags = FF_RANGE, .min = 160, .max = 800, .dflt_int = 360 },
    { "max_visible", FT_INT,     MEM(ToastCfg, max_visible), .flags = FF_RANGE, .min = 1,   .max = 8,   .dflt_int = 4 },
    { "opacity",     FT_OPACITY, MEM(ToastCfg, opacity),     .dflt_int = OPACITY_UNSET },
    { "bg_opacity",  FT_OPACITY, MEM(ToastCfg, bg_opacity),  .dflt_int = OPACITY_UNSET },
};

static const FieldSpec lua_fields[] = {
    { "dir",        FT_STR,  MEM(Config, lua_dir) },
    { "hot_reload", FT_BOOL, MEM(Config, lua_hot_reload), .dflt_int = 1 },
};

static const FieldSpec quick_menu_fields[] = {
    { "items",      FT_STR_LIST, LIST(QuickMenuCfg, items, nitems, items_cap) },
    { "opacity",    FT_OPACITY,  MEM(QuickMenuCfg, opacity),    .dflt_int = OPACITY_UNSET },
    { "bg_opacity", FT_OPACITY,  MEM(QuickMenuCfg, bg_opacity), .dflt_int = OPACITY_UNSET },
};

typedef struct {
    const char      *name;
    size_t           off;
    const FieldSpec *fields;
    size_t           nfields;
    unsigned         diff_bit;
    bool             validate;
} SectionSpec;

static const SectionSpec core_sections[] = {
    { "general",       0,                               general_fields,       ARRAY_LEN(general_fields),       CONFIG_DIFF_GENERAL,       true  },
    { "wallpaper",     offsetof(Config, wallpaper),     wallpaper_fields,     ARRAY_LEN(wallpaper_fields),     CONFIG_DIFF_WALLPAPER,     true  },
    { "toast",         offsetof(Config, toast),         toast_fields,         ARRAY_LEN(toast_fields),         CONFIG_DIFF_TOAST,         true  },
    { "quick_menu",    offsetof(Config, quick_menu),    quick_menu_fields,    ARRAY_LEN(quick_menu_fields),    CONFIG_DIFF_QUICK_MENU,    true  },
    { "notifications", offsetof(Config, notifications), notifications_fields, ARRAY_LEN(notifications_fields), CONFIG_DIFF_NOTIFICATIONS, true  },
    { "lua",           0,                               lua_fields,           ARRAY_LEN(lua_fields),           CONFIG_DIFF_LUA,           false },
};

/* ------------------------------------------------------------------ */
/* Generic schema engine (defaults / set / validate / diff)            */
/* ------------------------------------------------------------------ */

static void schema_defaults(void *obj, const FieldSpec *specs, size_t nspecs) {
    unsigned char *base = obj;
    for (size_t i = 0; i < nspecs; i++) {
        const FieldSpec *f = &specs[i];
        void *p = base + f->off;
        if (f->type == FT_STR && f->dflt_str) set_str((char *)p, f->size, f->dflt_str);
        else if (f->type == FT_INT || f->type == FT_OPACITY) *(int *)p = f->dflt_int;
        else if (f->type == FT_BOOL) *(bool *)p = (f->dflt_int != 0);
    }
}

static void schema_set(Arena *a, void *obj, const FieldSpec *specs, size_t nspecs,
                       const char *sec, const char *key, const char *val) {
    unsigned char *base = obj;
    for (size_t i = 0; i < nspecs; i++) {
        const FieldSpec *f = &specs[i];
        if (strcmp(key, f->key) != 0 && (!f->alias || strcmp(key, f->alias) != 0))
            continue;
        void *p = base + f->off;
        switch (f->type) {
        case FT_IGNORE: return;
        case FT_STR:
            if ((f->flags & FF_ENUM_FALLBACK) && !enum_match(f->choices, val)) {
                log_warn("config: warning: [%s] %s must be %s, using %s\n",
                         sec, f->key, f->choices, f->dflt_str);
                set_str((char *)p, f->size, f->dflt_str);
            } else {
                set_str((char *)p, f->size, val);
            }
            break;
        case FT_INT: {
            int v = parse_int(val);
            if (f->flags & FF_CLAMP_SET)
                v = v < f->min ? f->min : v > f->max ? f->max : v;
            *(int *)p = v;
            break;
        }
        case FT_BOOL:    *(bool *)p = parse_bool(val); break;
        case FT_OPACITY: *(int *)p = parse_opacity(val); break;
        case FT_STR_LIST:
            parse_string_array(a, val, (char ***)p,
                               (int *)(void *)(base + f->len_off),
                               (int *)(void *)(base + f->cap_off));
            break;
        }
        if (f->flags & FF_HAS_SET)
            *(bool *)(void *)(base + f->set_off) = true;
        return;
    }
    warn_ignored(sec, key);
}

static bool schema_validate(const void *obj, const FieldSpec *specs, size_t nspecs,
                            const char *sec, char *err, size_t errlen) {
    const unsigned char *base = obj;
    for (size_t i = 0; i < nspecs; i++) {
        const FieldSpec *f = &specs[i];
        if ((f->flags & FF_HAS_SET) &&
            !*(const bool *)(const void *)(base + f->set_off))
            continue;
        const void *p = base + f->off;
        if (f->type == FT_STR) {
            const char *s = (const char *)p;
            if ((f->flags & FF_NONEMPTY) && !s[0]) {
                set_err(err, errlen, "[%s] %s must not be empty", sec, f->key);
                return false;
            }
            if (f->choices && !(f->flags & FF_ENUM_FALLBACK) && !enum_match(f->choices, s)) {
                set_err(err, errlen, "[%s] %s must be %s", sec, f->key, f->choices);
                return false;
            }
        } else if (f->type == FT_INT) {
            int v = *(const int *)p;
            if ((f->flags & FF_RANGE) &&
                !((f->flags & FF_ALLOW_ZERO) && v == 0) &&
                (v < f->min || v > f->max)) {
                set_err(err, errlen, "[%s] %s must be %d..%d", sec, f->key, f->min, f->max);
                return false;
            }
            if ((f->flags & FF_MIN) && v < f->min) {
                set_err(err, errlen, "[%s] %s must be >= %d", sec, f->key, f->min);
                return false;
            }
        } else if (f->type == FT_OPACITY &&
                   !opacity_valid(*(const int *)p, !(f->flags & FF_REQUIRED))) {
            set_err(err, errlen, "[%s] %s must be 0..100", sec, f->key);
            return false;
        }
    }
    return true;
}

static bool list_diff(char *const *a, int na, char *const *b, int nb) {
    if (na != nb) return true;
    for (int i = 0; i < na; i++)
        if (strcmp(a[i] ? a[i] : "", b[i] ? b[i] : "") != 0) return true;
    return false;
}

static unsigned schema_diff(const void *a, const void *b, const FieldSpec *specs,
                            size_t nspecs, unsigned default_bit) {
    const unsigned char *ba = a, *bb = b;
    unsigned d = CONFIG_DIFF_NONE;
    for (size_t i = 0; i < nspecs; i++) {
        const FieldSpec *f = &specs[i];
        if (f->type == FT_IGNORE) continue;
        unsigned bit = f->diff_bit ? f->diff_bit : default_bit;
        if (d & bit) continue;
        const void *pa = ba + f->off, *pb = bb + f->off;
        bool changed = (f->flags & FF_HAS_SET) &&
            (*(const bool *)(const void *)(ba + f->set_off) !=
             *(const bool *)(const void *)(bb + f->set_off));
        if (!changed) {
            switch (f->type) {
            case FT_STR:      changed = strcmp((const char *)pa, (const char *)pb) != 0; break;
            case FT_INT:
            case FT_OPACITY:  changed = *(const int *)pa != *(const int *)pb; break;
            case FT_BOOL:     changed = *(const bool *)pa != *(const bool *)pb; break;
            case FT_STR_LIST:
                changed = list_diff(*(char **const *)pa,
                                    *(const int *)(const void *)(ba + f->len_off),
                                    *(char **const *)pb,
                                    *(const int *)(const void *)(bb + f->len_off));
                break;
            case FT_IGNORE:   break;
            }
        }
        if (changed) d |= bit;
    }
    return d;
}

/* ------------------------------------------------------------------ */
/* Quick-menu item parsing                                             */
/* ------------------------------------------------------------------ */

int quick_menu_parse_item(const char *raw, char *label, size_t label_len,
                          char *cmd, size_t cmd_len) {
    if (label && label_len > 0) label[0] = '\0';
    if (cmd && cmd_len > 0) cmd[0] = '\0';
    if (!raw) return QUICK_MENU_ITEM_INVALID;

    const char *s = raw;
    while (*s && isspace((unsigned char)*s)) s++;
    const char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    if (s == end) return QUICK_MENU_ITEM_INVALID;
    if ((size_t)(end - s) == 3 && memcmp(s, "---", 3) == 0)
        return QUICK_MENU_ITEM_SEP;

    const char *eq = memchr(s, '=', (size_t)(end - s));
    if (!eq) return QUICK_MENU_ITEM_INVALID;
    const char *l_end = eq, *c_start = eq + 1;
    while (l_end > s && isspace((unsigned char)l_end[-1])) l_end--;
    while (c_start < end && isspace((unsigned char)*c_start)) c_start++;
    if (s == l_end || c_start == end) return QUICK_MENU_ITEM_INVALID;

    set_str_n(label, label_len, s, (size_t)(l_end - s));
    set_str_n(cmd, cmd_len, c_start, (size_t)(end - c_start));
    return QUICK_MENU_ITEM_CMD;
}

/* ------------------------------------------------------------------ */
/* Arena lifecycle, defaults & load                                    */
/* ------------------------------------------------------------------ */

void config_arena_init(ConfigArena *ca) {
    if (!ca) return;
    memset(ca, 0, sizeof(*ca));
    arena_init(&ca->arena);
}

void config_arena_destroy(ConfigArena *ca) {
    if (!ca) return;
    arena_destroy(&ca->arena);
    memset(ca, 0, sizeof(*ca));
}

static void config_arena_reset(ConfigArena *ca) {
    config_arena_destroy(ca);
    arena_init(&ca->arena);
}

static void bar_defaults(BarCfg *b) {
    memset(b, 0, sizeof(*b));
    schema_defaults(b, bar_fields, ARRAY_LEN(bar_fields));
}

static void config_defaults(Config *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    for (size_t i = 0; i < ARRAY_LEN(core_sections); i++)
        schema_defaults((unsigned char *)cfg + core_sections[i].off,
                        core_sections[i].fields, core_sections[i].nfields);
}

bool config_load(ConfigArena *ca, const char *path, char *err, size_t errlen) {
    if (!ca || !path) {
        set_err(err, errlen, "invalid config path");
        return false;
    }
    config_arena_reset(ca);
    Arena *a = &ca->arena;
    Config *cfg = &ca->cfg;
    config_defaults(cfg);

    FILE *f = fopen(path, "r");
    if (!f) {
        set_err(err, errlen, "cannot open config file: %s", path);
        return false;
    }

    char sec[160] = "general", line[2048];
    int lineno = 0;

    while (fgets(line, sizeof(line), f)) {
        lineno++;
        char quote = 0;
        for (char *p = line; *p; p++) {
            if (quote == '"' && *p == '\\' && p[1]) { p++; continue; }
            if (!quote && (*p == '"' || *p == '\'')) quote = *p;
            else if (quote && *p == quote) quote = 0;
            else if (*p == '#' && !quote) { *p = '\0'; break; }
        }
        char *s = trim(line);
        if (!*s) continue;

        if (*s == '[') {
            char *end = strchr(s, ']');
            if (!end) { set_err(err, errlen, "line %d: missing ']'", lineno); goto fail; }
            *end = '\0';
            set_str(sec, sizeof(sec), trim(s + 1));
            if (strncmp(sec, "pill-", 5) == 0) {
                if (!pill_section_name_valid(sec)) {
                    log_warn("config: warning: line %d: invalid pill section [%s]\n",
                             lineno, sec);
                    set_err(err, errlen, "line %d: invalid pill section [%s]",
                            lineno, sec);
                    goto fail;
                }
                if (!pill_slot(a, cfg, sec)) {
                    set_err(err, errlen, "line %d: out of memory", lineno);
                    goto fail;
                }
            }
            continue;
        }

        char *eq = strchr(s, '=');
        if (!eq) { set_err(err, errlen, "line %d: expected key = value", lineno); goto fail; }
        *eq = '\0';
        char *key = trim(s);
        if (!*key) { set_err(err, errlen, "line %d: empty key", lineno); goto fail; }
        char vbuf[2048];
        unquote(trim(eq + 1), vbuf, sizeof(vbuf));

        if (strncmp(sec, "bar-", 4) == 0) {
            char *end = NULL;
            long idx = strtol(sec + 4, &end, 10);
            if (end == sec + 4 || *end != '\0' || idx < 1 || idx > 64) {
                set_err(err, errlen, "line %d: invalid bar section [%s]", lineno, sec);
                goto fail;
            }
            BarCfg *b = bar_slot(a, cfg, (int)idx - 1);
            if (!b) { set_err(err, errlen, "line %d: out of memory", lineno); goto fail; }
            if (b->height == 0 && b->position[0] == '\0') bar_defaults(b);
            schema_set(a, b, bar_fields, ARRAY_LEN(bar_fields), sec, key, vbuf);
        } else if (strncmp(sec, "pill-", 5) == 0) {
            PillCfg *p = pill_slot(a, cfg, sec);
            if (!p) { set_err(err, errlen, "line %d: out of memory", lineno); goto fail; }
            schema_set(a, p, pill_fields, ARRAY_LEN(pill_fields), sec, key, vbuf);
        } else if (strncmp(sec, "widget.", 7) == 0) {
            WidgetTypeCfg *w = widget_slot(a, cfg, sec + 7);
            if (!w) { set_err(err, errlen, "line %d: out of memory", lineno); goto fail; }
            widget_put(a, w, key, vbuf);
        } else if (strncmp(sec, "wallpaper.", 10) == 0) {
            WallpaperMonitorCfg *m = wallpaper_mon_slot(a, cfg, sec + 10);
            if (!m) { set_err(err, errlen, "line %d: out of memory", lineno); goto fail; }
            schema_set(a, m, wallpaper_mon_fields, ARRAY_LEN(wallpaper_mon_fields),
                       sec, key, vbuf);
        } else {
            bool matched = false;
            for (size_t i = 0; i < ARRAY_LEN(core_sections); i++) {
                if (strcmp(sec, core_sections[i].name) == 0) {
                    schema_set(a, (unsigned char *)cfg + core_sections[i].off,
                               core_sections[i].fields, core_sections[i].nfields,
                               sec, key, vbuf);
                    matched = true;
                    break;
                }
            }
            if (!matched) warn_ignored(sec, key);
        }
    }

    fclose(f);
    f = NULL;

    /* Resolve default Lua module dir when [lua] dir is unset. */
    if (cfg->lua_dir[0] == '\0') {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = getenv("HOME");
        if (xdg && xdg[0])
            snprintf(cfg->lua_dir, sizeof(cfg->lua_dir), "%s/mbar/widgets", xdg);
        else if (home && home[0])
            snprintf(cfg->lua_dir, sizeof(cfg->lua_dir), "%s/.config/mbar/widgets", home);
    }

    /* Materialise bar defaults and fallback layout when unconfigured. */
    if (cfg->nbar == 0 && !bar_slot(a, cfg, 0)) {
        set_err(err, errlen, "out of memory");
        goto fail;
    }
    for (int i = 0; i < cfg->nbar; i++) {
        BarCfg *b = &cfg->bars[i];
        if (b->height == 0 && b->position[0] == '\0')
            bar_defaults(b);
        if (b->margin_set) {
            if (!b->margin_x_set) b->margin_x = b->margin;
            if (!b->margin_y_set) b->margin_y = b->margin;
        }
    }
    for (int i = 0; i < cfg->npills; i++) {
        PillCfg *p = &cfg->pills[i];
        if (p->margin_set) {
            if (!p->margin_x_set) p->margin_x = p->margin;
            if (!p->margin_y_set) p->margin_y = p->margin;
        }
    }
    if (cfg->nbar >= 1 && cfg->bars[0].height != 0 &&
        cfg->bars[0].nleft == 0 && cfg->bars[0].ncenter == 0 &&
        cfg->bars[0].nright == 0) {
        static const char *const def_right[] = { "clock", "sysmon", "tray" };
        BarCfg *b = &cfg->bars[0];
        side_append(a, &b->left, &b->nleft, &b->left_cap, "taglist");
        side_append(a, &b->center, &b->ncenter, &b->center_cap, "taskbar");
        for (size_t i = 0; i < ARRAY_LEN(def_right); i++)
            side_append(a, &b->right, &b->nright, &b->right_cap, def_right[i]);
    }

    if (!config_validate(cfg, err, errlen)) goto fail;
    return true;

fail:
    if (f) fclose(f);
    config_arena_reset(ca);
    return false;
}

/* ------------------------------------------------------------------ */
/* Validation & hot-reload diff                                        */
/* ------------------------------------------------------------------ */

bool config_sound_value_valid(const char *val, bool allow_empty) {
    if (!val) return false;
    if (val[0] == '\0') return allow_empty;
    for (const unsigned char *p = (const unsigned char *)val; *p; p++)
        if (*p < 0x20 || *p == 0x7f) return false;
    if (enum_match("none|default|pop|chime|bell|alert", val)) return true;
    if (val[0] == '/') return val[1] != '\0';
    if (val[0] == '~') return val[1] == '/' && val[2] != '\0';
    if (strncmp(val, "./", 2) == 0) return val[2] != '\0';
    if (strncmp(val, "../", 3) == 0) return val[3] != '\0';
    return false;
}

const PillCfg *config_find_pill(const Config *cfg, const char *name) {
    if (!cfg || !name || !name[0]) return NULL;
    for (int i = 0; i < cfg->npills; i++)
        if (strcmp(cfg->pills[i].name, name) == 0) return &cfg->pills[i];
    return NULL;
}

static bool validate_bar_pills(const Config *cfg, const char *sec,
                               char *const *list, int n,
                               char *err, size_t errlen) {
    for (int j = 0; j < n; j++) {
        const char *name = list[j];
        if (name && strncmp(name, "pill-", 5) == 0 && !config_find_pill(cfg, name)) {
            set_err(err, errlen, "[%s] unknown pill '%s'", sec, name);
            return false;
        }
    }
    return true;
}

bool config_validate(const Config *cfg, char *err, size_t errlen) {
    if (!cfg) { set_err(err, errlen, "invalid config"); return false; }
    if (!schema_validate(cfg, general_fields, ARRAY_LEN(general_fields),
                         "general", err, errlen))
        return false;
    if (cfg->nbar < 1) {
        set_err(err, errlen, "need at least 1 bar, got %d", cfg->nbar);
        return false;
    }
    for (int i = 0; i < cfg->npills; i++) {
        const PillCfg *p = &cfg->pills[i];
        if (!pill_section_name_valid(p->name)) {
            set_err(err, errlen, "invalid pill name '%s'", p->name);
            return false;
        }
        if (!schema_validate(p, pill_fields, ARRAY_LEN(pill_fields),
                             p->name, err, errlen))
            return false;
        if (p->nwidgets <= 0) {
            set_err(err, errlen, "[%s] widgets must not be empty", p->name);
            return false;
        }
        for (int j = 0; j < p->nwidgets; j++) {
            const char *ch = p->widgets[j];
            if (!ch || !ch[0]) {
                set_err(err, errlen, "[%s] widgets[%d] must not be empty",
                        p->name, j);
                return false;
            }
            if (strncmp(ch, "pill-", 5) == 0) {
                set_err(err, errlen, "[%s] cannot nest pill '%s'", p->name, ch);
                return false;
            }
            if (strncmp(ch, "lua:", 4) == 0) {
                if (!ch[4]) {
                    set_err(err, errlen, "[%s] invalid lua widget '%s'",
                            p->name, ch);
                    return false;
                }
            } else if (!pill_child_builtin_valid(ch)) {
                set_err(err, errlen, "[%s] unknown widget '%s'", p->name, ch);
                return false;
            }
        }
    }
    for (int i = 0; i < cfg->nbar; i++) {
        char sec[24];
        snprintf(sec, sizeof(sec), "bar-%d", i + 1);
        const BarCfg *b = &cfg->bars[i];
        if (!schema_validate(b, bar_fields, ARRAY_LEN(bar_fields),
                             sec, err, errlen))
            return false;
        if (!validate_bar_pills(cfg, sec, b->left, b->nleft, err, errlen) ||
            !validate_bar_pills(cfg, sec, b->center, b->ncenter, err, errlen) ||
            !validate_bar_pills(cfg, sec, b->right, b->nright, err, errlen))
            return false;
    }
    for (int i = 0; i < cfg->nwallpaper_monitors; i++) {
        char sec[96];
        snprintf(sec, sizeof(sec), "wallpaper.%s", cfg->wallpaper_monitors[i].name);
        if (!schema_validate(&cfg->wallpaper_monitors[i], wallpaper_mon_fields,
                             ARRAY_LEN(wallpaper_mon_fields), sec, err, errlen))
            return false;
    }
    for (size_t i = 1; i < ARRAY_LEN(core_sections); i++) {
        const SectionSpec *s = &core_sections[i];
        if (s->validate &&
            !schema_validate((const unsigned char *)cfg + s->off,
                             s->fields, s->nfields, s->name, err, errlen))
            return false;
    }
    if (!config_sound_value_valid(cfg->notifications.sound, false)) {
        set_err(err, errlen,
                "[notifications] sound must be none, default|pop|chime|bell|alert, or a file path");
        return false;
    }
    if (!config_sound_value_valid(cfg->notifications.sound_low, true)) {
        set_err(err, errlen,
                "[notifications] sound_low must be empty, none, default|pop|chime|bell|alert, or a file path");
        return false;
    }
    if (!config_sound_value_valid(cfg->notifications.sound_normal, true)) {
        set_err(err, errlen,
                "[notifications] sound_normal must be empty, none, default|pop|chime|bell|alert, or a file path");
        return false;
    }
    if (!config_sound_value_valid(cfg->notifications.sound_critical, true)) {
        set_err(err, errlen,
                "[notifications] sound_critical must be empty, none, default|pop|chime|bell|alert, or a file path");
        return false;
    }
    return true;
}

static bool widgets_diff(const Config *a, const Config *b) {
    if (a->nwidget_types != b->nwidget_types) return true;
    for (int i = 0; i < a->nwidget_types; i++) {
        const WidgetTypeCfg *wa = &a->widgets[i], *wb = &b->widgets[i];
        if (strcmp(wa->name, wb->name) != 0 || wa->nkeys != wb->nkeys) return true;
        for (int j = 0; j < wa->nkeys; j++)
            if (strcmp(wa->keys[j], wb->keys[j]) != 0 ||
                strcmp(wa->vals[j], wb->vals[j]) != 0)
                return true;
    }
    return false;
}

unsigned config_diff(const Config *oldcfg, const Config *newcfg) {
    if (!oldcfg || !newcfg) return 0xffffffffu;
    unsigned d = CONFIG_DIFF_NONE;

    for (size_t i = 0; i < ARRAY_LEN(core_sections); i++) {
        const SectionSpec *s = &core_sections[i];
        d |= schema_diff((const unsigned char *)oldcfg + s->off,
                         (const unsigned char *)newcfg + s->off,
                         s->fields, s->nfields, s->diff_bit);
    }
    if (oldcfg->nbar != newcfg->nbar) {
        d |= CONFIG_DIFF_BARS;
    } else {
        for (int i = 0; i < oldcfg->nbar && !(d & CONFIG_DIFF_BARS); i++)
            d |= schema_diff(&oldcfg->bars[i], &newcfg->bars[i],
                             bar_fields, ARRAY_LEN(bar_fields), CONFIG_DIFF_BARS);
        if (!(d & CONFIG_DIFF_BARS) && widgets_diff(oldcfg, newcfg))
            d |= CONFIG_DIFF_BARS;
    }
    if (!(d & CONFIG_DIFF_BARS)) {
        if (oldcfg->npills != newcfg->npills) {
            d |= CONFIG_DIFF_BARS;
        } else {
            for (int i = 0; i < oldcfg->npills; i++) {
                const PillCfg *a = &oldcfg->pills[i];
                const PillCfg *b = &newcfg->pills[i];
                if (strcmp(a->name, b->name) != 0 ||
                    schema_diff(a, b, pill_fields, ARRAY_LEN(pill_fields),
                                CONFIG_DIFF_BARS)) {
                    d |= CONFIG_DIFF_BARS;
                    break;
                }
            }
        }
    }
    if (!(d & CONFIG_DIFF_WALLPAPER)) {
        if (oldcfg->nwallpaper_monitors != newcfg->nwallpaper_monitors) {
            d |= CONFIG_DIFF_WALLPAPER;
        } else {
            for (int i = 0; i < oldcfg->nwallpaper_monitors; i++) {
                const WallpaperMonitorCfg *a = &oldcfg->wallpaper_monitors[i];
                const WallpaperMonitorCfg *b = &newcfg->wallpaper_monitors[i];
                if (strcmp(a->name, b->name) != 0 ||
                    schema_diff(a, b, wallpaper_mon_fields,
                                ARRAY_LEN(wallpaper_mon_fields), CONFIG_DIFF_WALLPAPER)) {
                    d |= CONFIG_DIFF_WALLPAPER;
                    break;
                }
            }
        }
    }
    return d;
}

/* ------------------------------------------------------------------ */
/* Widget option lookup                                                */
/* ------------------------------------------------------------------ */

const WidgetTypeCfg *config_widget_type(const Config *cfg, const char *type) {
    if (!cfg || !type) return NULL;
    for (int i = 0; i < cfg->nwidget_types; i++)
        if (strcmp(cfg->widgets[i].name, type) == 0) return &cfg->widgets[i];
    return NULL;
}

const char *config_widget_opt(const Config *cfg, const char *type, const char *key) {
    const WidgetTypeCfg *w = key ? config_widget_type(cfg, type) : NULL;
    if (!w) return NULL;
    for (int j = 0; j < w->nkeys; j++)
        if (strcmp(w->keys[j], key) == 0) return w->vals[j];
    return NULL;
}

int config_widget_int(const Config *cfg, const char *type, const char *key, int dflt) {
    const char *v = config_widget_opt(cfg, type, key);
    return v ? atoi(v) : dflt;
}

int config_widget_opacity(const Config *cfg, const char *type, const char *key, int dflt) {
    const char *v = config_widget_opt(cfg, type, key);
    if (!v || !v[0]) return dflt;
    int n = parse_opacity(v);
    if (n == -2) return dflt;
    return n < 0 ? 0 : n > 100 ? 100 : n;
}

bool config_widget_bool(const Config *cfg, const char *type, const char *key, bool dflt) {
    const char *v = config_widget_opt(cfg, type, key);
    return v ? parse_bool(v) : dflt;
}

const char *config_widget_str(const Config *cfg, const char *type,
                              const char *key, const char *dflt) {
    const char *v = config_widget_opt(cfg, type, key);
    return v ? v : dflt;
}

int config_widget_keys(const Config *cfg, const char *type,
                       const char **keys, const char **vals, int max) {
    const WidgetTypeCfg *w = (keys && vals && max > 0) ? config_widget_type(cfg, type) : NULL;
    if (!w) return -1;
    int n = w->nkeys < max ? w->nkeys : max;
    for (int j = 0; j < n; j++) {
        keys[j] = w->keys[j];
        vals[j] = w->vals[j];
    }
    return n;
}
