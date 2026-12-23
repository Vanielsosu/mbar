/* config.c — tiny TOML-subset parser for mbar, arena-owned.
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void set_str(char *dst, size_t n, const char *v) {
    if (!v) v = "";
    size_t len = strlen(v);
    if (len >= n) len = n - 1;
    memcpy(dst, v, len);
    dst[len] = '\0';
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
    if (*raw == '"' || *raw == '\'') {
        char q = *raw++;
        size_t i = 0;
        while (*raw && *raw != q) {
            char c = *raw++;
            if (c == '\\' && q == '"' && *raw) {
                char e = *raw++;
                switch (e) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case '\\': c = '\\'; break;
                case '"': c = '"'; break;
                default: c = e; break;
                }
            }
            if (i + 1 < n) out[i++] = c;
        }
        out[i] = '\0';
    } else {
        size_t i = 0;
        while (*raw && i + 1 < n) out[i++] = *raw++;
        out[i] = '\0';
        /* strip trailing whitespace */
        while (i > 0 && isspace((unsigned char)out[i - 1])) out[--i] = '\0';
    }
}

/* ------------------------------------------------------------------ */
/* Arena collection helpers                                            */
/* ------------------------------------------------------------------ */

/* Append one entry to a dynamically grown name list owned by `a`. */
static void side_append(Arena *a, char ***arr, int *n, int *cap, const char *item) {
    if (*n >= *cap) {
        int nc = *cap ? *cap * 2 : 8;
        size_t old_bytes = (size_t)(*cap) * sizeof(char *);
        char **na = arena_realloc(a, *arr, old_bytes, (size_t)nc * sizeof(char *));
        if (!na) return;
        *arr = na;
        *cap = nc;
    }
    char *s = arena_strdup(a, item);
    if (!s) return;
    (*arr)[(*n)++] = s;
}

/* Parse a TOML array of strings: ["a", "b", ...] into an arena list.
 * Replaces any previous contents of *arr (old arena entries are abandoned
 * inside the arena and freed together with it). */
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
        /* advance past the item */
        if (*raw == '"' || *raw == '\'') {
            char q = *raw++;
            while (*raw && *raw != q) { if (*raw == '\\' && q == '"' && raw[1]) raw++; raw++; }
            if (*raw == q) raw++;
        } else {
            while (*raw && *raw != ',' && *raw != ']') raw++;
        }
    }
}

static bool parse_bool(const char *v) {
    return v && (strcmp(v, "true") == 0 || strcmp(v, "1") == 0 ||
                 strcmp(v, "yes") == 0 || strcmp(v, "on") == 0);
}

static int parse_int(const char *v) {
    return v ? atoi(v) : 0;
}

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
    if (n < -1000) return -1000;
    if (n > 1000) return 1000;
    return (int)n;
}

static bool opacity_valid(int v, bool allow_unset) {
    if (allow_unset && v == OPACITY_UNSET) return true;
    return v >= 0 && v <= 100;
}

/* ------------------------------------------------------------------ */
/* Defaults                                                            */
/* ------------------------------------------------------------------ */

static void bar_defaults(BarCfg *b, int idx) {
    memset(b, 0, sizeof(*b));
    b->output[0] = '\0';
    set_str(b->position, sizeof(b->position), "top");
    b->height = 32;
    b->width = 0;
    set_str(b->layer, sizeof(b->layer), "top");
    set_str(b->background, sizeof(b->background), "#201b14e6");
    b->padding = 8;
    b->spacing = 6;
    b->exclusive = true;
    b->autohide = false;
    b->autohide_set = false;
    b->hover = true;
    b->hover_set = false;
    set_str(b->hover_bg, sizeof(b->hover_bg), "#ffffff12");
    b->hover_radius = 4;
    b->hover_margin_x = 0;
    b->hover_margin_y = 0;
    b->pill_margin_x = 0;
    b->pill_margin_y = 0;
    b->border_top = false;
    b->border_bottom = false;
    set_str(b->border_color, sizeof(b->border_color), "#ffffff20");
    b->border_width = 1;
    b->rotate = true;
    b->opacity = OPACITY_UNSET;
    b->bg_opacity = OPACITY_UNSET;
    b->dropdown_opacity = OPACITY_UNSET;
    b->dropdown_bg_opacity = OPACITY_UNSET;
    (void)idx;
}

static void config_defaults(Config *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    set_str(cfg->font, sizeof(cfg->font), "JetBrainsMono Nerd Font 12");
    set_str(cfg->font_icon, sizeof(cfg->font_icon), "JetBrainsMono Nerd Font 12");
    set_str(cfg->theme, sizeof(cfg->theme), "none");
    cfg->refresh_interval_ms = 1000;
    cfg->autohide = false;
    cfg->hide_delay_ms = 600;
    cfg->opacity = 100;
    cfg->bg_opacity = OPACITY_UNSET;
    cfg->dropdown_opacity = OPACITY_UNSET;
    cfg->dropdown_bg_opacity = OPACITY_UNSET;

    cfg->wallpaper.enabled = false;
    cfg->wallpaper.interval_sec = 300;
    set_str(cfg->wallpaper.effect, sizeof(cfg->wallpaper.effect), "fade");
    cfg->wallpaper.animation_ms = 600;
    set_str(cfg->wallpaper.order, sizeof(cfg->wallpaper.order), "shuffle");
    set_str(cfg->wallpaper.mode, sizeof(cfg->wallpaper.mode), "fill");

    cfg->notifications.enabled = true;
    cfg->notifications.history = 100;
    cfg->notifications.max_items = 10;
    set_str(cfg->notifications.icon, sizeof(cfg->notifications.icon), "bell");

    cfg->toast.enabled = true;
    set_str(cfg->toast.position, sizeof(cfg->toast.position), "top-right");
    cfg->toast.monitor[0] = '\0';
    cfg->toast.margin = 8;
    cfg->toast.width = 360;
    cfg->toast.max_visible = 4;
    cfg->toast.opacity = OPACITY_UNSET;
    cfg->toast.bg_opacity = OPACITY_UNSET;

    cfg->quick_menu.opacity = OPACITY_UNSET;
    cfg->quick_menu.bg_opacity = OPACITY_UNSET;

    /* [lua]: empty = default ($XDG_CONFIG_HOME or $HOME + mbar/widgets),
     * resolved at load time in config_load(). */
    cfg->lua_dir[0] = '\0';
}

