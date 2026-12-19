/* theme.c — load GTK or Qt colour palettes for the bar.
 *
 * GTK: parses "@define-color name #rrggbb;" lines from the user's
 * ~/.config/gtk-3.0 / gtk-4.0 css files and from the active theme directory.
 * Qt:  parses ~/.config/kdeglobals [Colors:Window]/[Colors:Selection]/...
 *
 * The palette then shows up in two ways:
 *  - "@bg"/"@fg"/"@sel"/… tokens can be used in any colour option;
 *  - mbar's built-in default colours (e.g. bar background "#201b14e6") are
 *    mapped onto the palette so the bar follows the desktop theme without
 *    editing every widget option.
 */

#include "theme.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"

#define MAP_MAX 160
#define TH_NAME_MAX 96
#define TH_VAL_MAX 12

typedef struct {
    char name[TH_NAME_MAX];
    char val[TH_VAL_MAX];
} PaletteEntry;

static struct {
    bool active;
    char source[8];
    char bg[TH_VAL_MAX];
    char fg[TH_VAL_MAX];
    char base[TH_VAL_MAX];
    char sel_bg[TH_VAL_MAX];
    char sel_fg[TH_VAL_MAX];
    char border[TH_VAL_MAX];
    char muted[TH_VAL_MAX];
    PaletteEntry map[MAP_MAX];
    int n;
} P;

/* ------------------------------------------------------------------ */
/* Small colour helpers                                               */
/* ------------------------------------------------------------------ */

static bool parse_rgb(const char *s, int *r, int *g, int *b, int *a) {
    if (!s) return false;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') {
        s++;
        size_t len = strcspn(s, " ;\t\r\n");
        unsigned v[8] = { 0 };
        int n = 0;
        if (len == 3 || len == 4) {
            for (size_t i = 0; i < len; i++) {
                if (!isxdigit((unsigned char)s[i])) return false;
                int d = isdigit((unsigned char)s[i]) ? s[i] - '0'
                          : tolower((unsigned char)s[i]) - 'a' + 10;
                v[n++] = (unsigned)(d * 17);
            }
        } else if (len == 6 || len == 8) {
            for (size_t i = 0; i + 1 < len; i += 2) {
                if (!isxdigit((unsigned char)s[i]) ||
                    !isxdigit((unsigned char)s[i + 1])) return false;
                char tmp[3] = { s[i], s[i + 1], 0 };
                v[n++] = (unsigned)strtoul(tmp, NULL, 16);
            }
        } else {
            return false;
        }
        *r = (int)v[0];
        *g = (int)(n > 1 ? v[1] : v[0]);
        *b = (int)(n > 2 ? v[2] : v[0]);
        *a = (int)(n > 3 ? v[3] : 255);
        return true;
    }
    if (!strncmp(s, "rgb", 3)) {
        int rr = 0, gg = 0, bb = 0, aa = 255;
        double af = 1.0;
        if (sscanf(s, "rgba(%d,%d,%d,%lf", &rr, &gg, &bb, &af) == 4) {
            if (af <= 1.0) af *= 255.0;
            if (af < 0.0) af = 0.0;
            if (af > 255.0) af = 255.0;
            *r = rr; *g = gg; *b = bb; *a = (int)(af + 0.5);
            return true;
        }
        if (sscanf(s, "rgb(%d,%d,%d", &rr, &gg, &bb) == 3) {
            *r = rr; *g = gg; *b = bb; *a = aa;
            return true;
        }
        return false;
    }
    /* KDE format: "R,G,B" (0..255). */
    {
        int rr = 0, gg = 0, bb = 0, aa = 255;
        if (sscanf(s, "%d,%d,%d,%d", &rr, &gg, &bb, &aa) >= 3) {
            *r = rr; *g = gg; *b = bb; *a = aa;
            return true;
        }
    }
    return false;
}

