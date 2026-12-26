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

#define MAP_MAX 160
#define TH_NAME_MAX 96
#define TH_VAL_MAX 12

typedef enum {
    THEME_SLOT_BG = 0,
    THEME_SLOT_FG,
    THEME_SLOT_BASE,
    THEME_SLOT_SEL_BG,
    THEME_SLOT_SEL_FG,
    THEME_SLOT_BORDER,
    THEME_SLOT_MUTED,
    THEME_SLOT_BG_230,
    THEME_SLOT_BG_245,
    THEME_SLOT_MIX_BG_FG_10,
    THEME_SLOT_DD_BG,
    THEME_SLOT_CARD_BG,
    THEME_SLOT_CARD_BORDER,
    THEME_SLOT_DD_HEADER,
    THEME_SLOT_DD_TEXT,
    THEME_SLOT_DD_TEXT_DIM,
    THEME_SLOT_DD_HOVER,
    THEME_SLOT_DD_TRACK,
    THEME_SLOT_DANGER,
    THEME_SLOT_DANGER_BG,
    THEME_SLOT_WARN,
    THEME_SLOT_COUNT
} ThemeSlot;

typedef struct {
    uint8_t r, g, b, a;
} Rgba8;

typedef struct {
    char name[TH_NAME_MAX];
    Rgba8 val;
} PaletteEntry;

typedef struct {
    const char *key;
    ThemeSlot slot;
} SlotMapEntry;

static const SlotMapEntry TOKEN_MAP[] = {
    { "bg",     THEME_SLOT_BG },
    { "fg",     THEME_SLOT_FG },
    { "base",   THEME_SLOT_BASE },
    { "sel",    THEME_SLOT_SEL_BG },
    { "accent", THEME_SLOT_SEL_BG },
    { "sel_bg", THEME_SLOT_SEL_BG },
    { "sel_fg", THEME_SLOT_SEL_FG },
    { "border",      THEME_SLOT_BORDER },
    { "muted",       THEME_SLOT_MUTED },
    { "dd_bg",       THEME_SLOT_DD_BG },
    { "card_bg",     THEME_SLOT_CARD_BG },
    { "card_border", THEME_SLOT_CARD_BORDER },
    { "dd_header",   THEME_SLOT_DD_HEADER },
    { "dd_text",     THEME_SLOT_DD_TEXT },
    { "dd_text_dim", THEME_SLOT_DD_TEXT_DIM },
    { "dd_hover",    THEME_SLOT_DD_HOVER },
    { "dd_track",    THEME_SLOT_DD_TRACK },
    { "danger",      THEME_SLOT_DANGER },
    { "danger_bg",   THEME_SLOT_DANGER_BG },
    { "warn",        THEME_SLOT_WARN },
};

static const SlotMapEntry LEGACY_HEX_MAP[] = {
    { "#201b14e6", THEME_SLOT_BG_230 },
    { "#201b14f2", THEME_SLOT_BG_230 },
    { "#201b14f5", THEME_SLOT_BG_245 },
    { "#1d1a16f5", THEME_SLOT_BG_245 },
    { "#201b14",   THEME_SLOT_BG },
    { "#1d1a16",   THEME_SLOT_BG },
    { "#ffffff",   THEME_SLOT_FG },
    { "#e0e0e0",   THEME_SLOT_FG },
    { "#d4d4d4",   THEME_SLOT_FG },
    { "#fcfcfc",   THEME_SLOT_FG },
    { "#a0a0a0",   THEME_SLOT_MUTED },
    { "#9a9a9a",   THEME_SLOT_MUTED },
    { "#808080",   THEME_SLOT_MUTED },
    { "#6b6b6b",   THEME_SLOT_MUTED },
    { "#6a6a6a",   THEME_SLOT_MUTED },
    { "#686a6c",   THEME_SLOT_MUTED },
    { "#3a3a3aff", THEME_SLOT_MIX_BG_FG_10 },
    { "#4a4a4aff", THEME_SLOT_SEL_BG },
    { "#83e0f2",   THEME_SLOT_SEL_BG },
    { "#333333",   THEME_SLOT_BORDER },
    { "#333333ff", THEME_SLOT_BORDER },
    { "#4c4e51",   THEME_SLOT_BORDER },
};