/* ------------------------------------------------------------------ */
/* Section accessors (arena-backed, no fixed limits)                   */
/* ------------------------------------------------------------------ */

static BarCfg *bar_slot(Arena *a, Config *cfg, int idx) {
    if (idx < 0) return NULL;
    if (idx >= cfg->nbar) {
        int old = cfg->nbar;
        int newn = idx + 1;
        BarCfg *nb = arena_realloc(a, cfg->bars,
                                   (size_t)old * sizeof(BarCfg),
                                   (size_t)newn * sizeof(BarCfg));
        if (!nb) return NULL;
        memset(nb + old, 0, (size_t)(newn - old) * sizeof(BarCfg));
        cfg->bars = nb;
        cfg->nbar = newn;
    }
    return &cfg->bars[idx];
}

static WidgetTypeCfg *widget_slot(Arena *a, Config *cfg, const char *name) {
    for (int i = 0; i < cfg->nwidget_types; i++)
        if (strcmp(cfg->widgets[i].name, name) == 0) return &cfg->widgets[i];
    if (cfg->nwidget_types >= cfg->widget_types_cap) {
        int nc = cfg->widget_types_cap ? cfg->widget_types_cap * 2 : 4;
        WidgetTypeCfg *nw = arena_realloc(a, cfg->widgets,
                                          (size_t)cfg->widget_types_cap * sizeof(WidgetTypeCfg),
                                          (size_t)nc * sizeof(WidgetTypeCfg));
        if (!nw) return NULL;
        memset(nw + cfg->widget_types_cap, 0,
               (size_t)(nc - cfg->widget_types_cap) * sizeof(WidgetTypeCfg));
        cfg->widgets = nw;
        cfg->widget_types_cap = nc;
    }
    char *dup = arena_strdup(a, name);
    if (!dup) return NULL;
    WidgetTypeCfg *w = &cfg->widgets[cfg->nwidget_types++];
    memset(w, 0, sizeof(*w));
    w->name = dup;
    return w;
}

static WallpaperMonitorCfg *wallpaper_mon_slot(Arena *a, Config *cfg, const char *name) {
    for (int i = 0; i < cfg->nwallpaper_monitors; i++)
        if (strcmp(cfg->wallpaper_monitors[i].name, name) == 0)
            return &cfg->wallpaper_monitors[i];
    if (cfg->nwallpaper_monitors >= cfg->wallpaper_monitors_cap) {
        int nc = cfg->wallpaper_monitors_cap ? cfg->wallpaper_monitors_cap * 2 : 4;
        WallpaperMonitorCfg *nm = arena_realloc(a, cfg->wallpaper_monitors,
                                                (size_t)cfg->wallpaper_monitors_cap * sizeof(WallpaperMonitorCfg),
                                                (size_t)nc * sizeof(WallpaperMonitorCfg));
        if (!nm) return NULL;
        memset(nm + cfg->wallpaper_monitors_cap, 0,
               (size_t)(nc - cfg->wallpaper_monitors_cap) * sizeof(WallpaperMonitorCfg));
        cfg->wallpaper_monitors = nm;
        cfg->wallpaper_monitors_cap = nc;
    }
    WallpaperMonitorCfg *m = &cfg->wallpaper_monitors[cfg->nwallpaper_monitors++];
    memset(m, 0, sizeof(*m));
    set_str(m->name, sizeof(m->name), name);
    return m;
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
        size_t old_bytes = (size_t)w->cap * sizeof(char *);
        char **nk = arena_realloc(a, w->keys, old_bytes, (size_t)nc * sizeof(char *));
        if (!nk) return;
        w->keys = nk;
        char **nv = arena_realloc(a, w->vals, old_bytes, (size_t)nc * sizeof(char *));
        if (!nv) return;
        w->vals = nv;
        w->cap = nc;
    }
    char *k = arena_strdup(a, key);
    char *v = arena_strdup(a, val);
    if (!k || !v) return;
    w->keys[w->nkeys] = k;
    w->vals[w->nkeys] = v;
    w->nkeys++;
}

/* ------------------------------------------------------------------ */
/* Key dispatch                                                        */
/* ------------------------------------------------------------------ */

static void warn_ignored(const char *section, const char *key) {
    log_warn("config: warning: unknown/deprecated key %s.%s ignored\n",
            section, key);
}