static void fmt_hex(char *out, size_t len, int r, int g, int b, int a) {
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (b < 0) b = 0;
    if (b > 255) b = 255;
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    if (a == 255)
        snprintf(out, len, "#%02x%02x%02x", r, g, b);
    else
        snprintf(out, len, "#%02x%02x%02x%02x", r, g, b, a);
}

/* Blend two #rrggbb colours: t=0 -> a, t=1 -> b. Keeps a's alpha. */
static void mix_hex(char *out, size_t len, const char *ac, const char *bc,
                    double t) {
    int ar, ag, ab, aa, br, bg, bb, ba;
    if (!parse_rgb(ac, &ar, &ag, &ab, &aa) ||
        !parse_rgb(bc, &br, &bg, &bb, &ba)) {
        snprintf(out, len, "%s", ac);
        return;
    }
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    fmt_hex(out, len,
            (int)(ar + (br - ar) * t),
            (int)(ag + (bg - ag) * t),
            (int)(ab + (bb - ab) * t), aa);
}

static void set_alpha(char *out, size_t len, const char *hex, int alpha) {
    int r, g, b, a;
    if (!parse_rgb(hex, &r, &g, &b, &a)) {
        snprintf(out, len, "%s", hex);
        return;
    }
    fmt_hex(out, len, r, g, b, alpha);
}

/* ------------------------------------------------------------------ */
/* Palette map                                                        */
/* ------------------------------------------------------------------ */

static void map_add(const char *name, int len, const char *val) {
    if (P.n >= MAP_MAX || len <= 0 || len >= TH_NAME_MAX) return;
    for (int i = 0; i < P.n; i++)
        if (!strncmp(P.map[i].name, name, (size_t)len) &&
            P.map[i].name[len] == '\0')
            return; /* already defined (first definition wins) */
    snprintf(P.map[P.n].name, TH_NAME_MAX, "%.*s", len, name);
    snprintf(P.map[P.n].val, TH_VAL_MAX, "%s", val);
    P.n++;
}

/* Find the colour for a token prefix, e.g. "theme_bg_color"; the bare name
 * wins over suffixed variants (Breeze defines theme_bg_color_breeze). */
static const char *map_find(const char *prefix) {
    size_t plen = strlen(prefix);
    const char *best = NULL;
    size_t best_len = 0;
    for (int i = 0; i < P.n; i++) {
        if (strncmp(P.map[i].name, prefix, plen) != 0) continue;
        size_t nlen = strlen(P.map[i].name);
        if (nlen == plen) return P.map[i].val;
        if (!best || nlen < best_len) {
            best = P.map[i].val;
            best_len = nlen;
        }
    }
    return best;
}

static const char *find_any(const char *const *prefixes, int n,
                            const char *fallback) {
    for (int i = 0; i < n; i++) {
        const char *v = map_find(prefixes[i]);
        if (v && v[0]) return v;
    }
    return fallback;
}

/* ------------------------------------------------------------------ */
/* CSS / kdeglobals parsing                                           */
/* ------------------------------------------------------------------ */

static void parse_css_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char *p = strstr(line, "@define-color");
        if (!p) continue;
        p += strlen("@define-color");
        while (*p && isspace((unsigned char)*p)) p++;
        char *name = p;
        while (*p && !isspace((unsigned char)*p) && *p != ';') p++;
        int nlen = (int)(p - name);
        while (*p && (isspace((unsigned char)*p) || *p == ':')) p++;
        char val[64];
        size_t vo = 0;
        while (*p && *p != ';' && *p != '\n' &&
               vo + 1 < sizeof(val)) {
            if (!isspace((unsigned char)*p)) val[vo++] = *p;
            p++;
        }
        val[vo] = '\0';
        int r, g, b, a;
        if (nlen > 0 && vo > 0 && parse_rgb(val, &r, &g, &b, &a)) {
            char hex[TH_VAL_MAX];
            fmt_hex(hex, sizeof(hex), r, g, b, a);
            map_add(name, nlen, hex);
        }
    }
    fclose(f);
}