/* Sensible built-in mbar defaults used for @tokens when theme = "none". */
static const char *const DEFAULT_HEX[THEME_SLOT_COUNT] = {
    [THEME_SLOT_BG]           = "#201b14e6",
    [THEME_SLOT_FG]           = "#ffffff",
    [THEME_SLOT_BASE]         = "#1d1a16f5",
    [THEME_SLOT_SEL_BG]       = "#83e0f2",
    [THEME_SLOT_SEL_FG]       = "#201b14",
    [THEME_SLOT_BORDER]       = "#333333",
    [THEME_SLOT_MUTED]        = "#a0a0a0",
    [THEME_SLOT_BG_230]       = "#201b14e6",
    [THEME_SLOT_BG_245]       = "#201b14f5",
    [THEME_SLOT_MIX_BG_FG_10] = "#36312be6",
    [THEME_SLOT_DD_BG]        = "#181512f2",
    [THEME_SLOT_CARD_BG]      = "#26211cff",
    [THEME_SLOT_CARD_BORDER]  = "#ffffff14",
    [THEME_SLOT_DD_HEADER]    = "#a09b94",
    [THEME_SLOT_DD_TEXT]      = "#e6e4e0",
    [THEME_SLOT_DD_TEXT_DIM]  = "#9a958e",
    [THEME_SLOT_DD_HOVER]     = "#ffffff1a",
    [THEME_SLOT_DD_TRACK]     = "#ffffff20",
    [THEME_SLOT_DANGER]       = "#e06c75",
    [THEME_SLOT_DANGER_BG]    = "#e06c752e",
    [THEME_SLOT_WARN]         = "#e5c07b",
};

static const Rgba DEFAULT_RGBA[THEME_SLOT_COUNT] = {
    [THEME_SLOT_BG]           = { 0x20 / 255.0, 0x1b / 255.0, 0x14 / 255.0, 0xe6 / 255.0 },
    [THEME_SLOT_FG]           = { 1.0,          1.0,          1.0,          1.0          },
    [THEME_SLOT_BASE]         = { 0x1d / 255.0, 0x1a / 255.0, 0x16 / 255.0, 0xf5 / 255.0 },
    [THEME_SLOT_SEL_BG]       = { 0x83 / 255.0, 0xe0 / 255.0, 0xf2 / 255.0, 1.0          },
    [THEME_SLOT_SEL_FG]       = { 0x20 / 255.0, 0x1b / 255.0, 0x14 / 255.0, 1.0          },
    [THEME_SLOT_BORDER]       = { 0x33 / 255.0, 0x33 / 255.0, 0x33 / 255.0, 1.0          },
    [THEME_SLOT_MUTED]        = { 0xa0 / 255.0, 0xa0 / 255.0, 0xa0 / 255.0, 1.0          },
    [THEME_SLOT_BG_230]       = { 0x20 / 255.0, 0x1b / 255.0, 0x14 / 255.0, 230.0 / 255.0 },
    [THEME_SLOT_BG_245]       = { 0x20 / 255.0, 0x1b / 255.0, 0x14 / 255.0, 245.0 / 255.0 },
    [THEME_SLOT_MIX_BG_FG_10] = { 0x36 / 255.0, 0x31 / 255.0, 0x2b / 255.0, 0xe6 / 255.0 },
    [THEME_SLOT_DD_BG]        = { 0x18 / 255.0, 0x15 / 255.0, 0x12 / 255.0, 0xf2 / 255.0 },
    [THEME_SLOT_CARD_BG]      = { 0x26 / 255.0, 0x21 / 255.0, 0x1c / 255.0, 1.0          },
    [THEME_SLOT_CARD_BORDER]  = { 1.0,          1.0,          1.0,          0x14 / 255.0 },
    [THEME_SLOT_DD_HEADER]    = { 0xa0 / 255.0, 0x9b / 255.0, 0x94 / 255.0, 1.0          },
    [THEME_SLOT_DD_TEXT]      = { 0xe6 / 255.0, 0xe4 / 255.0, 0xe0 / 255.0, 1.0          },
    [THEME_SLOT_DD_TEXT_DIM]  = { 0x9a / 255.0, 0x95 / 255.0, 0x8e / 255.0, 1.0          },
    [THEME_SLOT_DD_HOVER]     = { 1.0,          1.0,          1.0,          0x1a / 255.0 },
    [THEME_SLOT_DD_TRACK]     = { 1.0,          1.0,          1.0,          0x20 / 255.0 },
    [THEME_SLOT_DANGER]       = { 0xe0 / 255.0, 0x6c / 255.0, 0x75 / 255.0, 1.0          },
    [THEME_SLOT_DANGER_BG]    = { 0xe0 / 255.0, 0x6c / 255.0, 0x75 / 255.0, 0x2e / 255.0 },
    [THEME_SLOT_WARN]         = { 0xe5 / 255.0, 0xc0 / 255.0, 0x7b / 255.0, 1.0          },
};