static void general_set(Config *cfg, const char *key, const char *val) {
    if (strcmp(key, "font") == 0) set_str(cfg->font, sizeof(cfg->font), val);
    else if (strcmp(key, "font_icon") == 0) set_str(cfg->font_icon, sizeof(cfg->font_icon), val);
    else if (strcmp(key, "icons-path") == 0 || strcmp(key, "icons_path") == 0)
        set_str(cfg->icons_path, sizeof(cfg->icons_path), val);
    else if (strcmp(key, "refresh_interval_ms") == 0) cfg->refresh_interval_ms = parse_int(val);
    else if (strcmp(key, "autohide") == 0) cfg->autohide = parse_bool(val);
    else if (strcmp(key, "hide_delay_ms") == 0) cfg->hide_delay_ms = parse_int(val);
    else if (strcmp(key, "opacity") == 0) cfg->opacity = parse_opacity(val);
    else if (strcmp(key, "bg_opacity") == 0) cfg->bg_opacity = parse_opacity(val);
    else if (strcmp(key, "dropdown_opacity") == 0) cfg->dropdown_opacity = parse_opacity(val);
    else if (strcmp(key, "dropdown_bg_opacity") == 0) cfg->dropdown_bg_opacity = parse_opacity(val);
    else if (strcmp(key, "theme") == 0) {
        if (!strcmp(val, "none") || !strcmp(val, "auto") ||
            !strcmp(val, "gtk") || !strcmp(val, "qt"))
            set_str(cfg->theme, sizeof(cfg->theme), val);
        else {
            log_warn("config: warning: [general] theme must be "
                            "none|auto|gtk|qt, using none\n");
            set_str(cfg->theme, sizeof(cfg->theme), "none");
        }
    }
    else if (strcmp(key, "bars") == 0) { /* derived from [bar-N] sections */ }
    else warn_ignored("general", key);
}

static void bar_set(Arena *a, BarCfg *b, const char *section, const char *key, const char *val) {
    if (strcmp(key, "output") == 0) set_str(b->output, sizeof(b->output), val);
    else if (strcmp(key, "position") == 0) set_str(b->position, sizeof(b->position), val);
    else if (strcmp(key, "height") == 0) b->height = parse_int(val);
    else if (strcmp(key, "width") == 0) b->width = parse_int(val);
    else if (strcmp(key, "layer") == 0) set_str(b->layer, sizeof(b->layer), val);
    else if (strcmp(key, "left") == 0) parse_string_array(a, val, &b->left, &b->nleft, &b->left_cap);
    else if (strcmp(key, "center") == 0) parse_string_array(a, val, &b->center, &b->ncenter, &b->center_cap);
    else if (strcmp(key, "right") == 0) parse_string_array(a, val, &b->right, &b->nright, &b->right_cap);
    else if (strcmp(key, "background") == 0) set_str(b->background, sizeof(b->background), val);
    else if (strcmp(key, "padding") == 0) b->padding = parse_int(val);
    else if (strcmp(key, "spacing") == 0) b->spacing = parse_int(val);
    else if (strcmp(key, "exclusive") == 0) b->exclusive = parse_bool(val);
    else if (strcmp(key, "autohide") == 0) { b->autohide = parse_bool(val); b->autohide_set = true; }
    else if (strcmp(key, "hover") == 0) { b->hover = parse_bool(val); b->hover_set = true; }
    else if (strcmp(key, "hover_bg") == 0) set_str(b->hover_bg, sizeof(b->hover_bg), val);
    else if (strcmp(key, "hover_radius") == 0) b->hover_radius = parse_int(val);
    else if (strcmp(key, "hover_margin_x") == 0) b->hover_margin_x = parse_int(val);
    else if (strcmp(key, "hover_margin_y") == 0) b->hover_margin_y = parse_int(val);
    else if (strcmp(key, "pill_margin_x") == 0) b->pill_margin_x = parse_int(val);
    else if (strcmp(key, "pill_margin_y") == 0) b->pill_margin_y = parse_int(val);
    else if (strcmp(key, "border_top") == 0) b->border_top = parse_bool(val);
    else if (strcmp(key, "border_bottom") == 0) b->border_bottom = parse_bool(val);
    else if (strcmp(key, "border_color") == 0) set_str(b->border_color, sizeof(b->border_color), val);
    else if (strcmp(key, "border_width") == 0) {
        /* Clamp to 1..8 at parse time so a zero/negative or oversized value
         * never produces an invisible or bar-covering edge line. */
        int w = parse_int(val);
        if (w < 1) w = 1;
        if (w > 8) w = 8;
        b->border_width = w;
    }
    else if (strcmp(key, "rotate") == 0) b->rotate = parse_bool(val);
    else if (strcmp(key, "opacity") == 0) b->opacity = parse_opacity(val);
    else if (strcmp(key, "bg_opacity") == 0) b->bg_opacity = parse_opacity(val);
    else if (strcmp(key, "dropdown_opacity") == 0) b->dropdown_opacity = parse_opacity(val);
    else if (strcmp(key, "dropdown_bg_opacity") == 0) b->dropdown_bg_opacity = parse_opacity(val);
    else warn_ignored(section, key);
}

static void wallpaper_set(WallpaperCfg *w, const char *section, const char *key, const char *val) {
    if (strcmp(key, "enabled") == 0) w->enabled = parse_bool(val);
    else if (strcmp(key, "folder") == 0) set_str(w->folder, sizeof(w->folder), val);
    else if (strcmp(key, "interval_sec") == 0) w->interval_sec = parse_int(val);
    else if (strcmp(key, "effect") == 0) set_str(w->effect, sizeof(w->effect), val);
    else if (strcmp(key, "animation_ms") == 0) w->animation_ms = parse_int(val);
    else if (strcmp(key, "order") == 0) set_str(w->order, sizeof(w->order), val);
    else if (strcmp(key, "mode") == 0) set_str(w->mode, sizeof(w->mode), val);
    else warn_ignored(section, key);
}