static bool file_exists(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    fclose(f);
    return true;
}

static void load_gtk(void) {
    const char *home = getenv("HOME");
    if (!home) home = "";
    char path[512];

    /* The user's own overrides first: gtk-3.0 then gtk-4.0. */
    const char *dirs[] = { "gtk-3.0", "gtk-4.0" };
    const char *files[] = { "gtk.css", "colors.css" };
    for (int d = 0; d < 2; d++) {
        for (int f = 0; f < 2; f++) {
            snprintf(path, sizeof(path), "%s/.config/%s/%s", home, dirs[d],
                     files[f]);
            parse_css_file(path);
        }
    }

    /* Active theme name from gtk-3.0 settings.ini / gtk-4.0, else GTK_THEME. */
    char theme[96] = "";
    for (int d = 0; d < 2 && !theme[0]; d++) {
        snprintf(path, sizeof(path), "%s/.config/%s/settings.ini", home,
                 dirs[d]);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *eq = strchr(line, '=');
            if (eq && strstr(line, "gtk-theme-name") == line) {
                char *v = eq + 1;
                while (*v && isspace((unsigned char)*v)) v++;
                char *e = v + strlen(v);
                while (e > v && isspace((unsigned char)e[-1])) e--;
                snprintf(theme, sizeof(theme), "%.*s", (int)(e - v), v);
                break;
            }
        }
        fclose(f);
    }
    const char *env_theme = getenv("GTK_THEME");
    if (!theme[0] && env_theme && env_theme[0]) {
        snprintf(theme, sizeof(theme), "%s", env_theme);
        char *colon = strchr(theme, ':');
        if (colon) *colon = '\0';
    }

    if (theme[0]) {
        const char *tdirs[] = { "/usr/share/themes/%s/gtk-3.0",
                                "/usr/share/themes/%s/gtk-4.0",
                                "/usr/local/share/themes/%s/gtk-3.0" };
        for (int t = 0; t < 3; t++) {
            for (int f = 0; f < 2; f++) {
                snprintf(path, sizeof(path), tdirs[t], theme);
                strncat(path, "/", sizeof(path) - strlen(path) - 1);
                strncat(path, files[f], sizeof(path) - strlen(path) - 1);
                parse_css_file(path);
            }
        }
    }
}