static struct {
    bool active;
    char source[8];
    bool has_raw[THEME_SLOT_COUNT];
    Rgba8 raw[THEME_SLOT_COUNT];
    Rgba rgba[THEME_SLOT_COUNT];
    char hex[THEME_SLOT_COUNT][TH_VAL_MAX];
    PaletteEntry map[MAP_MAX];
    int n;
} P;

static uint64_t g_theme_gen = 1;

/* ------------------------------------------------------------------ */
/* Small colour helpers                                               */
/* ------------------------------------------------------------------ */

static inline int hex_nibble(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

static inline Rgba rgba8_to_rgba(Rgba8 c) {
    return (Rgba){
        .r = c.r / 255.0,
        .g = c.g / 255.0,
        .b = c.b / 255.0,
        .a = c.a / 255.0,
    };
}

static bool parse_rgb(const char *s, Rgba8 *out) {
    if (!s || !out) return false;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') {
        s++;
        size_t len = strcspn(s, " ;\t\r\n");
        unsigned v[4] = { 0, 0, 0, 255 };
        if (len == 3 || len == 4) {
            for (size_t i = 0; i < len; i++) {
                int d = hex_nibble((unsigned char)s[i]);
                if (d < 0) return false;
                v[i] = (unsigned)(d * 17);
            }
        } else if (len == 6 || len == 8) {
            for (size_t i = 0; i < len; i += 2) {
                int hi = hex_nibble((unsigned char)s[i]);
                int lo = hex_nibble((unsigned char)s[i + 1]);
                if (hi < 0 || lo < 0) return false;
                v[i / 2] = (unsigned)((hi << 4) | lo);
            }
        } else {
            return false;
        }
        out->r = (uint8_t)v[0];
        out->g = (uint8_t)v[1];
        out->b = (uint8_t)v[2];
        out->a = (uint8_t)v[3];
        return true;
    }
    if (!strncmp(s, "rgb", 3)) {
        int rr = 0, gg = 0, bb = 0;
        double af = 1.0;
        if (sscanf(s, "rgba(%d,%d,%d,%lf", &rr, &gg, &bb, &af) == 4) {
            if (af <= 1.0) af *= 255.0;
            if (af < 0.0) af = 0.0;
            if (af > 255.0) af = 255.0;
            out->r = clamp_u8(rr);
            out->g = clamp_u8(gg);
            out->b = clamp_u8(bb);
            out->a = clamp_u8((int)(af + 0.5));
            return true;
        }
        if (sscanf(s, "rgb(%d,%d,%d", &rr, &gg, &bb) == 3) {
            out->r = clamp_u8(rr);
            out->g = clamp_u8(gg);
            out->b = clamp_u8(bb);
            out->a = 255;
            return true;
        }
        return false;
    }
    /* KDE format: "R,G,B" (0..255). */
    {
        int rr = 0, gg = 0, bb = 0, aa = 255;
        if (sscanf(s, "%d,%d,%d,%d", &rr, &gg, &bb, &aa) >= 3) {
            out->r = clamp_u8(rr);
            out->g = clamp_u8(gg);
            out->b = clamp_u8(bb);
            out->a = clamp_u8(aa);
            return true;
        }
    }
    return false;
}

static void fmt_hex(char *out, size_t len, Rgba8 c) {
    if (c.a == 255)
        snprintf(out, len, "#%02x%02x%02x", c.r, c.g, c.b);
    else
        snprintf(out, len, "#%02x%02x%02x%02x", c.r, c.g, c.b, c.a);
}

/* Blend two colours: t=0 -> a, t=1 -> b. Keeps a's alpha. */
static Rgba8 mix_rgba8(Rgba8 a, Rgba8 b, double t) {
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return (Rgba8){
        .r = clamp_u8((int)((int)a.r + ((int)b.r - (int)a.r) * t)),
        .g = clamp_u8((int)((int)a.g + ((int)b.g - (int)a.g) * t)),
        .b = clamp_u8((int)((int)a.b + ((int)b.b - (int)a.b) * t)),
        .a = a.a,
    };
}

/* ------------------------------------------------------------------ */
/* Palette map                                                        */
/* ------------------------------------------------------------------ */