static void wallpaper_mon_set(WallpaperMonitorCfg *m, const char *section,
                              const char *key, const char *val) {
    if (strcmp(key, "enabled") == 0) { m->enabled = parse_bool(val); m->enabled_set = true; }
    else if (strcmp(key, "folder") == 0) { set_str(m->folder, sizeof(m->folder), val); m->folder_set = true; }
    else if (strcmp(key, "interval_sec") == 0) { m->interval_sec = parse_int(val); m->interval_sec_set = true; }
    else if (strcmp(key, "effect") == 0) { set_str(m->effect, sizeof(m->effect), val); m->effect_set = true; }
    else if (strcmp(key, "animation_ms") == 0) { m->animation_ms = parse_int(val); m->animation_ms_set = true; }
    else if (strcmp(key, "order") == 0) { set_str(m->order, sizeof(m->order), val); m->order_set = true; }
    else if (strcmp(key, "mode") == 0) { set_str(m->mode, sizeof(m->mode), val); m->mode_set = true; }
    else warn_ignored(section, key);
}

static void notifications_set(Config *cfg, const char *key, const char *val) {
    if (strcmp(key, "enabled") == 0) cfg->notifications.enabled = parse_bool(val);
    else if (strcmp(key, "history") == 0) cfg->notifications.history = parse_int(val);
    else if (strcmp(key, "max_items") == 0) cfg->notifications.max_items = parse_int(val);
    else if (strcmp(key, "icon") == 0) set_str(cfg->notifications.icon, sizeof(cfg->notifications.icon), val);
    else warn_ignored("notifications", key);
}

static void toast_set(Config *cfg, const char *key, const char *val) {
    if (strcmp(key, "enabled") == 0) cfg->toast.enabled = parse_bool(val);
    else if (strcmp(key, "position") == 0) set_str(cfg->toast.position, sizeof(cfg->toast.position), val);
    else if (strcmp(key, "monitor") == 0) set_str(cfg->toast.monitor, sizeof(cfg->toast.monitor), val);
    else if (strcmp(key, "margin") == 0) cfg->toast.margin = parse_int(val);
    else if (strcmp(key, "width") == 0) cfg->toast.width = parse_int(val);
    else if (strcmp(key, "max_visible") == 0) cfg->toast.max_visible = parse_int(val);
    else if (strcmp(key, "opacity") == 0) cfg->toast.opacity = parse_opacity(val);
    else if (strcmp(key, "bg_opacity") == 0) cfg->toast.bg_opacity = parse_opacity(val);
    else warn_ignored("toast", key);
}

static void lua_set(Config *cfg, const char *section, const char *key, const char *val) {
    if (strcmp(key, "dir") == 0) set_str(cfg->lua_dir, sizeof(cfg->lua_dir), val);
    else warn_ignored(section, key);
}

static void quick_menu_set(Arena *a, Config *cfg, const char *key, const char *val) {
    if (strcmp(key, "items") == 0)
        parse_string_array(a, val, &cfg->quick_menu.items,
                           &cfg->quick_menu.nitems, &cfg->quick_menu.items_cap);
    else if (strcmp(key, "opacity") == 0) cfg->quick_menu.opacity = parse_opacity(val);
    else if (strcmp(key, "bg_opacity") == 0) cfg->quick_menu.bg_opacity = parse_opacity(val);
    else
        warn_ignored("quick_menu", key);
}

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

    const char *l_end = eq;
    while (l_end > s && isspace((unsigned char)l_end[-1])) l_end--;
    const char *c_start = eq + 1;
    while (c_start < end && isspace((unsigned char)*c_start)) c_start++;
    if (s == l_end || c_start == end) return QUICK_MENU_ITEM_INVALID;

    if (label && label_len > 0) {
        size_t n = (size_t)(l_end - s);
        if (n >= label_len) n = label_len - 1;
        memcpy(label, s, n);
        label[n] = '\0';
    }
    if (cmd && cmd_len > 0) {
        size_t n = (size_t)(end - c_start);
        if (n >= cmd_len) n = cmd_len - 1;
        memcpy(cmd, c_start, n);
        cmd[n] = '\0';
    }
    return QUICK_MENU_ITEM_CMD;
}

/* ------------------------------------------------------------------ */
/* Arena lifecycle                                                     */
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

/* Reset a ConfigArena in place: free everything, leave an empty arena and a
 * zeroed Config (no bars, no widgets). Safe for already-initialised arenas. */
static void config_arena_reset(ConfigArena *ca) {
    arena_destroy(&ca->arena);
    memset(ca, 0, sizeof(*ca));
    arena_init(&ca->arena);
}

/* ------------------------------------------------------------------ */
/* Load                                                                */
/* ------------------------------------------------------------------ */