/* kdeglobals: [Colors:Window] BackgroundNormal=35,38,41 etc. */
static void load_qt(void) {
    const char *home = getenv("HOME");
    if (!home) home = "";
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/kdeglobals", home);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char section[96] = "";
    char line[512];
    char win_bg[TH_VAL_MAX] = "", win_fg[TH_VAL_MAX] = "";
    char sel_bg[TH_VAL_MAX] = "", sel_fg[TH_VAL_MAX] = "";
    char view_bg[TH_VAL_MAX] = "", btn_bg[TH_VAL_MAX] = "";
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '[') {
            char *e = strchr(p, ']');
            if (e) snprintf(section, sizeof(section), "%.*s",
                            (int)(e - p - 1), p + 1);
            continue;
        }
        char *eq = strchr(p, '=');
        if (!eq) continue;
        char key[96];
        snprintf(key, sizeof(key), "%.*s", (int)(eq - p), p);
        char *v = eq + 1;
        while (*v && isspace((unsigned char)*v)) v++;
        char *e = v + strlen(v);
        while (e > v && isspace((unsigned char)e[-1])) e--;
        char val[64];
        snprintf(val, sizeof(val), "%.*s", (int)(e - v), v);
        int r, g, b, a;
        if (!parse_rgb(val, &r, &g, &b, &a)) continue;
        char hex[TH_VAL_MAX];
        fmt_hex(hex, sizeof(hex), r, g, b, a);
        if (!strcmp(section, "Colors:Window")) {
            if (!strcmp(key, "BackgroundNormal")) snprintf(win_bg, sizeof(win_bg), "%s", hex);
            else if (!strcmp(key, "ForegroundNormal")) snprintf(win_fg, sizeof(win_fg), "%s", hex);
        } else if (!strcmp(section, "Colors:Selection")) {
            if (!strcmp(key, "BackgroundNormal")) snprintf(sel_bg, sizeof(sel_bg), "%s", hex);
            else if (!strcmp(key, "ForegroundNormal")) snprintf(sel_fg, sizeof(sel_fg), "%s", hex);
        } else if (!strcmp(section, "Colors:View")) {
            if (!strcmp(key, "BackgroundNormal")) snprintf(view_bg, sizeof(view_bg), "%s", hex);
        } else if (!strcmp(section, "Colors:Button")) {
            if (!strcmp(key, "BackgroundNormal")) snprintf(btn_bg, sizeof(btn_bg), "%s", hex);
        }
    }
    fclose(f);
    if (win_bg[0]) snprintf(P.bg, sizeof(P.bg), "%s", win_bg);
    if (win_fg[0]) snprintf(P.fg, sizeof(P.fg), "%s", win_fg);
    if (view_bg[0]) snprintf(P.base, sizeof(P.base), "%s", view_bg);
    else if (btn_bg[0]) snprintf(P.base, sizeof(P.base), "%s", btn_bg);
    if (sel_bg[0]) snprintf(P.sel_bg, sizeof(P.sel_bg), "%s", sel_bg);
    if (sel_fg[0]) snprintf(P.sel_fg, sizeof(P.sel_fg), "%s", sel_fg);
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

static void finish_palette(const char *source) {
    snprintf(P.source, sizeof(P.source), "%s", source);
    if (!P.bg[0]) snprintf(P.bg, sizeof(P.bg), "#202326");
    if (!P.fg[0]) snprintf(P.fg, sizeof(P.fg), "#fcfcfc");
    if (!P.base[0]) snprintf(P.base, sizeof(P.base), "%s", P.bg);
    if (!P.sel_bg[0]) snprintf(P.sel_bg, sizeof(P.sel_bg), "#3daee9");
    if (!P.sel_fg[0]) snprintf(P.sel_fg, sizeof(P.sel_fg), "%s", P.fg);
    if (!P.border[0]) mix_hex(P.border, sizeof(P.border), P.bg, P.fg, 0.18);
    if (!P.muted[0]) mix_hex(P.muted, sizeof(P.muted), P.fg, P.bg, 0.42);
    P.active = true;
}