static void map_add(const char *name, int len, Rgba8 val) {
    if (P.n >= MAP_MAX || len <= 0 || len >= TH_NAME_MAX) return;
    for (int i = 0; i < P.n; i++)
        if (!strncmp(P.map[i].name, name, (size_t)len) &&
            P.map[i].name[len] == '\0')
            return; /* already defined (first definition wins) */
    snprintf(P.map[P.n].name, TH_NAME_MAX, "%.*s", len, name);
    P.map[P.n].val = val;
    P.n++;
}

/* Find the colour for a token prefix, e.g. "theme_bg_color"; the bare name
 * wins over suffixed variants (Breeze defines theme_bg_color_breeze). */
static const Rgba8 *map_find(const char *prefix) {
    size_t plen = strlen(prefix);
    const Rgba8 *best = NULL;
    size_t best_len = 0;
    for (int i = 0; i < P.n; i++) {
        if (strncmp(P.map[i].name, prefix, plen) != 0) continue;
        size_t nlen = strlen(P.map[i].name);
        if (nlen == plen) return &P.map[i].val;
        if (!best || nlen < best_len) {
            best = &P.map[i].val;
            best_len = nlen;
        }
    }
    return best;
}

static bool find_any(const char *const *prefixes, int n, Rgba8 *out) {
    for (int i = 0; i < n; i++) {
        const Rgba8 *v = map_find(prefixes[i]);
        if (v) {
            *out = *v;
            return true;
        }
    }
    return false;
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
        Rgba8 c;
        if (nlen > 0 && vo > 0 && parse_rgb(val, &c))
            map_add(name, nlen, c);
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
static bool load_qt(void) {
    const char *home = getenv("HOME");
    if (!home) home = "";
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/kdeglobals", home);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char section[96] = "";
    char line[512];
    Rgba8 win_bg = {0}, win_fg = {0}, sel_bg = {0}, sel_fg = {0};
    Rgba8 view_bg = {0}, btn_bg = {0};
    bool has_win_bg = false, has_win_fg = false;
    bool has_sel_bg = false, has_sel_fg = false;
    bool has_view_bg = false, has_btn_bg = false;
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
        Rgba8 c;
        if (!parse_rgb(val, &c)) continue;
        if (!strcmp(section, "Colors:Window")) {
            if (!strcmp(key, "BackgroundNormal")) { win_bg = c; has_win_bg = true; }
            else if (!strcmp(key, "ForegroundNormal")) { win_fg = c; has_win_fg = true; }
        } else if (!strcmp(section, "Colors:Selection")) {
            if (!strcmp(key, "BackgroundNormal")) { sel_bg = c; has_sel_bg = true; }
            else if (!strcmp(key, "ForegroundNormal")) { sel_fg = c; has_sel_fg = true; }
        } else if (!strcmp(section, "Colors:View")) {
            if (!strcmp(key, "BackgroundNormal")) { view_bg = c; has_view_bg = true; }
        } else if (!strcmp(section, "Colors:Button")) {
            if (!strcmp(key, "BackgroundNormal")) { btn_bg = c; has_btn_bg = true; }
        }
    }
    fclose(f);
    if (has_win_bg) {
        P.raw[THEME_SLOT_BG] = win_bg;
        P.has_raw[THEME_SLOT_BG] = true;
    }
    if (has_win_fg) {
        P.raw[THEME_SLOT_FG] = win_fg;
        P.has_raw[THEME_SLOT_FG] = true;
    }
    if (has_view_bg) {
        P.raw[THEME_SLOT_BASE] = view_bg;
        P.has_raw[THEME_SLOT_BASE] = true;
    } else if (has_btn_bg) {
        P.raw[THEME_SLOT_BASE] = btn_bg;
        P.has_raw[THEME_SLOT_BASE] = true;
    }
    if (has_sel_bg) {
        P.raw[THEME_SLOT_SEL_BG] = sel_bg;
        P.has_raw[THEME_SLOT_SEL_BG] = true;
    }
    if (has_sel_fg) {
        P.raw[THEME_SLOT_SEL_FG] = sel_fg;
        P.has_raw[THEME_SLOT_SEL_FG] = true;
    }
    return has_win_bg || has_win_fg || has_view_bg || has_btn_bg ||
           has_sel_bg || has_sel_fg;
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

static void finish_palette(const char *source) {
    snprintf(P.source, sizeof(P.source), "%s", source);
    if (!P.has_raw[THEME_SLOT_BG])
        P.raw[THEME_SLOT_BG] = (Rgba8){ 0x20, 0x23, 0x26, 0xff };
    if (!P.has_raw[THEME_SLOT_FG])
        P.raw[THEME_SLOT_FG] = (Rgba8){ 0xfc, 0xfc, 0xfc, 0xff };
    if (!P.has_raw[THEME_SLOT_BASE])
        P.raw[THEME_SLOT_BASE] = P.raw[THEME_SLOT_BG];
    if (!P.has_raw[THEME_SLOT_SEL_BG])
        P.raw[THEME_SLOT_SEL_BG] = (Rgba8){ 0x3d, 0xae, 0xe9, 0xff };
    if (!P.has_raw[THEME_SLOT_SEL_FG])
        P.raw[THEME_SLOT_SEL_FG] = P.raw[THEME_SLOT_FG];
    if (!P.has_raw[THEME_SLOT_BORDER])
        P.raw[THEME_SLOT_BORDER] = mix_rgba8(P.raw[THEME_SLOT_BG],
                                             P.raw[THEME_SLOT_FG], 0.18);
    if (!P.has_raw[THEME_SLOT_MUTED])
        P.raw[THEME_SLOT_MUTED] = mix_rgba8(P.raw[THEME_SLOT_FG],
                                            P.raw[THEME_SLOT_BG], 0.42);

    /* Derived legacy-default slots computed once at load time. */
    P.raw[THEME_SLOT_BG_230] = P.raw[THEME_SLOT_BG];
    P.raw[THEME_SLOT_BG_230].a = 230;
    P.raw[THEME_SLOT_BG_245] = P.raw[THEME_SLOT_BG];
    P.raw[THEME_SLOT_BG_245].a = 245;
    P.raw[THEME_SLOT_MIX_BG_FG_10] = mix_rgba8(P.raw[THEME_SLOT_BG],
                                               P.raw[THEME_SLOT_FG], 0.10);

    /* Derived grouped-card dropdown tokens (works for both dark & light themes). */
    int lum = (int)P.raw[THEME_SLOT_BG].r * 299 +
              (int)P.raw[THEME_SLOT_BG].g * 587 +
              (int)P.raw[THEME_SLOT_BG].b * 114;
    bool dark_bg = lum < 128000;
    Rgba8 black = { 0, 0, 0, 255 };
    P.raw[THEME_SLOT_DD_BG] = dark_bg
        ? mix_rgba8(P.raw[THEME_SLOT_BG], black, 0.22)
        : mix_rgba8(P.raw[THEME_SLOT_BG], black, 0.06);
    P.raw[THEME_SLOT_DD_BG].a = 242;
    P.raw[THEME_SLOT_CARD_BG] = dark_bg
        ? mix_rgba8(P.raw[THEME_SLOT_BG], P.raw[THEME_SLOT_FG], 0.07)
        : P.raw[THEME_SLOT_BASE];
    P.raw[THEME_SLOT_CARD_BG].a = 255;
    P.raw[THEME_SLOT_CARD_BORDER] = P.raw[THEME_SLOT_FG];
    P.raw[THEME_SLOT_CARD_BORDER].a = dark_bg ? 20 : 28;
    P.raw[THEME_SLOT_DD_HEADER] = P.raw[THEME_SLOT_MUTED];
    P.raw[THEME_SLOT_DD_TEXT] = P.raw[THEME_SLOT_FG];
    P.raw[THEME_SLOT_DD_TEXT_DIM] = P.raw[THEME_SLOT_MUTED];
    P.raw[THEME_SLOT_DD_HOVER] = P.raw[THEME_SLOT_FG];
    P.raw[THEME_SLOT_DD_HOVER].a = 26;
    P.raw[THEME_SLOT_DD_TRACK] = P.raw[THEME_SLOT_FG];
    P.raw[THEME_SLOT_DD_TRACK].a = 32;
    if (!P.has_raw[THEME_SLOT_DANGER])
        P.raw[THEME_SLOT_DANGER] = (Rgba8){ 0xe0, 0x6c, 0x75, 0xff };
    P.raw[THEME_SLOT_DANGER_BG] = P.raw[THEME_SLOT_DANGER];
    P.raw[THEME_SLOT_DANGER_BG].a = 46;
    if (!P.has_raw[THEME_SLOT_WARN])
        P.raw[THEME_SLOT_WARN] = (Rgba8){ 0xe5, 0xc0, 0x7b, 0xff };

    for (int i = 0; i < THEME_SLOT_COUNT; i++) {
        P.rgba[i] = rgba8_to_rgba(P.raw[i]);
        fmt_hex(P.hex[i], sizeof(P.hex[i]), P.raw[i]);
    }
    P.active = true;
}

void theme_load(const char *source) {
    g_theme_gen++;
    memset(&P, 0, sizeof(P));
    if (!source || !strcmp(source, "none") || !source[0]) return;

    bool want_gtk = !strcmp(source, "gtk");
    bool want_qt = !strcmp(source, "qt");
    bool auto_mode = !strcmp(source, "auto");

    bool qt_loaded = false;
    if (want_gtk || auto_mode) load_gtk();
    if (want_qt || (auto_mode && P.n == 0)) {
        /* Qt palette as a fallback for auto, or as the requested source. */
        const char *home = getenv("HOME");
        char cfg[512];
        snprintf(cfg, sizeof(cfg), "%s/.config/kdeglobals", home ? home : "");
        if (want_qt || file_exists(cfg)) qt_loaded = load_qt();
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
        const char *dangers[] = { "error_color", "destructive_color" };
        const char *warns[] = { "warning_color" };
        if (find_any(bgs, 3, &P.raw[THEME_SLOT_BG]))
            P.has_raw[THEME_SLOT_BG] = true;
        if (find_any(fgs, 3, &P.raw[THEME_SLOT_FG]))
            P.has_raw[THEME_SLOT_FG] = true;
        if (find_any(sels, 3, &P.raw[THEME_SLOT_SEL_BG]))
            P.has_raw[THEME_SLOT_SEL_BG] = true;
        if (find_any(selfs, 2, &P.raw[THEME_SLOT_SEL_FG]))
            P.has_raw[THEME_SLOT_SEL_FG] = true;
        if (find_any(bases, 2, &P.raw[THEME_SLOT_BASE]))
            P.has_raw[THEME_SLOT_BASE] = true;
        if (find_any(borders, 2, &P.raw[THEME_SLOT_BORDER]))
            P.has_raw[THEME_SLOT_BORDER] = true;
        if (find_any(muteds, 2, &P.raw[THEME_SLOT_MUTED]))
            P.has_raw[THEME_SLOT_MUTED] = true;
        if (find_any(dangers, 2, &P.raw[THEME_SLOT_DANGER]))
            P.has_raw[THEME_SLOT_DANGER] = true;
        if (find_any(warns, 1, &P.raw[THEME_SLOT_WARN]))
            P.has_raw[THEME_SLOT_WARN] = true;
        finish_palette(want_gtk ? "gtk" : "auto");
        return;
    }
    if (auto_mode && qt_loaded) {
        finish_palette("qt");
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

uint64_t theme_generation(void) { return g_theme_gen; }

static int theme_lookup_slot(const char *in) {
    if (!in || !in[0]) return -1;
    if (in[0] == '@') {
        const char *t = in + 1;
        for (size_t i = 0; i < sizeof(TOKEN_MAP) / sizeof(TOKEN_MAP[0]); i++) {
            if (t[0] == TOKEN_MAP[i].key[0] &&
                strcmp(t, TOKEN_MAP[i].key) == 0)
                return (int)TOKEN_MAP[i].slot;
        }
        return -1;
    }
    if (!P.active || in[0] != '#') return -1;
    for (size_t i = 0; i < sizeof(LEGACY_HEX_MAP) / sizeof(LEGACY_HEX_MAP[0]); i++) {
        if (in[1] == LEGACY_HEX_MAP[i].key[1] &&
            strcmp(in, LEGACY_HEX_MAP[i].key) == 0)
            return (int)LEGACY_HEX_MAP[i].slot;
    }
    return -1;
}

bool theme_resolve_rgba(const char *in, Rgba *out) {
    if (!in || !out) return false;
    int slot = theme_lookup_slot(in);
    if (slot < 0) return false;
    *out = P.active ? P.rgba[slot] : DEFAULT_RGBA[slot];
    return true;
}

/* Map mbar's built-in defaults and @tokens onto the palette. Custom config
 * colours are returned untouched. */
const char *theme_color(const char *in) {
    if (!in) return NULL;
    int slot = theme_lookup_slot(in);
    if (slot < 0) return in;
    return P.active ? P.hex[slot] : DEFAULT_HEX[slot];
}
