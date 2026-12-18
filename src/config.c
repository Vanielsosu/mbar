/* config.c — tiny TOML-subset parser for mbar. */

#include "log.h"
#include "config.h"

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
            if (c == '\\' && q == '"') {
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

/* Append one entry to a dynamically grown name list. */
static void side_append(char ***arr, int *n, int *cap, const char *item) {
    if (*n >= *cap) {
        int nc = *cap ? *cap * 2 : 8;
        char **na = realloc(*arr, (size_t)nc * sizeof(char *));
        if (!na) return;
        *arr = na;
        *cap = nc;
    }
    char *s = strdup(item);
    if (!s) return;
    (*arr)[(*n)++] = s;
}

/* Parse a TOML array of strings: ["a", "b", ...] into a dynamic list.
 * Replaces any previous contents of *arr (freeing old entries so a repeated
 * `left = [...]` key never leaks). */
static void parse_string_array(const char *raw, char ***arr, int *n, int *cap) {
    for (int i = 0; i < *n; i++) free((*arr)[i]);
    *n = 0;
    if (!raw) return;
    while (*raw && isspace((unsigned char)*raw)) raw++;
    if (*raw != '[') return;
    raw++;
    while (*raw) {
        while (*raw && (isspace((unsigned char)*raw) || *raw == ',')) raw++;
        if (*raw == ']' || !*raw) break;
        char item[64] = {0};
        unquote(raw, item, sizeof(item));
        side_append(arr, n, cap, item);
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

/* Free the per-bar widget name lists. Safe on a zeroed Config. */
void config_clear_widget_lists(Config *cfg) {
    if (!cfg) return;
    for (int i = 0; i < cfg->nbar && i < MAX_BARS; i++) {
        BarCfg *b = &cfg->bars[i];
        for (int j = 0; j < b->nleft; j++) free(b->left[j]);
        for (int j = 0; j < b->ncenter; j++) free(b->center[j]);
        for (int j = 0; j < b->nright; j++) free(b->right[j]);
        free(b->left); free(b->center); free(b->right);
        b->left = b->center = b->right = NULL;
        b->nleft = b->ncenter = b->nright = 0;
        b->left_cap = b->center_cap = b->right_cap = 0;
    }
}

static bool parse_bool(const char *v) {
    return v && (strcmp(v, "true") == 0 || strcmp(v, "1") == 0 ||
                 strcmp(v, "yes") == 0 || strcmp(v, "on") == 0);
}

static int parse_int(const char *v) {
    return v ? atoi(v) : 0;
}

/* ------------------------------------------------------------------ */
/* Defaults                                                            */
/* ------------------------------------------------------------------ */

static void bar_defaults(BarCfg *b, int idx) {
    memset(b, 0, sizeof(*b));
    b->output[0] = '\0';
    set_str(b->position, sizeof(b->position), "top");
    b->height = 32;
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

    /* [lua]: empty = default ($XDG_CONFIG_HOME or $HOME + mbar/widgets),
     * resolved at load time in config_load(). */
    cfg->lua_dir[0] = '\0';
}

/* ------------------------------------------------------------------ */
/* Section accessors                                                   */
/* ------------------------------------------------------------------ */

static BarCfg *bar_slot(Config *cfg, int idx) {
    if (idx < 0 || idx >= MAX_BARS) return NULL;
    if (cfg->nbar < idx + 1) cfg->nbar = idx + 1;
    return &cfg->bars[idx];
}

static WidgetTypeCfg *widget_slot(Config *cfg, const char *name) {
    for (int i = 0; i < cfg->nwidget_types; i++)
        if (strcmp(cfg->widgets[i].name, name) == 0) return &cfg->widgets[i];
    if (cfg->nwidget_types >= MAX_WIDGET_TYPES) return NULL;
    WidgetTypeCfg *w = &cfg->widgets[cfg->nwidget_types++];
    memset(w, 0, sizeof(*w));
    set_str(w->name, sizeof(w->name), name);
    return w;
}

static WallpaperMonitorCfg *wallpaper_mon_slot(Config *cfg, const char *name) {
    for (int i = 0; i < cfg->nwallpaper_monitors; i++)
        if (strcmp(cfg->wallpaper_monitors[i].name, name) == 0)
            return &cfg->wallpaper_monitors[i];
    if (cfg->nwallpaper_monitors >= MAX_WALLPAPER_MONITORS) return NULL;
    WallpaperMonitorCfg *m = &cfg->wallpaper_monitors[cfg->nwallpaper_monitors++];
    memset(m, 0, sizeof(*m));
    set_str(m->name, sizeof(m->name), name);
    return m;
}

static void widget_put(WidgetTypeCfg *w, const char *key, const char *val) {
    for (int i = 0; i < w->nkeys; i++) {
        if (strcmp(w->keys[i], key) == 0) {
            set_str(w->vals[i], sizeof(w->vals[i]), val);
            return;
        }
    }
    if (w->nkeys >= MAX_WIDGET_OPTS) return;
    set_str(w->keys[w->nkeys], sizeof(w->keys[w->nkeys]), key);
    set_str(w->vals[w->nkeys], sizeof(w->vals[w->nkeys]), val);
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

static void bar_set(BarCfg *b, const char *section, const char *key, const char *val) {
    if (strcmp(key, "output") == 0) set_str(b->output, sizeof(b->output), val);
    else if (strcmp(key, "position") == 0) set_str(b->position, sizeof(b->position), val);
    else if (strcmp(key, "height") == 0) b->height = parse_int(val);
    else if (strcmp(key, "layer") == 0) set_str(b->layer, sizeof(b->layer), val);
    else if (strcmp(key, "left") == 0) parse_string_array(val, &b->left, &b->nleft, &b->left_cap);
    else if (strcmp(key, "center") == 0) parse_string_array(val, &b->center, &b->ncenter, &b->center_cap);
    else if (strcmp(key, "right") == 0) parse_string_array(val, &b->right, &b->nright, &b->right_cap);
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
    else warn_ignored("toast", key);
}

static void lua_set(Config *cfg, const char *section, const char *key, const char *val) {
    if (strcmp(key, "dir") == 0) set_str(cfg->lua_dir, sizeof(cfg->lua_dir), val);
    else warn_ignored(section, key);
}

/* ------------------------------------------------------------------ */
/* Load                                                                */
/* ------------------------------------------------------------------ */

bool config_load(ConfigStore *store, const char *path, char *err, size_t errlen) {
    Config *cfg = &store->cfg;
    config_defaults(cfg);

    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(err, errlen, "cannot open config file: %s", path);
        return false;
    }

    char *section = NULL;         /* current section name (malloc) */
    char line[2048];
    int lineno = 0;
    bool ok = true;

    while (fgets(line, sizeof(line), f)) {
        lineno++;
        char *s = line;
        /* strip comments (not inside quotes) */
        bool inq = false;
        for (char *p = s; *p; p++) {
            if (*p == '"' && (p == s || p[-1] != '\\')) inq = !inq;
            if (*p == '#' && !inq) { *p = '\0'; break; }
        }
        s = trim(s);
        if (!*s) continue;

        if (*s == '[') {
            char *end = strchr(s, ']');
            if (!end) {
                snprintf(err, errlen, "line %d: missing ']'", lineno);
                ok = false;
                break;
            }
            *end = '\0';
            free(section);
            section = strdup(trim(s + 1));
            continue;
        }

        char *eq = strchr(s, '=');
        if (!eq) {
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
        char vbuf[768];
        unquote(val, vbuf, sizeof(vbuf));
        val = vbuf;
        if (!*key) {
            snprintf(err, errlen, "line %d: empty key", lineno);
            ok = false;
            break;
        }

        char sec[128] = "general";
        if (section) set_str(sec, sizeof(sec), section);

        if (strcmp(sec, "general") == 0) {
            general_set(cfg, key, val);
        } else if (strncmp(sec, "bar-", 4) == 0) {
            int idx = atoi(sec + 4);
            if (idx < 1 || idx > MAX_BARS) {
                snprintf(err, errlen, "line %d: invalid bar section [%s]", lineno, sec);
                ok = false;
                break;
            }
            BarCfg *b = bar_slot(cfg, idx - 1);
            if (idx - 1 == cfg->nbar - 1 && cfg->bars[idx - 1].height == 0)
                bar_defaults(b, idx - 1);
            bar_set(b, sec, key, val);
        } else if (strncmp(sec, "widget.", 7) == 0) {
            WidgetTypeCfg *w = widget_slot(cfg, sec + 7);
            if (w) {
                char v[128];
                unquote(val, v, sizeof(v));
                widget_put(w, key, v);
            }
        } else if (strcmp(sec, "wallpaper") == 0) {
            char v[256];
            unquote(val, v, sizeof(v));
            wallpaper_set(&cfg->wallpaper, sec, key, v);
        } else if (strncmp(sec, "wallpaper.", 10) == 0) {
            WallpaperMonitorCfg *m = wallpaper_mon_slot(cfg, sec + 10);
            if (m) {
                char v[256];
                unquote(val, v, sizeof(v));
                wallpaper_mon_set(m, sec, key, v);
            }
        } else if (strcmp(sec, "notifications") == 0) {
            notifications_set(cfg, key, val);
        } else if (strcmp(sec, "toast") == 0) {
            toast_set(cfg, key, val);
        } else if (strcmp(sec, "lua") == 0) {
            lua_set(cfg, sec, key, val);
        } else {
            /* accept and ignore old 0.1 sections */
            warn_ignored(sec, key);
        }
    }

    free(section);
    fclose(f);
    if (!ok) {
        /* Roll back any widget lists parsed before the syntax error. */
        config_clear_widget_lists(cfg);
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
        cfg->nbar = 1;
    }
    for (int i = 0; i < cfg->nbar; i++) {
        if (cfg->bars[i].height == 0) bar_defaults(&cfg->bars[i], i);
    }
    if (cfg->nbar >= 1 && cfg->bars[0].height != 0 &&
        cfg->bars[0].nleft == 0 && cfg->bars[0].ncenter == 0 &&
        cfg->bars[0].nright == 0) {
        BarCfg *b = &cfg->bars[0];
        side_append(&b->left, &b->nleft, &b->left_cap, "taglist");
        side_append(&b->center, &b->ncenter, &b->center_cap, "taskbar");
        side_append(&b->right, &b->nright, &b->right_cap, "clock");
        side_append(&b->right, &b->nright, &b->right_cap, "date");
        side_append(&b->right, &b->nright, &b->right_cap, "sysmon");
        side_append(&b->right, &b->nright, &b->right_cap, "tray");
    }

    if (!config_validate(cfg, err, errlen)) {
        /* Invalid config: release everything this load allocated so callers
         * (SIGHUP reload) can keep the previous config without leaking. */
        config_clear_widget_lists(cfg);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Validation                                                          */
/* ------------------------------------------------------------------ */

bool config_validate(const Config *cfg, char *err, size_t errlen) {
    if (!cfg->font[0]) {
        snprintf(err, errlen, "[general] font must not be empty");
        return false;
    }
    if (cfg->refresh_interval_ms < 100) {
        snprintf(err, errlen, "[general] refresh_interval_ms must be >= 100");
        return false;
    }
    if (cfg->nbar < 1 || cfg->nbar > MAX_BARS) {
        snprintf(err, errlen, "need 1..%d bars, got %d", MAX_BARS, cfg->nbar);
        return false;
    }
    for (int i = 0; i < cfg->nbar; i++) {
        const BarCfg *b = &cfg->bars[i];
        if (b->height < 8 || b->height > 512) {
            snprintf(err, errlen, "[bar-%d] height must be 8..512", i + 1);
            return false;
        }
        if (strcmp(b->position, "top") && strcmp(b->position, "bottom")) {
            snprintf(err, errlen, "[bar-%d] position must be top|bottom", i + 1);
            return false;
        }
        if (strcmp(b->layer, "top") && strcmp(b->layer, "bottom") &&
            strcmp(b->layer, "overlay") && strcmp(b->layer, "background")) {
            snprintf(err, errlen, "[bar-%d] layer must be top|bottom|overlay", i + 1);
            return false;
        }
        if (b->padding < 0 || b->padding > 64 || b->spacing < 0 || b->spacing > 64) {
            snprintf(err, errlen, "[bar-%d] padding/spacing out of range", i + 1);
            return false;
        }
        if (b->hover_radius < 0 || b->hover_radius > 64) {
            snprintf(err, errlen, "[bar-%d] hover_radius must be 0..64", i + 1);
            return false;
        }
        if (b->hover_margin_x < 0 || b->hover_margin_x > 32) {
            snprintf(err, errlen, "[bar-%d] hover_margin_x must be 0..32", i + 1);
            return false;
        }
        if (b->hover_margin_y < 0 || b->hover_margin_y > 32) {
            snprintf(err, errlen, "[bar-%d] hover_margin_y must be 0..32", i + 1);
            return false;
        }
        if (b->pill_margin_x < 0 || b->pill_margin_x > 32) {
            snprintf(err, errlen, "[bar-%d] pill_margin_x must be 0..32", i + 1);
            return false;
        }
        if (b->pill_margin_y < 0 || b->pill_margin_y > 32) {
            snprintf(err, errlen, "[bar-%d] pill_margin_y must be 0..32", i + 1);
            return false;
        }
        if (b->border_width < 1 || b->border_width > 8) {
            snprintf(err, errlen, "[bar-%d] border_width must be 1..8", i + 1);
            return false;
        }
    }
    if (strcmp(cfg->wallpaper.effect, "fade") &&
        strcmp(cfg->wallpaper.effect, "slide-left") &&
        strcmp(cfg->wallpaper.effect, "slide-up") &&
        strcmp(cfg->wallpaper.effect, "wipe") &&
        strcmp(cfg->wallpaper.effect, "none")) {
        snprintf(err, errlen, "[wallpaper] effect must be fade|slide-left|slide-up|wipe|none");
        return false;
    }
    if (strcmp(cfg->wallpaper.mode, "fill") &&
        strcmp(cfg->wallpaper.mode, "fit") &&
        strcmp(cfg->wallpaper.mode, "stretch")) {
        snprintf(err, errlen, "[wallpaper] mode must be fill|fit|stretch");
        return false;
    }
    if (strcmp(cfg->wallpaper.order, "shuffle") &&
        strcmp(cfg->wallpaper.order, "sequential")) {
        snprintf(err, errlen, "[wallpaper] order must be shuffle|sequential");
        return false;
    }
    if (cfg->wallpaper.animation_ms < 0 || cfg->wallpaper.animation_ms > 10000) {
        snprintf(err, errlen, "[wallpaper] animation_ms must be 0..10000");
        return false;
    }
    if (strcmp(cfg->toast.position, "top-left") &&
        strcmp(cfg->toast.position, "top-center") &&
        strcmp(cfg->toast.position, "top-right") &&
        strcmp(cfg->toast.position, "bottom-left") &&
        strcmp(cfg->toast.position, "bottom-center") &&
        strcmp(cfg->toast.position, "bottom-right")) {
        snprintf(err, errlen,
                 "[toast] position must be top-left|top-center|top-right|"
                 "bottom-left|bottom-center|bottom-right");
        return false;
    }
    if (cfg->toast.margin < 0 || cfg->toast.margin > 128) {
        snprintf(err, errlen, "[toast] margin must be 0..128");
        return false;
    }
    if (cfg->toast.width < 160 || cfg->toast.width > 800) {
        snprintf(err, errlen, "[toast] width must be 160..800");
        return false;
    }
    if (cfg->toast.max_visible < 1 || cfg->toast.max_visible > 8) {
        snprintf(err, errlen, "[toast] max_visible must be 1..8");
        return false;
    }
    return true;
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