void theme_load(const char *source) {
    memset(&P, 0, sizeof(P));
    if (!source || !strcmp(source, "none") || !source[0]) return;

    bool want_gtk = !strcmp(source, "gtk");
    bool want_qt = !strcmp(source, "qt");
    bool auto_mode = !strcmp(source, "auto");

    if (want_gtk || auto_mode) load_gtk();
    if (want_qt || (auto_mode && P.n == 0)) {
        /* Qt palette as a fallback for auto, or as the requested source. */
        const char *home = getenv("HOME");
        char cfg[512];
        snprintf(cfg, sizeof(cfg), "%s/.config/kdeglobals", home ? home : "");
        if (want_qt || file_exists(cfg)) load_qt();
    }

    if (want_qt) {
        /* Map any palette we loaded from kdeglobals. */
        finish_palette("qt");
        return;
    }
    if (P.n > 0) {
        const char *bgs[] = { "theme_bg_color", "window_bg_color",
                              "theme_base_color" };
        const char *fgs[] = { "theme_fg_color", "window_fg_color",
                              "theme_text_color" };
        const char *sels[] = { "theme_selected_bg_color", "accent_bg_color",
                               "accent_color" };
        const char *selfs[] = { "theme_selected_fg_color", "accent_fg_color" };
        const char *bases[] = { "theme_base_color", "view_bg_color" };
        const char *borders[] = { "borders", "border_color" };
        const char *muteds[] = { "insensitive_fg_color",
                                 "theme_unfocused_fg_color" };
        const char *v;
        if ((v = find_any(bgs, 3, NULL))) snprintf(P.bg, sizeof(P.bg), "%s", v);
        if ((v = find_any(fgs, 3, NULL))) snprintf(P.fg, sizeof(P.fg), "%s", v);
        if ((v = find_any(sels, 3, NULL))) snprintf(P.sel_bg, sizeof(P.sel_bg), "%s", v);
        if ((v = find_any(selfs, 2, NULL))) snprintf(P.sel_fg, sizeof(P.sel_fg), "%s", v);
        if ((v = find_any(bases, 2, NULL))) snprintf(P.base, sizeof(P.base), "%s", v);
        if ((v = find_any(borders, 2, NULL))) snprintf(P.border, sizeof(P.border), "%s", v);
        if ((v = find_any(muteds, 2, NULL))) snprintf(P.muted, sizeof(P.muted), "%s", v);
        finish_palette(want_gtk ? "gtk" : "auto");
        return;
    }
    if (auto_mode) {
        /* Nothing to read: stay inactive so the default look is unchanged. */
        memset(&P, 0, sizeof(P));
        return;
    }
    finish_palette(want_gtk ? "gtk" : "qt");
}

bool theme_active(void) { return P.active; }

const char *theme_source(void) { return P.active ? P.source : "none"; }

/* Map mbar's built-in defaults onto the palette. Custom config colours are
 * returned untouched. */
static char mapped[TH_VAL_MAX];

const char *theme_color(const char *in) {
    if (!in || !P.active) return in;
    if (in[0] == '@') {
        const char *t = in + 1;
        if (!strcmp(t, "bg")) return P.bg;
        if (!strcmp(t, "fg")) return P.fg;
        if (!strcmp(t, "base")) return P.base;
        if (!strcmp(t, "sel") || !strcmp(t, "accent") || !strcmp(t, "sel_bg"))
            return P.sel_bg;
        if (!strcmp(t, "sel_fg")) return P.sel_fg;
        if (!strcmp(t, "border")) return P.border;
        if (!strcmp(t, "muted")) return P.muted;
        return in;
    }
    /* Built-in defaults used across the widgets. */
    if (!strcmp(in, "#201b14e6") || !strcmp(in, "#201b14f2")) {
        set_alpha(mapped, sizeof(mapped), P.bg, 230);
        return mapped;
    }
    if (!strcmp(in, "#201b14f5") || !strcmp(in, "#1d1a16f5")) {
        set_alpha(mapped, sizeof(mapped), P.bg, 245);
        return mapped;
    }
    if (!strcmp(in, "#201b14") || !strcmp(in, "#1d1a16")) return P.bg;
    if (!strcmp(in, "#ffffff") || !strcmp(in, "#e0e0e0") ||
        !strcmp(in, "#d4d4d4") || !strcmp(in, "#fcfcfc"))
        return P.fg;
    if (!strcmp(in, "#a0a0a0") || !strcmp(in, "#9a9a9a") ||
        !strcmp(in, "#808080") || !strcmp(in, "#6b6b6b") ||
        !strcmp(in, "#6a6a6a") || !strcmp(in, "#686a6c"))
        return P.muted;
    if (!strcmp(in, "#3a3a3aff")) {
        mix_hex(mapped, sizeof(mapped), P.bg, P.fg, 0.10);
        return mapped;
    }
    if (!strcmp(in, "#4a4a4aff")) return P.sel_bg;
    if (!strcmp(in, "#83e0f2")) return P.sel_bg;
    if (!strcmp(in, "#333333") || !strcmp(in, "#333333ff") ||
        !strcmp(in, "#4c4e51"))
        return P.border;
    return in;
}