bool config_load(ConfigArena *ca, const char *path, char *err, size_t errlen) {
    if (!ca || !path) {
        if (err && errlen > 0) snprintf(err, errlen, "invalid config path");
        return false;
    }
    config_arena_reset(ca);
    Arena *a = &ca->arena;
    Config *cfg = &ca->cfg;
    config_defaults(cfg);

    FILE *f = fopen(path, "r");
    if (!f) {
        if (err && errlen > 0)
            snprintf(err, errlen, "cannot open config file: %s", path);
        return false;
    }

    char sec[160] = "general";
    char line[2048];
    int lineno = 0;
    bool ok = true;

    while (fgets(line, sizeof(line), f)) {
        lineno++;
        char *s = line;
        /* strip comments (not inside single or double quotes) */
        char quote = 0;
        for (char *p = s; *p; p++) {
            if (quote == '"' && *p == '\\' && p[1]) { p++; continue; }
            if (!quote && (*p == '"' || *p == '\'')) quote = *p;
            else if (quote && *p == quote) quote = 0;
            else if (*p == '#' && !quote) { *p = '\0'; break; }
        }
        s = trim(s);
        if (!*s) continue;

        if (*s == '[') {
            char *end = strchr(s, ']');
            if (!end) {
                if (err && errlen > 0)
                    snprintf(err, errlen, "line %d: missing ']'", lineno);
                ok = false;
                break;
            }
            *end = '\0';
            set_str(sec, sizeof(sec), trim(s + 1));
            continue;
        }

        char *eq = strchr(s, '=');
        if (!eq) {
            if (err && errlen > 0)
                    snprintf(err, errlen, "line %d: expected key = value", lineno);
            ok = false;
            break;
        }
        *eq = '\0';
        char *key = trim(s);
        char *val = trim(eq + 1);
        /* Quoted strings are unquoted once here so every section handler sees
         * the bare value (generic values such as bar position/layer and
         * font names used to keep their quotes). */
        char vbuf[2048];
        unquote(val, vbuf, sizeof(vbuf));
        val = vbuf;
        if (!*key) {
            if (err && errlen > 0)
                    snprintf(err, errlen, "line %d: empty key", lineno);
            ok = false;
            break;
        }

        if (strcmp(sec, "general") == 0) {
            general_set(cfg, key, val);
        } else if (strncmp(sec, "bar-", 4) == 0) {
            char *end = NULL;
            long idx = strtol(sec + 4, &end, 10);
            if (end == sec + 4 || *end != '\0' || idx < 1 || idx > 64) {
                if (err && errlen > 0)
                    snprintf(err, errlen, "line %d: invalid bar section [%s]", lineno, sec);
                ok = false;
                break;
            }
            BarCfg *b = bar_slot(a, cfg, (int)idx - 1);
            if (!b) {
                if (err && errlen > 0)
                    snprintf(err, errlen, "line %d: out of memory", lineno);
                ok = false;
                break;
            }
            if (b->height == 0 && b->position[0] == '\0')
                bar_defaults(b, (int)idx - 1);
            bar_set(a, b, sec, key, val);
        } else if (strncmp(sec, "widget.", 7) == 0) {
            WidgetTypeCfg *w = widget_slot(a, cfg, sec + 7);
            if (!w) {
                if (err && errlen > 0)
                    snprintf(err, errlen, "line %d: out of memory", lineno);
                ok = false;
                break;
            }
            widget_put(a, w, key, val);
        } else if (strcmp(sec, "wallpaper") == 0) {
            wallpaper_set(&cfg->wallpaper, sec, key, val);
        } else if (strncmp(sec, "wallpaper.", 10) == 0) {
            WallpaperMonitorCfg *m = wallpaper_mon_slot(a, cfg, sec + 10);
            if (m) wallpaper_mon_set(m, sec, key, val);
        } else if (strcmp(sec, "notifications") == 0) {
            notifications_set(cfg, key, val);
        } else if (strcmp(sec, "toast") == 0) {
            toast_set(cfg, key, val);
        } else if (strcmp(sec, "lua") == 0) {
            lua_set(cfg, sec, key, val);
        } else if (strcmp(sec, "quick_menu") == 0) {
            quick_menu_set(a, cfg, key, val);
        } else {
            /* accept and ignore old 0.1 sections */
            warn_ignored(sec, key);
        }
    }

    fclose(f);
    if (!ok) {
        config_arena_reset(ca);
        return false;
    }

    /* Resolve the default Lua module directory when [lua] dir is unset:
     * $XDG_CONFIG_HOME/mbar/widgets, else $HOME/.config/mbar/widgets. */
    if (cfg->lua_dir[0] == '\0') {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = getenv("HOME");
        if (xdg && xdg[0])
            snprintf(cfg->lua_dir, sizeof(cfg->lua_dir), "%s/mbar/widgets", xdg);
        else if (home && home[0])
            snprintf(cfg->lua_dir, sizeof(cfg->lua_dir), "%s/.config/mbar/widgets", home);
        else
            cfg->lua_dir[0] = '\0';
    }

    /* Materialise bar defaults for bars that were never [bar-N] configured,
     * and build the default layout when no bar sections exist at all. */
    if (cfg->nbar == 0) {
        if (!bar_slot(a, cfg, 0)) {
            if (err && errlen > 0) snprintf(err, errlen, "out of memory");
            config_arena_reset(ca);
            return false;
        }
    }
    for (int i = 0; i < cfg->nbar; i++) {
        if (cfg->bars[i].height == 0 && cfg->bars[i].position[0] == '\0')
            bar_defaults(&cfg->bars[i], i);
    }
    if (cfg->nbar >= 1 && cfg->bars[0].height != 0 &&
        cfg->bars[0].nleft == 0 && cfg->bars[0].ncenter == 0 &&
        cfg->bars[0].nright == 0) {
        BarCfg *b = &cfg->bars[0];
        side_append(a, &b->left, &b->nleft, &b->left_cap, "taglist");
        side_append(a, &b->center, &b->ncenter, &b->center_cap, "taskbar");
        side_append(a, &b->right, &b->nright, &b->right_cap, "clock");
        side_append(a, &b->right, &b->nright, &b->right_cap, "date");
        side_append(a, &b->right, &b->nright, &b->right_cap, "sysmon");
        side_append(a, &b->right, &b->nright, &b->right_cap, "tray");
    }

    if (!config_validate(cfg, err, errlen)) {
        /* Invalid config: release everything this load allocated so callers
         * (SIGHUP reload) can keep the previous config without leaking. */
        config_arena_reset(ca);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Validation                                                          */
/* ------------------------------------------------------------------ */

bool config_validate(const Config *cfg, char *err, size_t errlen) {
#define VFAIL(...) do { \
        if (err && errlen > 0) snprintf(err, errlen, __VA_ARGS__); \
        return false; \
    } while (0)
    if (!cfg->font[0]) {
        VFAIL("[general] font must not be empty");
    }
    if (cfg->refresh_interval_ms < 100) {
        VFAIL("[general] refresh_interval_ms must be >= 100");
    }
    if (!opacity_valid(cfg->opacity, false)) {
        VFAIL("[general] opacity must be 0..100");
    }
    if (!opacity_valid(cfg->bg_opacity, true)) {
        VFAIL("[general] bg_opacity must be 0..100");
    }
    if (!opacity_valid(cfg->dropdown_opacity, true)) {
        VFAIL("[general] dropdown_opacity must be 0..100");
    }
    if (!opacity_valid(cfg->dropdown_bg_opacity, true)) {
        VFAIL("[general] dropdown_bg_opacity must be 0..100");
    }
    if (cfg->nbar < 1) {
        VFAIL("need at least 1 bar, got %d", cfg->nbar);
    }
    for (int i = 0; i < cfg->nbar; i++) {
        const BarCfg *b = &cfg->bars[i];
        if (b->height < 8 || b->height > 512) {
            VFAIL("[bar-%d] height must be 8..512", i + 1);
        }
        if (b->width != 0 && (b->width < 8 || b->width > 512)) {
            VFAIL("[bar-%d] width must be 8..512", i + 1);
        }
        if (strcmp(b->position, "top") && strcmp(b->position, "bottom") &&
            strcmp(b->position, "left") && strcmp(b->position, "right")) {
            VFAIL("[bar-%d] position must be top|bottom|left|right", i + 1);
        }
        if (strcmp(b->layer, "top") && strcmp(b->layer, "bottom") &&
            strcmp(b->layer, "overlay") && strcmp(b->layer, "background")) {
            VFAIL("[bar-%d] layer must be top|bottom|overlay|background", i + 1);
        }
        if (b->padding < 0 || b->padding > 64 || b->spacing < 0 || b->spacing > 64) {
            VFAIL("[bar-%d] padding/spacing out of range", i + 1);
        }
        if (b->hover_radius < 0 || b->hover_radius > 64) {
            VFAIL("[bar-%d] hover_radius must be 0..64", i + 1);
        }
        if (b->hover_margin_x < 0 || b->hover_margin_x > 32) {
            VFAIL("[bar-%d] hover_margin_x must be 0..32", i + 1);
        }
        if (b->hover_margin_y < 0 || b->hover_margin_y > 32) {
            VFAIL("[bar-%d] hover_margin_y must be 0..32", i + 1);
        }
        if (b->pill_margin_x < 0 || b->pill_margin_x > 32) {
            VFAIL("[bar-%d] pill_margin_x must be 0..32", i + 1);
        }
        if (b->pill_margin_y < 0 || b->pill_margin_y > 32) {
            VFAIL("[bar-%d] pill_margin_y must be 0..32", i + 1);
        }
        if (b->border_width < 1 || b->border_width > 8) {
            VFAIL("[bar-%d] border_width must be 1..8", i + 1);
        }
        if (!opacity_valid(b->opacity, true)) {
            VFAIL("[bar-%d] opacity must be 0..100", i + 1);
        }
        if (!opacity_valid(b->bg_opacity, true)) {
            VFAIL("[bar-%d] bg_opacity must be 0..100", i + 1);
        }
        if (!opacity_valid(b->dropdown_opacity, true)) {
            VFAIL("[bar-%d] dropdown_opacity must be 0..100", i + 1);
        }
        if (!opacity_valid(b->dropdown_bg_opacity, true)) {
            VFAIL("[bar-%d] dropdown_bg_opacity must be 0..100", i + 1);
        }
    }
    if (strcmp(cfg->wallpaper.effect, "fade") &&
        strcmp(cfg->wallpaper.effect, "slide-left") &&
        strcmp(cfg->wallpaper.effect, "slide-up") &&
        strcmp(cfg->wallpaper.effect, "wipe") &&
        strcmp(cfg->wallpaper.effect, "none")) {
        VFAIL("[wallpaper] effect must be fade|slide-left|slide-up|wipe|none");
    }
    if (strcmp(cfg->wallpaper.mode, "fill") &&
        strcmp(cfg->wallpaper.mode, "fit") &&
        strcmp(cfg->wallpaper.mode, "stretch")) {
        VFAIL("[wallpaper] mode must be fill|fit|stretch");
    }
    if (strcmp(cfg->wallpaper.order, "shuffle") &&
        strcmp(cfg->wallpaper.order, "sequential")) {
        VFAIL("[wallpaper] order must be shuffle|sequential");
    }
    if (cfg->wallpaper.animation_ms < 0 || cfg->wallpaper.animation_ms > 10000) {
        VFAIL("[wallpaper] animation_ms must be 0..10000");
    }
    if (strcmp(cfg->toast.position, "top-left") &&
        strcmp(cfg->toast.position, "top-center") &&
        strcmp(cfg->toast.position, "top-right") &&
        strcmp(cfg->toast.position, "bottom-left") &&
        strcmp(cfg->toast.position, "bottom-center") &&
        strcmp(cfg->toast.position, "bottom-right")) {
        VFAIL("[toast] position must be top-left|top-center|top-right|"
                 "bottom-left|bottom-center|bottom-right");
    }
    if (cfg->toast.margin < 0 || cfg->toast.margin > 128) {
        VFAIL("[toast] margin must be 0..128");
    }
    if (cfg->toast.width < 160 || cfg->toast.width > 800) {
        VFAIL("[toast] width must be 160..800");
    }
    if (cfg->toast.max_visible < 1 || cfg->toast.max_visible > 8) {
        VFAIL("[toast] max_visible must be 1..8");
    }
    if (!opacity_valid(cfg->toast.opacity, true)) {
        VFAIL("[toast] opacity must be 0..100");
    }
    if (!opacity_valid(cfg->toast.bg_opacity, true)) {
        VFAIL("[toast] bg_opacity must be 0..100");
    }
    if (!opacity_valid(cfg->quick_menu.opacity, true)) {
        VFAIL("[quick_menu] opacity must be 0..100");
    }
    if (!opacity_valid(cfg->quick_menu.bg_opacity, true)) {
        VFAIL("[quick_menu] bg_opacity must be 0..100");
    }
    if (cfg->notifications.history < 1 || cfg->notifications.history > 128) {
        VFAIL("[notifications] history must be 1..128");
    }
    if (cfg->notifications.max_items < 1 || cfg->notifications.max_items > 32) {
        VFAIL("[notifications] max_items must be 1..32");
    }
    return true;
#undef VFAIL
}

/* ------------------------------------------------------------------ */
/* Hot-reload diff                                                     */
/* ------------------------------------------------------------------ */

static bool list_diff(char *const *a, int na, char *const *b, int nb) {
    if (na != nb) return true;
    for (int i = 0; i < na; i++)
        if (strcmp(a[i] ? a[i] : "", b[i] ? b[i] : "") != 0) return true;
    return false;
}

static bool bar_diff(const BarCfg *a, const BarCfg *b) {
    if (strcmp(a->output, b->output) != 0) return true;
    if (strcmp(a->position, b->position) != 0) return true;
    if (a->height != b->height) return true;
    if (a->width != b->width) return true;
    if (strcmp(a->layer, b->layer) != 0) return true;
    if (strcmp(a->background, b->background) != 0) return true;
    if (a->padding != b->padding || a->spacing != b->spacing) return true;
    if (a->exclusive != b->exclusive) return true;
    if (a->autohide != b->autohide || a->autohide_set != b->autohide_set) return true;
    if (a->hover != b->hover || a->hover_set != b->hover_set) return true;
    if (strcmp(a->hover_bg, b->hover_bg) != 0) return true;
    if (a->hover_radius != b->hover_radius) return true;
    if (a->hover_margin_x != b->hover_margin_x ||
        a->hover_margin_y != b->hover_margin_y) return true;
    if (a->pill_margin_x != b->pill_margin_x ||
        a->pill_margin_y != b->pill_margin_y) return true;
    if (a->border_top != b->border_top || a->border_bottom != b->border_bottom) return true;
    if (strcmp(a->border_color, b->border_color) != 0) return true;
    if (a->border_width != b->border_width) return true;
    if (a->rotate != b->rotate) return true;
    if (a->opacity != b->opacity || a->bg_opacity != b->bg_opacity ||
        a->dropdown_opacity != b->dropdown_opacity ||
        a->dropdown_bg_opacity != b->dropdown_bg_opacity) return true;
    if (list_diff(a->left, a->nleft, b->left, b->nleft)) return true;
    if (list_diff(a->center, a->ncenter, b->center, b->ncenter)) return true;
    if (list_diff(a->right, a->nright, b->right, b->nright)) return true;
    return false;
}

static bool widgets_diff(const Config *a, const Config *b) {
    if (a->nwidget_types != b->nwidget_types) return true;
    for (int i = 0; i < a->nwidget_types; i++) {
        const WidgetTypeCfg *wa = &a->widgets[i];
        const WidgetTypeCfg *wb = &b->widgets[i];
        if (strcmp(wa->name, wb->name) != 0) return true;
        if (wa->nkeys != wb->nkeys) return true;
        for (int j = 0; j < wa->nkeys; j++) {
            if (strcmp(wa->keys[j], wb->keys[j]) != 0) return true;
            if (strcmp(wa->vals[j], wb->vals[j]) != 0) return true;
        }
    }
    return false;
}

static bool wallpaper_mon_diff(const WallpaperMonitorCfg *a,
                               const WallpaperMonitorCfg *b) {
    if (strcmp(a->name, b->name) != 0) return true;
    if (a->enabled != b->enabled || a->enabled_set != b->enabled_set) return true;
    if (strcmp(a->folder, b->folder) != 0 || a->folder_set != b->folder_set) return true;
    if (strcmp(a->effect, b->effect) != 0 || a->effect_set != b->effect_set) return true;
    if (a->animation_ms != b->animation_ms ||
        a->animation_ms_set != b->animation_ms_set) return true;
    if (strcmp(a->order, b->order) != 0 || a->order_set != b->order_set) return true;
    if (strcmp(a->mode, b->mode) != 0 || a->mode_set != b->mode_set) return true;
    if (a->interval_sec != b->interval_sec ||
        a->interval_sec_set != b->interval_sec_set) return true;
    return false;
}

static bool wallpaper_diff(const Config *a, const Config *b) {
    const WallpaperCfg *wa = &a->wallpaper;
    const WallpaperCfg *wb = &b->wallpaper;
    if (wa->enabled != wb->enabled) return true;
    if (strcmp(wa->folder, wb->folder) != 0) return true;
    if (wa->interval_sec != wb->interval_sec) return true;
    if (strcmp(wa->effect, wb->effect) != 0) return true;
    if (wa->animation_ms != wb->animation_ms) return true;
    if (strcmp(wa->order, wb->order) != 0) return true;
    if (strcmp(wa->mode, wb->mode) != 0) return true;
    if (a->nwallpaper_monitors != b->nwallpaper_monitors) return true;
    for (int i = 0; i < a->nwallpaper_monitors; i++)
        if (wallpaper_mon_diff(&a->wallpaper_monitors[i],
                               &b->wallpaper_monitors[i])) return true;
    return false;
}

static bool toast_diff(const ToastCfg *a, const ToastCfg *b) {
    if (a->enabled != b->enabled) return true;
    if (strcmp(a->position, b->position) != 0) return true;
    if (strcmp(a->monitor, b->monitor) != 0) return true;
    if (a->margin != b->margin || a->width != b->width) return true;
    if (a->max_visible != b->max_visible) return true;
    if (a->opacity != b->opacity || a->bg_opacity != b->bg_opacity) return true;
    return false;
}

static bool notifications_diff(const NotificationCfg *a,
                               const NotificationCfg *b) {
    if (a->enabled != b->enabled) return true;
    if (a->history != b->history || a->max_items != b->max_items) return true;
    if (strcmp(a->icon, b->icon) != 0) return true;
    return false;
}

unsigned config_diff(const Config *oldcfg, const Config *newcfg) {
    if (!oldcfg || !newcfg) return 0xffffffffu;
    unsigned d = CONFIG_DIFF_NONE;

    if (strcmp(oldcfg->font, newcfg->font) != 0 ||
        strcmp(oldcfg->font_icon, newcfg->font_icon) != 0 ||
        oldcfg->refresh_interval_ms != newcfg->refresh_interval_ms ||
        oldcfg->autohide != newcfg->autohide ||
        oldcfg->hide_delay_ms != newcfg->hide_delay_ms ||
        oldcfg->opacity != newcfg->opacity ||
        oldcfg->bg_opacity != newcfg->bg_opacity ||
        oldcfg->dropdown_opacity != newcfg->dropdown_opacity ||
        oldcfg->dropdown_bg_opacity != newcfg->dropdown_bg_opacity)
        d |= CONFIG_DIFF_GENERAL;
    if (strcmp(oldcfg->theme, newcfg->theme) != 0 ||
        strcmp(oldcfg->icons_path, newcfg->icons_path) != 0)
        d |= CONFIG_DIFF_THEME;
    if (strcmp(oldcfg->lua_dir, newcfg->lua_dir) != 0)
        d |= CONFIG_DIFF_LUA;
    if (oldcfg->nbar != newcfg->nbar) {
        d |= CONFIG_DIFF_BARS;
    } else {
        for (int i = 0; i < oldcfg->nbar; i++)
            if (bar_diff(&oldcfg->bars[i], &newcfg->bars[i])) {
                d |= CONFIG_DIFF_BARS;
                break;
            }
        if (!(d & CONFIG_DIFF_BARS) && widgets_diff(oldcfg, newcfg))
            d |= CONFIG_DIFF_BARS;
    }
    if (toast_diff(&oldcfg->toast, &newcfg->toast))
        d |= CONFIG_DIFF_TOAST;
    if (wallpaper_diff(oldcfg, newcfg))
        d |= CONFIG_DIFF_WALLPAPER;
    if (notifications_diff(&oldcfg->notifications, &newcfg->notifications))
        d |= CONFIG_DIFF_NOTIFICATIONS;
    if (list_diff(oldcfg->quick_menu.items, oldcfg->quick_menu.nitems,
                  newcfg->quick_menu.items, newcfg->quick_menu.nitems) ||
        oldcfg->quick_menu.opacity != newcfg->quick_menu.opacity ||
        oldcfg->quick_menu.bg_opacity != newcfg->quick_menu.bg_opacity)
        d |= CONFIG_DIFF_QUICK_MENU;
    return d;
}

/* ------------------------------------------------------------------ */
/* Widget option lookup                                                */
/* ------------------------------------------------------------------ */

const char *config_widget_opt(const Config *cfg, const char *type, const char *key) {
    if (!cfg || !type || !key) return NULL;
    for (int i = 0; i < cfg->nwidget_types; i++) {
        if (strcmp(cfg->widgets[i].name, type) != 0) continue;
        for (int j = 0; j < cfg->widgets[i].nkeys; j++)
            if (strcmp(cfg->widgets[i].keys[j], key) == 0)
                return cfg->widgets[i].vals[j];
        return NULL;
    }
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
    if (n < 0) return 0;
    if (n > 100) return 100;
    return n;
}

bool config_widget_bool(const Config *cfg, const char *type, const char *key, bool dflt) {
    const char *v = config_widget_opt(cfg, type, key);
    if (!v) return dflt;
    return parse_bool(v);
}

const char *config_widget_str(const Config *cfg, const char *type,
                              const char *key, const char *dflt) {
    const char *v = config_widget_opt(cfg, type, key);
    return v ? v : dflt;
}

const WidgetTypeCfg *config_widget_type(const Config *cfg, const char *type) {
    if (!cfg || !type) return NULL;
    for (int i = 0; i < cfg->nwidget_types; i++)
        if (strcmp(cfg->widgets[i].name, type) == 0)
            return &cfg->widgets[i];
    return NULL;
}

int config_widget_keys(const Config *cfg, const char *type,
                       const char **keys, const char **vals, int max) {
    if (!cfg || !type || !keys || !vals || max <= 0) return -1;
    for (int i = 0; i < cfg->nwidget_types; i++) {
        if (strcmp(cfg->widgets[i].name, type) != 0) continue;
        int n = cfg->widgets[i].nkeys;
        if (n > max) n = max;
        for (int j = 0; j < n; j++) {
            keys[j] = cfg->widgets[i].keys[j];
            vals[j] = cfg->widgets[i].vals[j];
        }
        return n;
    }
    return -1;
}
