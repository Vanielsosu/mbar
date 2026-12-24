/* icon.c — XDG icon theme lookup with caching, plus resolution of
 * application icons (desktop entries and Steam library artwork).
 *
 * Resolution order for a taskbar/window icon:
 *   1. the window app_id as a theme icon name;
 *   2. the window title as a theme icon name;
 *   3. a matching .desktop entry (StartupWMClass / file name / Name / Exec)
 *      whose Icon= is then looked up (covers thunar -> org.xfce.thunar, osu);
 *   4. Steam library artwork for steam_app_<id> windows or a title that
 *      matches an installed appmanifest (covers Dota 2 and other games);
 *   5. the generic "application-x-executable" icon.
 */

#include "icon.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "render.h"

#define MAX_ICONS        256
#define ICON_BUCKETS     512
#define ICON_BUCKET_MASK (ICON_BUCKETS - 1u)

#define MAX_NEG_ICONS    256 /* negative icon LRU cache (never displaces real icons) */
#define NEG_BUCKETS      512
#define NEG_BUCKET_MASK  (NEG_BUCKETS - 1u)

#define MAX_DESKTOP      256 /* cached app_id -> icon name LRU entries */
#define DESKTOP_BUCKETS  512
#define DESKTOP_BUCKET_MASK (DESKTOP_BUCKETS - 1u)

#define MAX_STEAM        256 /* cached title -> steam appid entries */
#define MAX_STEAM_ROOTS  16

#define MAX_ICON_DIRS    8
#define MAX_THEMES       16
#define NSIZES           9
#define NSIZE_SCALABLE   NSIZES
#define NSIZE_DIRS       (NSIZES + 1)
#define NCATS            7
#define MAX_NAMED_DIRS   12

/* ------------------------------------------------------------------ */
/* Intrusive 1-based index hash + LRU primitives                      */
/* (index 0 means empty/none so zero-initialised static structs work) */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t hash;
    uint16_t hash_next;
    uint16_t lru_prev;
    uint16_t lru_next;
} CacheLink;

typedef struct {
    uint16_t lru_head;
    uint16_t lru_tail;
    uint16_t free_head;
    int allocated;
    int live;
} LruMeta;

static uint32_t hash_str_size(const char *key, int size) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)key; *p; p++) {
        h ^= (uint32_t)*p;
        h *= 16777619u;
    }
    h ^= (uint32_t)size;
    h *= 16777619u;
    return h;
}

static void lru_unlink(LruMeta *m, CacheLink *links, uint16_t id) {
    CacheLink *n = &links[id - 1];
    if (n->lru_prev) links[n->lru_prev - 1].lru_next = n->lru_next;
    else m->lru_head = n->lru_next;
    if (n->lru_next) links[n->lru_next - 1].lru_prev = n->lru_prev;
    else m->lru_tail = n->lru_prev;
    n->lru_prev = 0;
    n->lru_next = 0;
}

static void lru_push_front(LruMeta *m, CacheLink *links, uint16_t id) {
    CacheLink *n = &links[id - 1];
    n->lru_prev = 0;
    n->lru_next = m->lru_head;
    if (m->lru_head) links[m->lru_head - 1].lru_prev = id;
    else m->lru_tail = id;
    m->lru_head = id;
}

static void lru_touch(LruMeta *m, CacheLink *links, uint16_t id) {
    if (m->lru_head == id) return;
    lru_unlink(m, links, id);
    lru_push_front(m, links, id);
}

static void hash_unlink(uint16_t *buckets, uint32_t mask, CacheLink *links,
                        uint16_t id) {
    uint32_t b = links[id - 1].hash & mask;
    uint16_t *pp = &buckets[b];
    while (*pp) {
        if (*pp == id) {
            *pp = links[id - 1].hash_next;
            links[id - 1].hash_next = 0;
            return;
        }
        pp = &links[*pp - 1].hash_next;
    }
}

static void hash_insert(uint16_t *buckets, uint32_t mask, CacheLink *links,
                        uint16_t id, uint32_t hash) {
    uint32_t b = hash & mask;
    links[id - 1].hash = hash;
    links[id - 1].hash_next = buckets[b];
    buckets[b] = id;
}

static uint16_t lru_acquire(LruMeta *m, uint16_t *buckets, uint32_t mask,
                            CacheLink *links, int cap, bool *evicted_out) {
    if (evicted_out) *evicted_out = false;
    if (m->free_head) {
        uint16_t id = m->free_head;
        m->free_head = links[id - 1].hash_next;
        links[id - 1].hash_next = 0;
        m->live++;
        return id;
    }
    if (m->allocated < cap) {
        m->live++;
        return (uint16_t)(++m->allocated);
    }
    uint16_t id = m->lru_tail;
    lru_unlink(m, links, id);
    hash_unlink(buckets, mask, links, id);
    if (evicted_out) *evicted_out = true;
    return id;
}

static void lru_release(LruMeta *m, uint16_t *buckets, uint32_t mask,
                        CacheLink *links, uint16_t id) {
    lru_unlink(m, links, id);
    hash_unlink(buckets, mask, links, id);
    links[id - 1].hash_next = m->free_head;
    m->free_head = id;
    m->live--;
}

/* ------------------------------------------------------------------ */
/* Cache tables                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    char key[256];
    int size;
    cairo_surface_t *surface;
    bool mono; /* monochrome icon: tint with the bar fg colour */
} IconEntry;

typedef struct {
    char key[256];
    int size;
} NegIconEntry;

typedef struct {
    char key[256];   /* lower-case app id (or title when app id is empty) */
    char icon[320];  /* theme icon name or absolute path */
    bool found;      /* false = scanned, no entry */
} DesktopEntry;

typedef struct {
    char name[128];  /* lower-case manifest name */
    int appid;
} SteamEntry;

typedef struct {
    char dir[1024];  /* <root>/steamapps */
    time_t mtime;
    long mtime_nsec;
    dev_t dev;
    ino_t ino;
    bool existed;
} SteamDirState;

static struct {
    IconEntry entries[MAX_ICONS];
    CacheLink links[MAX_ICONS];
    uint16_t buckets[ICON_BUCKETS];
    LruMeta meta;
} pos_cache;

static struct {
    NegIconEntry entries[MAX_NEG_ICONS];
    CacheLink links[MAX_NEG_ICONS];
    uint16_t buckets[NEG_BUCKETS];
    LruMeta meta;
} neg_cache;

static struct {
    DesktopEntry entries[MAX_DESKTOP];
    CacheLink links[MAX_DESKTOP];
    uint16_t buckets[DESKTOP_BUCKETS];
    LruMeta meta;
} desktop_cache;

static struct {
    bool scanned;
    char env_home[512];
    char vdf_path[1024];
    time_t vdf_mtime;
    long vdf_mtime_nsec;
    bool vdf_existed;
    SteamDirState dirs[MAX_STEAM_ROOTS];
    int ndirs;
    SteamEntry entries[MAX_STEAM];
    int nentries;
} g_steam;

enum {
    DIR_UNKNOWN = 0,
    DIR_EXISTS  = 1,
    DIR_MISSING = 2,
};

static const int sizes[NSIZES] = { 16, 22, 24, 32, 48, 64, 96, 128, 256 };
static const char *const cats[NCATS] = {
    "apps", "applications", "actions", "status",
    "devices", "mimetypes", "places"
};

static struct {
    bool valid;
    char env_home[512];
    char env_xdg_cfg[512];
    char env_xdg_data[1024];

    char dirs[MAX_ICON_DIRS][256];
    int ndirs;

    char themes[MAX_THEMES][96];
    int nthemes;

    uint8_t theme_dir[MAX_ICON_DIRS][MAX_THEMES];
    uint8_t size_dir[MAX_ICON_DIRS][MAX_THEMES][NSIZE_DIRS];
    uint8_t cat_dir[MAX_ICON_DIRS][MAX_THEMES][NSIZE_DIRS][NCATS];
    uint8_t pixmaps_dir;
} g_theme;

static struct {
    bool valid;
    char env_home[512];
    char env_xdg_data_home[512];
    char dirs[MAX_NAMED_DIRS][1024];
    int ndirs;
} g_named_dirs;

static char g_icons_dir[512];

/* ------------------------------------------------------------------ */
/* Geometry helpers                                                   */
/* ------------------------------------------------------------------ */

void icon_fit_box(int sw, int sh, int box_w, int box_h, int *dw, int *dh,
                  int *dx, int *dy) {
    if (dw) *dw = 0;
    if (dh) *dh = 0;
    if (dx) *dx = 0;
    if (dy) *dy = 0;
    if (sw <= 0 || sh <= 0 || box_w <= 0 || box_h <= 0) return;

    double scale = fmin((double)box_w / (double)sw,
                        (double)box_h / (double)sh);
    int w = (int)lround((double)sw * scale);
    int h = (int)lround((double)sh * scale);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > box_w) w = box_w;
    if (h > box_h) h = box_h;
    if (dw) *dw = w;
    if (dh) *dh = h;
    if (dx) *dx = (box_w - w) / 2;
    if (dy) *dy = (box_h - h) / 2;
}

int icon_pick_pixmap_size(const int *ws, const int *hs, int count, int want) {
    if (!ws || !hs || count <= 0) return -1;
    int best_ge = -1, best_ge_size = 0;
    int best_lt = -1, best_lt_size = 0;
    for (int i = 0; i < count; i++) {
        int w = ws[i], h = hs[i];
        if (w <= 0 || h <= 0) continue;
        int sz = w > h ? w : h;
        if (sz >= want) {
            if (best_ge < 0 || sz < best_ge_size) {
                best_ge = i;
                best_ge_size = sz;
            }
        } else {
            if (best_lt < 0 || sz > best_lt_size) {
                best_lt = i;
                best_lt_size = sz;
            }
        }
    }
    return best_ge >= 0 ? best_ge : best_lt;
}

/* ------------------------------------------------------------------ */
/* Filesystem and bounded string helpers                              */
/* ------------------------------------------------------------------ */

static bool file_exists(const char *p) {
    return access(p, R_OK) == 0;
}

static bool dir_exists(const char *p) {
    struct stat st;
    return p && p[0] && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static const char *env_or_empty(const char *name) {
    const char *v = getenv(name);
    return v ? v : "";
}

/* Bounded string helpers. Keeping path construction out of wide snprintf
 * calls keeps -Wformat-truncation quiet while truncation can never overflow
 * the destination. */
static void str_copy(char *dst, size_t dstlen, const char *src) {
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dstlen) n = dstlen ? dstlen - 1 : 0;
    if (n) memcpy(dst, src, n);
    if (dstlen) dst[n] = '\0';
}

static void str_append(char **p, char *end, const char *s) {
    while (s && *s && *p < end) *(*p)++ = *s++;
}

static void strip_trailing_slashes(char *s) {
    size_t len = strlen(s);
    while (len > 1 && s[len - 1] == '/') s[--len] = '\0';
}

static void path_join(char *dst, size_t dstlen, const char *a, const char *b) {
    if (!dstlen) return;
    char *p = dst;
    char *end = dst + dstlen - 1;
    str_append(&p, end, a ? a : "");
    if (p == dst || p[-1] != '/') str_append(&p, end, "/");
    str_append(&p, end, b ? b : "");
    *p = '\0';
}

static void path_join3(char *dst, size_t dstlen, const char *a, const char *b,
                       const char *c) {
    if (!dstlen) return;
    char *p = dst;
    char *end = dst + dstlen - 1;
    str_append(&p, end, a ? a : "");
    if (p == dst || p[-1] != '/') str_append(&p, end, "/");
    str_append(&p, end, b ? b : "");
    if (p == dst || p[-1] != '/') str_append(&p, end, "/");
    str_append(&p, end, c ? c : "");
    *p = '\0';
}

static void path_join_num(char *dst, size_t dstlen, const char *a,
                          const char *b, int num) {
    if (!dstlen) return;
    char *p = dst;
    char *end = dst + dstlen - 1;
    str_append(&p, end, a ? a : "");
    if (p == dst || p[-1] != '/') str_append(&p, end, "/");
    str_append(&p, end, b ? b : "");
    if (p == dst || p[-1] != '/') str_append(&p, end, "/");
    char numbuf[24];
    int n = snprintf(numbuf, sizeof(numbuf), "%d", num);
    (void)n;
    str_append(&p, end, numbuf);
    *p = '\0';
}

static void lower_copy(char *dst, size_t dstlen, const char *src) {
    if (!src) src = "";
    size_t i = 0;
    for (; src[i] && i + 1 < dstlen; i++)
        dst[i] = (char)tolower((unsigned char)src[i]);
    dst[i] = '\0';
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r'))
        *--e = '\0';
    return s;
}

/* ------------------------------------------------------------------ */
/* Cached GTK icon theme & directory existence state                  */
/* ------------------------------------------------------------------ */

static void theme_cache_invalidate(void) {
    memset(&g_theme, 0, sizeof(g_theme));
}

static void named_dirs_invalidate(void) {
    memset(&g_named_dirs, 0, sizeof(g_named_dirs));
}

static void steam_cache_invalidate(void) {
    memset(&g_steam, 0, sizeof(g_steam));
}

/* Read the configured icon theme from the GTK settings files. */
static bool gtk_icon_theme(char *out, size_t len) {
    const char *xdg = env_or_empty("XDG_CONFIG_HOME");
    const char *home = env_or_empty("HOME");
    char base[512];
    if (xdg[0]) {
        str_copy(base, sizeof(base), xdg);
    } else if (home[0]) {
        path_join(base, sizeof(base), home, ".config");
    } else {
        return false;
    }
    static const char *const names[] = {
        "gtk-4.0/settings.ini", "gtk-3.0/settings.ini"
    };
    for (int i = 0; i < 2; i++) {
        char path[600];
        path_join(path, sizeof(path), base, names[i]);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *s = trim(line);
            if (!s[0] || s[0] == '#' || s[0] == ';' || s[0] == '[') continue;
            char *eq = strchr(s, '=');
            if (!eq) continue;
            *eq = '\0';
            if (strcmp(trim(s), "gtk-icon-theme-name") != 0) continue;
            char *val = trim(eq + 1);
            if (*val) {
                str_copy(out, len, val);
                fclose(f);
                return true;
            }
        }
        fclose(f);
    }
    return false;
}

/* Parse Inherits= from [Icon Theme] in <dir>/<theme>/index.theme. */
static void theme_parents(const char *dir, const char *theme, char themes[][96],
                          int *nthemes, int max_themes) {
    char path[1024];
    path_join3(path, sizeof(path), dir, theme, "index.theme");
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    bool in_icon_theme = false;
    while (fgets(line, sizeof(line), f)) {
        char *s = trim(line);
        if (!s[0] || s[0] == '#') continue;
        if (s[0] == '[') {
            if (in_icon_theme) break;
            if (strcmp(s, "[Icon Theme]") == 0) in_icon_theme = true;
            continue;
        }
        char *p = strchr(s, '=');
        if (!p) continue;
        *p = '\0';
        if (strcasecmp(trim(s), "Inherits") != 0) continue;
        char *save = NULL;
        for (char *tok = strtok_r(trim(p + 1), ",;", &save); tok;
             tok = strtok_r(NULL, ",;", &save)) {
            char *t = trim(tok);
            if (!*t || *nthemes >= max_themes) continue;
            bool dup = false;
            for (int i = 0; i < *nthemes; i++) {
                if (strcasecmp(themes[i], t) == 0) {
                    dup = true;
                    break;
                }
            }
            if (!dup) str_copy(themes[(*nthemes)++], 96, t);
        }
        break;
    }
    fclose(f);
}

static void theme_add_dir(const char *raw) {
    if (!raw || !raw[0] || g_theme.ndirs >= MAX_ICON_DIRS) return;
    char buf[256];
    str_copy(buf, sizeof(buf), raw);
    strip_trailing_slashes(buf);
    for (int i = 0; i < g_theme.ndirs; i++)
        if (strcmp(g_theme.dirs[i], buf) == 0) return;
    if (!dir_exists(buf)) return;
    str_copy(g_theme.dirs[g_theme.ndirs++], sizeof(g_theme.dirs[0]), buf);
}

static void theme_add_name(const char *name, int max_themes) {
    if (!name || !name[0] || g_theme.nthemes >= max_themes) return;
    for (int i = 0; i < g_theme.nthemes; i++)
        if (strcasecmp(g_theme.themes[i], name) == 0) return;
    str_copy(g_theme.themes[g_theme.nthemes++], sizeof(g_theme.themes[0]), name);
}

/* Lazily resolve GTK settings, index.theme inheritance, and existing search
 * base dirs once (invalidated on icon_clear_cache / icon_set_path or if
 * HOME / XDG_CONFIG_HOME / XDG_DATA_DIRS change). */
static void theme_cache_ensure(void) {
    const char *home = env_or_empty("HOME");
    const char *xdg_cfg = env_or_empty("XDG_CONFIG_HOME");
    const char *xdg_data = env_or_empty("XDG_DATA_DIRS");

    if (g_theme.valid &&
        strcmp(g_theme.env_home, home) == 0 &&
        strcmp(g_theme.env_xdg_cfg, xdg_cfg) == 0 &&
        strcmp(g_theme.env_xdg_data, xdg_data) == 0) {
        return;
    }

    theme_cache_invalidate();
    str_copy(g_theme.env_home, sizeof(g_theme.env_home), home);
    str_copy(g_theme.env_xdg_cfg, sizeof(g_theme.env_xdg_cfg), xdg_cfg);
    str_copy(g_theme.env_xdg_data, sizeof(g_theme.env_xdg_data), xdg_data);

    char buf[512];
    if (home[0]) {
        path_join(buf, sizeof(buf), home, ".local/share/icons");
        theme_add_dir(buf);
        path_join(buf, sizeof(buf), home, ".icons");
        theme_add_dir(buf);
    }
    theme_add_dir("/usr/local/share/icons");
    theme_add_dir("/usr/share/icons");

    if (xdg_data[0]) {
        char copy[1024];
        str_copy(copy, sizeof(copy), xdg_data);
        char *save = NULL;
        for (char *tok = strtok_r(copy, ":", &save);
             tok && g_theme.ndirs < MAX_ICON_DIRS;
             tok = strtok_r(NULL, ":", &save)) {
            if (!tok[0]) continue;
            strip_trailing_slashes(tok);
            path_join(buf, sizeof(buf), tok, "icons");
            theme_add_dir(buf);
        }
    }

    /* Theme order: configured GTK theme, its transitive Inherits= parents,
     * then common fallbacks including hicolor (always reserved a slot). */
    char configured[96] = "";
    if (gtk_icon_theme(configured, sizeof(configured))) {
        theme_add_name(configured, MAX_THEMES - 1);
        for (int ti = 0; ti < g_theme.nthemes && g_theme.nthemes < MAX_THEMES - 1; ti++) {
            for (int d = 0; d < g_theme.ndirs; d++) {
                theme_parents(g_theme.dirs[d], g_theme.themes[ti],
                              g_theme.themes, &g_theme.nthemes, MAX_THEMES - 1);
            }
        }
    }
    static const char *const fallbacks[] = {
        "hicolor", "Adwaita", "breeze", "breeze-dark", "Papirus", "Papirus-Dark"
    };
    for (size_t i = 0; i < sizeof(fallbacks) / sizeof(fallbacks[0]); i++)
        theme_add_name(fallbacks[i], MAX_THEMES);

    g_theme.valid = true;
}

static void size_dir_name(int si, char *buf, size_t len) {
    if (si == NSIZE_SCALABLE) {
        str_copy(buf, len, "scalable");
    } else {
        int n = snprintf(buf, len, "%dx%d", sizes[si], sizes[si]);
        (void)n;
    }
}

static bool theme_dir_ok(int d, int t) {
    uint8_t st = g_theme.theme_dir[d][t];
    if (st != DIR_UNKNOWN) return st == DIR_EXISTS;
    char path[512];
    path_join(path, sizeof(path), g_theme.dirs[d], g_theme.themes[t]);
    bool ok = dir_exists(path);
    g_theme.theme_dir[d][t] = ok ? DIR_EXISTS : DIR_MISSING;
    return ok;
}

static bool size_dir_ok(int d, int t, int si) {
    uint8_t st = g_theme.size_dir[d][t][si];
    if (st != DIR_UNKNOWN) return st == DIR_EXISTS;
    char sname[32];
    size_dir_name(si, sname, sizeof(sname));
    char path[512];
    path_join3(path, sizeof(path), g_theme.dirs[d], g_theme.themes[t], sname);
    bool ok = dir_exists(path);
    g_theme.size_dir[d][t][si] = ok ? DIR_EXISTS : DIR_MISSING;
    return ok;
}

static bool cat_dir_ok(int d, int t, int si, int c) {
    uint8_t st = g_theme.cat_dir[d][t][si][c];
    if (st != DIR_UNKNOWN) return st == DIR_EXISTS;
    char sname[32];
    size_dir_name(si, sname, sizeof(sname));
    char path[512];
    char *p = path;
    char *end = path + sizeof(path) - 1;
    str_append(&p, end, g_theme.dirs[d]);
    str_append(&p, end, "/");
    str_append(&p, end, g_theme.themes[t]);
    str_append(&p, end, "/");
    str_append(&p, end, sname);
    str_append(&p, end, "/");
    str_append(&p, end, cats[c]);
    *p = '\0';
    bool ok = dir_exists(path);
    g_theme.cat_dir[d][t][si][c] = ok ? DIR_EXISTS : DIR_MISSING;
    return ok;
}

/* Probe one existing <dir>/<theme>/<sname>/<category>/ directory for `name`
 * and render the result at exactly `target_size` x `target_size`. */
static cairo_surface_t *try_load_dir(const char *dir, const char *theme,
                                     const char *sname, const char *category,
                                     int target_size, const char *name,
                                     bool scalable) {
    static const char *const fixed_exts[] = { "png", "svg", "xpm" };
    static const char *const scalable_exts[] = { "svg", "png", "xpm" };
    const char *const *exts = scalable ? scalable_exts : fixed_exts;
    char path[640];
    for (int e = 0; e < 3; e++) {
        char *p = path;
        char *end = path + sizeof(path) - 1;
        str_append(&p, end, dir);
        str_append(&p, end, "/");
        str_append(&p, end, theme);
        str_append(&p, end, "/");
        str_append(&p, end, sname);
        str_append(&p, end, "/");
        str_append(&p, end, category);
        str_append(&p, end, "/");
        str_append(&p, end, name);
        str_append(&p, end, ".");
        str_append(&p, end, exts[e]);
        *p = '\0';
        if (file_exists(path)) {
            cairo_surface_t *sur = render_image_load(
                path, target_size, target_size, RENDER_MODE_FIT);
            if (sur) return sur;
        }
    }
    return NULL;
}

static cairo_surface_t *load_uncached(const char *name, int size) {
    if (name[0] == '/') {
        if (file_exists(name))
            return render_image_load(name, size, size, RENDER_MODE_FIT);
        return NULL;
    }

    theme_cache_ensure();

    /* Directory preference for a requested size: exact match first, then
     * the smallest larger directory (ascending), then the largest smaller
     * directory (descending), and finally the scalable/ fallback once. */
    int order_idx[NSIZES];
    int nord = 0;
    for (int s = 0; s < NSIZES; s++)
        if (sizes[s] == size) order_idx[nord++] = s;
    for (int s = 0; s < NSIZES; s++)
        if (sizes[s] > size) order_idx[nord++] = s;
    for (int s = NSIZES - 1; s >= 0; s--)
        if (sizes[s] < size) order_idx[nord++] = s;

    for (int d = 0; d < g_theme.ndirs; d++) {
        for (int t = 0; t < g_theme.nthemes; t++) {
            if (!theme_dir_ok(d, t)) continue;
            for (int c = 0; c < NCATS; c++) {
                for (int o = 0; o < nord; o++) {
                    int si = order_idx[o];
                    if (!size_dir_ok(d, t, si)) continue;
                    if (!cat_dir_ok(d, t, si, c)) continue;
                    char sname[32];
                    size_dir_name(si, sname, sizeof(sname));
                    cairo_surface_t *sur = try_load_dir(
                        g_theme.dirs[d], g_theme.themes[t], sname, cats[c],
                        size, name, false);
                    if (sur) return sur;
                }
                if (size_dir_ok(d, t, NSIZE_SCALABLE) &&
                    cat_dir_ok(d, t, NSIZE_SCALABLE, c)) {
                    cairo_surface_t *sur = try_load_dir(
                        g_theme.dirs[d], g_theme.themes[t], "scalable",
                        cats[c], size, name, true);
                    if (sur) return sur;
                }
            }
        }
    }

    /* pixmaps and flat names */
    if (g_theme.pixmaps_dir == DIR_UNKNOWN)
        g_theme.pixmaps_dir = dir_exists("/usr/share/pixmaps")
                                  ? DIR_EXISTS : DIR_MISSING;
    if (g_theme.pixmaps_dir == DIR_EXISTS) {
        static const char *const pexts[] = { ".png", ".svg" };
        for (int e = 0; e < 2; e++) {
            char tmp[512];
            char *p = tmp;
            char *end = tmp + sizeof(tmp) - 1;
            str_append(&p, end, "/usr/share/pixmaps/");
            str_append(&p, end, name);
            str_append(&p, end, pexts[e]);
            *p = '\0';
            if (file_exists(tmp)) {
                cairo_surface_t *sur =
                    render_image_load(tmp, size, size, RENDER_MODE_FIT);
                if (sur) return sur;
            }
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Positive and negative icon LRU caches (O(1) hash lookup)           */
/* ------------------------------------------------------------------ */

static uint16_t pos_cache_find_id(const char *key, int size, uint32_t h) {
    for (uint16_t id = pos_cache.buckets[h & ICON_BUCKET_MASK]; id;
         id = pos_cache.links[id - 1].hash_next) {
        if (pos_cache.links[id - 1].hash == h &&
            pos_cache.entries[id - 1].size == size &&
            strcmp(pos_cache.entries[id - 1].key, key) == 0) {
            return id;
        }
    }
    return 0;
}

static uint16_t neg_cache_find_id(const char *key, int size, uint32_t h) {
    for (uint16_t id = neg_cache.buckets[h & NEG_BUCKET_MASK]; id;
         id = neg_cache.links[id - 1].hash_next) {
        if (neg_cache.links[id - 1].hash == h &&
            neg_cache.entries[id - 1].size == size &&
            strcmp(neg_cache.entries[id - 1].key, key) == 0) {
            return id;
        }
    }
    return 0;
}

static void neg_cache_put(const char *key, int size, uint32_t h) {
    uint16_t id = neg_cache_find_id(key, size, h);
    if (id) {
        lru_touch(&neg_cache.meta, neg_cache.links, id);
        return;
    }
    id = lru_acquire(&neg_cache.meta, neg_cache.buckets, NEG_BUCKET_MASK,
                     neg_cache.links, MAX_NEG_ICONS, NULL);
    NegIconEntry *ent = &neg_cache.entries[id - 1];
    str_copy(ent->key, sizeof(ent->key), key);
    ent->size = size;
    hash_insert(neg_cache.buckets, NEG_BUCKET_MASK, neg_cache.links, id, h);
    lru_push_front(&neg_cache.meta, neg_cache.links, id);
}

static void neg_cache_remove(const char *key, int size, uint32_t h) {
    uint16_t id = neg_cache_find_id(key, size, h);
    if (!id) return;
    lru_release(&neg_cache.meta, neg_cache.buckets, NEG_BUCKET_MASK,
                neg_cache.links, id);
    neg_cache.entries[id - 1].key[0] = '\0';
    neg_cache.entries[id - 1].size = 0;
}

static void neg_cache_clear(void) {
    memset(&neg_cache, 0, sizeof(neg_cache));
}

static void pos_cache_clear(void) {
    for (int i = 0; i < pos_cache.meta.allocated; i++) {
        if (pos_cache.entries[i].surface) {
            cairo_surface_destroy(pos_cache.entries[i].surface);
            pos_cache.entries[i].surface = NULL;
        }
    }
    memset(&pos_cache, 0, sizeof(pos_cache));
}

static void pos_cache_remove_named(void) {
    uint16_t id = pos_cache.meta.lru_head;
    while (id) {
        uint16_t next = pos_cache.links[id - 1].lru_next;
        IconEntry *ent = &pos_cache.entries[id - 1];
        if (strncmp(ent->key, "named:", 6) == 0) {
            lru_release(&pos_cache.meta, pos_cache.buckets, ICON_BUCKET_MASK,
                        pos_cache.links, id);
            if (ent->surface) {
                cairo_surface_destroy(ent->surface);
                ent->surface = NULL;
            }
            ent->key[0] = '\0';
            ent->size = 0;
            ent->mono = false;
        }
        id = next;
    }
}

/* Returns true when (key, size) is present in either the positive or negative
 * cache; sets *ent_out to the positive entry or NULL on a negative hit. */
static bool cache_find_entry(const char *key, int size,
                             const IconEntry **ent_out) {
    uint32_t h = hash_str_size(key, size);
    uint16_t id = pos_cache_find_id(key, size, h);
    if (id) {
        lru_touch(&pos_cache.meta, pos_cache.links, id);
        if (ent_out) *ent_out = &pos_cache.entries[id - 1];
        return true;
    }
    id = neg_cache_find_id(key, size, h);
    if (id) {
        lru_touch(&neg_cache.meta, neg_cache.links, id);
        if (ent_out) *ent_out = NULL;
        return true;
    }
    if (ent_out) *ent_out = NULL;
    return false;
}

static const IconEntry *cache_put_entry(const char *key, int size,
                                        cairo_surface_t *sur, bool mono) {
    uint32_t h = hash_str_size(key, size);
    if (!sur) {
        neg_cache_put(key, size, h);
        return NULL;
    }
    neg_cache_remove(key, size, h);

    uint16_t id = pos_cache_find_id(key, size, h);
    if (id) {
        IconEntry *ent = &pos_cache.entries[id - 1];
        if (ent->surface && ent->surface != sur)
            cairo_surface_destroy(ent->surface);
        ent->surface = sur;
        ent->mono = mono;
        lru_touch(&pos_cache.meta, pos_cache.links, id);
        return ent;
    }

    bool evicted = false;
    id = lru_acquire(&pos_cache.meta, pos_cache.buckets, ICON_BUCKET_MASK,
                     pos_cache.links, MAX_ICONS, &evicted);
    IconEntry *ent = &pos_cache.entries[id - 1];
    if (evicted && ent->surface) {
        cairo_surface_destroy(ent->surface);
        ent->surface = NULL;
    }
    str_copy(ent->key, sizeof(ent->key), key);
    ent->size = size;
    ent->surface = sur;
    ent->mono = mono;
    hash_insert(pos_cache.buckets, ICON_BUCKET_MASK, pos_cache.links, id, h);
    lru_push_front(&pos_cache.meta, pos_cache.links, id);
    return ent;
}

static void desktop_cache_clear(void) {
    memset(&desktop_cache, 0, sizeof(desktop_cache));
}

void icon_clear_cache(void) {
    pos_cache_clear();
    neg_cache_clear();
    theme_cache_invalidate();
    named_dirs_invalidate();
    desktop_cache_clear();
    steam_cache_invalidate();
}

cairo_surface_t *icon_lookup(const char *name, int size) {
    if (!name || !*name || size <= 0) return NULL;
    char key[256];
    str_copy(key, sizeof(key), name);

    const IconEntry *hit = NULL;
    if (cache_find_entry(key, size, &hit))
        return hit ? hit->surface : NULL;

    const IconEntry *ent =
        cache_put_entry(key, size, load_uncached(name, size), false);
    return ent ? ent->surface : NULL;
}

int icon_available(const char *name, int size) {
    return icon_lookup(name, size) != NULL;
}

int icon_cache_count(void) {
    return pos_cache.meta.live;
}

/* ------------------------------------------------------------------ */
/* Named icon files (icons-path and bundled default icons)            */
/* ------------------------------------------------------------------ */

static void expand_home_path(const char *in, char *out, size_t outlen) {
    out[0] = '\0';
    if (!in || !in[0]) return;
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char *home = env_or_empty("HOME");
        if (home[0]) {
            str_copy(out, outlen, home);
            if (in[1] == '/') {
                char *p = out + strlen(out);
                char *end = out + outlen - 1;
                str_append(&p, end, in + 1);
                *p = '\0';
            }
            return;
        }
    }
    str_copy(out, outlen, in);
}

void icon_set_path(const char *dir) {
    char next[sizeof(g_icons_dir)];
    next[0] = '\0';
    if (dir && dir[0])
        expand_home_path(dir, next, sizeof(next));
    if (strcmp(g_icons_dir, next) != 0) {
        str_copy(g_icons_dir, sizeof(g_icons_dir), next);
        pos_cache_remove_named();
    }
    /* Reload hook: invalidate theme/dir chains, negative cache, desktop and
     * Steam caches while preserving borrowed theme surfaces held by
     * surviving TrayItems across SIGHUP reload. */
    neg_cache_clear();
    theme_cache_invalidate();
    named_dirs_invalidate();
    desktop_cache_clear();
    steam_cache_invalidate();
}

static void named_dirs_add(const char *raw) {
    if (!raw || !raw[0] || g_named_dirs.ndirs >= MAX_NAMED_DIRS) return;
    char buf[1024];
    str_copy(buf, sizeof(buf), raw);
    strip_trailing_slashes(buf);
    for (int i = 0; i < g_named_dirs.ndirs; i++)
        if (strcmp(g_named_dirs.dirs[i], buf) == 0) return;
    if (!dir_exists(buf)) return;
    str_copy(g_named_dirs.dirs[g_named_dirs.ndirs++],
             sizeof(g_named_dirs.dirs[0]), buf);
}

/* Candidate existing directories for named icons, most specific first. */
static void named_dirs_ensure(void) {
    const char *home = env_or_empty("HOME");
    const char *xdg_data = env_or_empty("XDG_DATA_HOME");

    if (g_named_dirs.valid &&
        strcmp(g_named_dirs.env_home, home) == 0 &&
        strcmp(g_named_dirs.env_xdg_data_home, xdg_data) == 0) {
        return;
    }

    named_dirs_invalidate();
    str_copy(g_named_dirs.env_home, sizeof(g_named_dirs.env_home), home);
    str_copy(g_named_dirs.env_xdg_data_home,
             sizeof(g_named_dirs.env_xdg_data_home), xdg_data);

    char buf[1024];
    if (g_icons_dir[0])
        named_dirs_add(g_icons_dir);

    if (xdg_data[0]) {
        path_join(buf, sizeof(buf), xdg_data, "mbar/icons");
        named_dirs_add(buf);
    } else if (home[0]) {
        path_join3(buf, sizeof(buf), home, ".local/share", "mbar/icons");
        named_dirs_add(buf);
    }
    if (home[0]) {
        path_join3(buf, sizeof(buf), home, ".config", "mbar/icons");
        named_dirs_add(buf);
    }
    named_dirs_add("/usr/local/share/mbar/icons");
    named_dirs_add("/usr/share/mbar/icons");

    /* Icons next to the executable: keeps a source-tree build working
     * without installing (./mbar finds ./icons). */
    char exe[1024];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (len > 0) {
        exe[len] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            path_join(buf, sizeof(buf), exe, "icons");
            named_dirs_add(buf);
        }
    }

    g_named_dirs.valid = true;
}

static cairo_surface_t *load_named_uncached(const char *name, int size) {
    if (!name || !name[0] || size <= 0) return NULL;
    if (strchr(name, '/')) return NULL; /* names only, never paths */

    named_dirs_ensure();
    static const char *const exts[] = { ".png", ".svg", ".webp", ".jpg" };
    bool dotted = strchr(name, '.') != NULL;

    for (int d = 0; d < g_named_dirs.ndirs; d++) {
        char cand[1200];
        if (dotted) {
            path_join(cand, sizeof(cand), g_named_dirs.dirs[d], name);
            if (file_exists(cand)) {
                cairo_surface_t *s =
                    render_image_load(cand, size, size, RENDER_MODE_FIT);
                if (s) return s;
            }
        }
        for (size_t e = 0; e < sizeof(exts) / sizeof(exts[0]); e++) {
            char fn[256];
            char *fp = fn;
            char *fend = fn + sizeof(fn) - 1;
            str_append(&fp, fend, name);
            str_append(&fp, fend, exts[e]);
            *fp = '\0';
            path_join(cand, sizeof(cand), g_named_dirs.dirs[d], fn);
            if (!file_exists(cand)) continue;
            cairo_surface_t *s =
                render_image_load(cand, size, size, RENDER_MODE_FIT);
            if (s) return s;
        }
    }
    return NULL;
}

/* True when every opaque pixel is (near) grayscale: white/black artwork that
 * should be tinted with the bar foreground colour instead of painted as-is. */
static bool surface_is_mono(cairo_surface_t *sur) {
    if (!sur || cairo_surface_get_type(sur) != CAIRO_SURFACE_TYPE_IMAGE)
        return false;
    int w = cairo_image_surface_get_width(sur);
    int h = cairo_image_surface_get_height(sur);
    if (w <= 0 || h <= 0) return false;
    if (cairo_image_surface_get_format(sur) != CAIRO_FORMAT_ARGB32)
        return false;
    cairo_surface_flush(sur);
    unsigned char *data = cairo_image_surface_get_data(sur);
    if (!data) return false;
    int stride = cairo_image_surface_get_stride(sur);
    int opaque = 0, colored = 0;
    for (int y = 0; y < h; y++) {
        const uint32_t *row =
            (const uint32_t *)(data + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++) {
            uint32_t px = row[x];
            unsigned a = px >> 24;
            if (a < 32) continue;
            unsigned r = (px >> 16) & 255u;
            unsigned g = (px >> 8) & 255u;
            unsigned b = px & 255u;
            opaque++;
            unsigned mx = r > g ? r : g;
            if (b > mx) mx = b;
            unsigned mn = r < g ? r : g;
            if (b < mn) mn = b;
            if (mx - mn > 28u) colored++;
        }
    }
    return opaque > 0 && colored * 20 < opaque;
}

static void named_key(char *key, size_t keylen, const char *name) {
    char *p = key;
    char *end = key + keylen - 1;
    str_append(&p, end, "named:");
    str_append(&p, end, name);
    *p = '\0';
}

static const IconEntry *icon_named_resolve(const char *name, int size) {
    if (!name || !*name || size <= 0) return NULL;
    char key[256];
    named_key(key, sizeof(key), name);
    const IconEntry *ent = NULL;
    if (cache_find_entry(key, size, &ent)) return ent;
    cairo_surface_t *sur = load_named_uncached(name, size);
    return cache_put_entry(key, size, sur, surface_is_mono(sur));
}

cairo_surface_t *icon_named(const char *name, int size) {
    const IconEntry *ent = icon_named_resolve(name, size);
    return ent ? ent->surface : NULL;
}

bool icon_named_is_mono(const char *name, int size) {
    const IconEntry *ent = icon_named_resolve(name, size);
    return ent ? ent->mono : false;
}

bool icon_draw(cairo_t *cr, const char *name, int size, int x, int y,
               const char *color) {
    const IconEntry *ent = icon_named_resolve(name, size);
    if (!ent || !ent->surface) return false;
    if (ent->mono) {
        double r = 0.85, g = 0.85, b = 0.85, a = 1.0;
        if (color && color[0]) parse_color(color, &r, &g, &b, &a);
        cairo_save(cr);
        cairo_set_source_rgba(cr, r, g, b, a);
        cairo_mask_surface(cr, ent->surface, x, y);
        cairo_restore(cr);
    } else {
        cairo_save(cr);
        cairo_set_source_surface(cr, ent->surface, x, y);
        cairo_paint(cr);
        cairo_restore(cr);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* .desktop entry resolution (256-slot LRU cache keyed by appid)      */
/* ------------------------------------------------------------------ */

static void app_dirs_add(char dirs[][1024], int *n, int max, const char *raw) {
    if (!raw || !raw[0] || *n >= max) return;
    char buf[1024];
    str_copy(buf, sizeof(buf), raw);
    strip_trailing_slashes(buf);
    for (int i = 0; i < *n; i++)
        if (strcmp(dirs[i], buf) == 0) return;
    str_copy(dirs[(*n)++], 1024, buf);
}

static void app_dirs(char dirs[][1024], int *ndirs) {
    int n = 0;
    const char *home = env_or_empty("HOME");
    const char *xdg_home = env_or_empty("XDG_DATA_HOME");
    char p[1024];
    if (xdg_home[0]) {
        path_join(p, sizeof(p), xdg_home, "applications");
        app_dirs_add(dirs, &n, 8, p);
    } else if (home[0]) {
        path_join(p, sizeof(p), home, ".local/share/applications");
        app_dirs_add(dirs, &n, 8, p);
    }

    const char *xdg = env_or_empty("XDG_DATA_DIRS");
    char copy[1024];
    str_copy(copy, sizeof(copy), xdg[0] ? xdg : "/usr/local/share:/usr/share");
    char *save = NULL;
    for (char *tok = strtok_r(copy, ":", &save); tok && n < 8;
         tok = strtok_r(NULL, ":", &save)) {
        if (!tok[0]) continue;
        strip_trailing_slashes(tok);
        path_join(p, sizeof(p), tok, "applications");
        app_dirs_add(dirs, &n, 8, p);
    }
    *ndirs = n;
}

/* Scan one .desktop file; returns true and fills icon_out on match. */
static bool desktop_match(const char *path, const char *appid_l,
                          const char *title_l, char *icon_out, size_t icon_len) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char name[160] = "", icon[320] = "", exec[320] = "", wmclass[160] = "";
    char line[512];
    bool in_entry = false;
    while (fgets(line, sizeof(line), f)) {
        char *t = trim(line);
        if (!t[0] || t[0] == '#') continue;
        if (t[0] == '[') {
            if (in_entry) break;
            if (strcmp(t, "[Desktop Entry]") == 0) in_entry = true;
            continue;
        }
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(t);
        char *v = trim(eq + 1);
        if (!strcmp(k, "Name")) str_copy(name, sizeof(name), v);
        else if (!strcmp(k, "Icon")) str_copy(icon, sizeof(icon), v);
        else if (!strcmp(k, "Exec")) str_copy(exec, sizeof(exec), v);
        else if (!strcmp(k, "StartupWMClass"))
            str_copy(wmclass, sizeof(wmclass), v);
    }
    fclose(f);
    if (!icon[0]) return false;

    char base[256];
    const char *slash = strrchr(path, '/');
    str_copy(base, sizeof(base), slash ? slash + 1 : path);
    char *dot = strstr(base, ".desktop");
    if (dot) *dot = '\0';
    char base_l[256];
    lower_copy(base_l, sizeof(base_l), base);

    char wm_l[160] = "", name_l[160] = "";
    lower_copy(wm_l, sizeof(wm_l), wmclass);
    lower_copy(name_l, sizeof(name_l), name);

    /* Exec: first word, basename only. */
    char exe_l[160] = "";
    char *sp = strchr(exec, ' ');
    if (sp) *sp = '\0';
    const char *eslash = strrchr(exec, '/');
    lower_copy(exe_l, sizeof(exe_l), eslash ? eslash + 1 : exec);

    bool match = false;
    if (wm_l[0] && ((appid_l[0] && strcmp(wm_l, appid_l) == 0) ||
                    (title_l[0] && strcmp(wm_l, title_l) == 0)))
        match = true;
    else if (base_l[0] && ((appid_l[0] && strcmp(base_l, appid_l) == 0) ||
                           (title_l[0] && strcmp(base_l, title_l) == 0)))
        match = true;
    else if (name_l[0] && ((appid_l[0] && strcmp(name_l, appid_l) == 0) ||
                           (title_l[0] && strcmp(name_l, title_l) == 0)))
        match = true;
    else if (exe_l[0] && appid_l[0] && strcmp(exe_l, appid_l) == 0)
        match = true;
    else if (base_l[0] && appid_l[0] &&
             strncmp(base_l, appid_l, strlen(base_l)) == 0 &&
             appid_l[strlen(base_l)] == '.')
        match = true; /* e.g. app_id "thunar.0" vs thunar.desktop */

    if (!match) return false;
    str_copy(icon_out, icon_len, icon);
    return true;
}

static uint16_t desktop_cache_find_id(const char *key_l, uint32_t h) {
    for (uint16_t id = desktop_cache.buckets[h & DESKTOP_BUCKET_MASK]; id;
         id = desktop_cache.links[id - 1].hash_next) {
        if (desktop_cache.links[id - 1].hash == h &&
            strcmp(desktop_cache.entries[id - 1].key, key_l) == 0) {
            return id;
        }
    }
    return 0;
}

static void desktop_cache_put(const char *key_l, uint32_t h, const char *icon,
                              bool found) {
    uint16_t id = desktop_cache_find_id(key_l, h);
    if (id) {
        DesktopEntry *ent = &desktop_cache.entries[id - 1];
        str_copy(ent->icon, sizeof(ent->icon), found ? icon : "");
        ent->found = found;
        lru_touch(&desktop_cache.meta, desktop_cache.links, id);
        return;
    }
    id = lru_acquire(&desktop_cache.meta, desktop_cache.buckets,
                     DESKTOP_BUCKET_MASK, desktop_cache.links, MAX_DESKTOP,
                     NULL);
    DesktopEntry *ent = &desktop_cache.entries[id - 1];
    str_copy(ent->key, sizeof(ent->key), key_l);
    str_copy(ent->icon, sizeof(ent->icon), found ? icon : "");
    ent->found = found;
    hash_insert(desktop_cache.buckets, DESKTOP_BUCKET_MASK,
                desktop_cache.links, id, h);
    lru_push_front(&desktop_cache.meta, desktop_cache.links, id);
}

static bool desktop_icon(const char *appid, const char *title, char *out,
                         size_t outlen) {
    /* Key by appid alone when present so dynamic window titles don't churn
     * the cache; fall back to title only when appid is empty. */
    const char *raw_key = (appid && appid[0]) ? appid : (title ? title : "");
    char key_l[256];
    lower_copy(key_l, sizeof(key_l), raw_key);
    if (!key_l[0]) return false;

    uint32_t h = hash_str_size(key_l, 0);
    uint16_t hit = desktop_cache_find_id(key_l, h);
    if (hit) {
        lru_touch(&desktop_cache.meta, desktop_cache.links, hit);
        const DesktopEntry *ent = &desktop_cache.entries[hit - 1];
        if (!ent->found) return false;
        str_copy(out, outlen, ent->icon);
        return true;
    }

    char appid_l[128], title_l[128];
    lower_copy(appid_l, sizeof(appid_l), appid);
    lower_copy(title_l, sizeof(title_l), title);

    char dirs[8][1024];
    int ndirs = 0;
    app_dirs(dirs, &ndirs);
    bool found = false;
    char icon[320] = "";
    for (int d = 0; d < ndirs && !found; d++) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *de;
        while (!found && (de = readdir(dir))) {
            size_t len = strlen(de->d_name);
            if (len < 8 || strcmp(de->d_name + len - 8, ".desktop") != 0)
                continue;
            char path[1200];
            path_join(path, sizeof(path), dirs[d], de->d_name);
            if (desktop_match(path, appid_l, title_l, icon, sizeof(icon)))
                found = true;
        }
        closedir(dir);
    }

    desktop_cache_put(key_l, h, icon, found);
    if (!found) return false;
    str_copy(out, outlen, icon);
    return true;
}

/* ------------------------------------------------------------------ */
/* Steam library artwork (one-shot deduplicated scan + mtime guard)   */
/* ------------------------------------------------------------------ */

/* Choose the best icon file inside a Steam librarycache/<appid>/ folder. */
static bool steam_icon_path(int appid, char *out, size_t outlen) {
    const char *home = env_or_empty("HOME");
    char roots[4][1024];
    int nroots = 0;
    if (home[0]) {
        path_join(roots[nroots++], sizeof(roots[0]), home, ".local/share/Steam");
        path_join(roots[nroots++], sizeof(roots[0]), home, ".steam/steam");
    }

    for (int r = 0; r < nroots; r++) {
        char dir[1024];
        path_join_num(dir, sizeof(dir), roots[r], "appcache/librarycache", appid);
        DIR *d = opendir(dir);
        if (!d) continue;

        char best[1024] = "";
        long best_size = -1;
        struct dirent *de;
        while ((de = readdir(d))) {
            size_t len = strlen(de->d_name);
            if (len < 5 || strcmp(de->d_name + len - 4, ".jpg") != 0) continue;
            if (strncmp(de->d_name, "header", 6) == 0 ||
                strncmp(de->d_name, "library", 7) == 0)
                continue;
            char p[1200];
            path_join(p, sizeof(p), dir, de->d_name);
            struct stat st;
            if (stat(p, &st) != 0) continue;
            /* The app icon is a small square image; pick the smallest one. */
            if (best_size < 0 || (long)st.st_size < best_size) {
                best_size = (long)st.st_size;
                str_copy(best, sizeof(best), p);
            }
        }
        if (!best[0]) {
            /* No small jpg: fall back to a logo.png if present. */
            char p[1200];
            path_join(p, sizeof(p), dir, "logo.png");
            if (file_exists(p)) str_copy(best, sizeof(best), p);
        }
        closedir(d);
        if (best[0]) {
            str_copy(out, outlen, best);
            return true;
        }
    }
    return false;
}

/* Parse "appid"/"name" pairs from an appmanifest_*.acf file. */
static bool parse_manifest(const char *path, int *appid, char *name,
                           size_t namelen) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    *appid = -1;
    name[0] = '\0';
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *open = strchr(line, '"');
        if (!open) continue;
        char *close = strchr(open + 1, '"');
        if (!close) continue;
        *close = '\0';
        char *key = open + 1;
        char *val = close + 1;
        while (*val == ' ' || *val == '\t') val++;
        char *vopen = strchr(val, '"');
        if (!vopen) continue;
        char *vclose = strchr(vopen + 1, '"');
        if (!vclose) continue;
        *vclose = '\0';
        if (!strcmp(key, "appid")) *appid = atoi(vopen + 1);
        else if (!strcmp(key, "name"))
            str_copy(name, namelen, vopen + 1);
    }
    fclose(f);
    return *appid > 0 && name[0] != '\0';
}

static void steam_add_root(char roots[][1024], int *nroots, const char *raw) {
    if (!raw || !raw[0] || *nroots >= MAX_STEAM_ROOTS) return;
    char buf[1024];
    str_copy(buf, sizeof(buf), raw);
    strip_trailing_slashes(buf);
    for (int i = 0; i < *nroots; i++)
        if (strcmp(roots[i], buf) == 0) return;
    str_copy(roots[(*nroots)++], 1024, buf);
}

static void steam_record_entry(const char *name_l, int id) {
    if (!name_l[0] || id <= 0) return;
    for (int i = 0; i < g_steam.nentries; i++) {
        if (strcmp(g_steam.entries[i].name, name_l) == 0) {
            g_steam.entries[i].appid = id;
            return;
        }
    }
    if (g_steam.nentries < MAX_STEAM) {
        str_copy(g_steam.entries[g_steam.nentries].name,
                 sizeof(g_steam.entries[0].name), name_l);
        g_steam.entries[g_steam.nentries].appid = id;
        g_steam.nentries++;
    }
}

static bool steam_needs_rescan(const char *home) {
    if (!g_steam.scanned) return true;
    if (strcmp(g_steam.env_home, home) != 0) return true;

    for (int i = 0; i < g_steam.ndirs; i++) {
        struct stat st;
        bool exists = (stat(g_steam.dirs[i].dir, &st) == 0 && S_ISDIR(st.st_mode));
        if (exists != g_steam.dirs[i].existed) return true;
        if (exists &&
            (st.st_mtim.tv_sec != g_steam.dirs[i].mtime ||
             st.st_mtim.tv_nsec != g_steam.dirs[i].mtime_nsec)) {
            return true;
        }
    }
    if (g_steam.vdf_path[0] &&
        (g_steam.vdf_existed || (g_steam.ndirs > 0 && g_steam.dirs[0].existed))) {
        struct stat vst;
        bool vexists = (stat(g_steam.vdf_path, &vst) == 0 && S_ISREG(vst.st_mode));
        if (vexists != g_steam.vdf_existed) return true;
        if (vexists &&
            (vst.st_mtim.tv_sec != g_steam.vdf_mtime ||
             vst.st_mtim.tv_nsec != g_steam.vdf_mtime_nsec)) {
            return true;
        }
    }
    return false;
}

static void steam_scan(const char *home) {
    steam_cache_invalidate();
    str_copy(g_steam.env_home, sizeof(g_steam.env_home), home);
    g_steam.scanned = true;
    if (!home[0]) return;

    char roots[MAX_STEAM_ROOTS][1024];
    int nroots = 0;
    char primary[1024];
    path_join(primary, sizeof(primary), home, ".local/share/Steam");
    steam_add_root(roots, &nroots, primary);

    /* Extra libraries from libraryfolders.vdf (parsed once per scan). */
    path_join(g_steam.vdf_path, sizeof(g_steam.vdf_path), primary,
              "steamapps/libraryfolders.vdf");
    struct stat vst;
    if (stat(g_steam.vdf_path, &vst) == 0 && S_ISREG(vst.st_mode)) {
        g_steam.vdf_existed = true;
        g_steam.vdf_mtime = vst.st_mtim.tv_sec;
        g_steam.vdf_mtime_nsec = vst.st_mtim.tv_nsec;
        FILE *vf = fopen(g_steam.vdf_path, "r");
        if (vf) {
            char line[512];
            while (fgets(line, sizeof(line), vf)) {
                char *p = strstr(line, "\"path\"");
                if (!p) continue;
                char *v1 = strchr(p + 6, '"');
                if (!v1) continue;
                char *v2 = strchr(v1 + 1, '"');
                if (!v2) continue;
                *v2 = '\0';
                steam_add_root(roots, &nroots, v1 + 1);
            }
            fclose(vf);
        }
    }

    for (int r = 0; r < nroots && g_steam.ndirs < MAX_STEAM_ROOTS; r++) {
        char dir[1024];
        path_join(dir, sizeof(dir), roots[r], "steamapps");
        struct stat st;
        bool exists = (stat(dir, &st) == 0 && S_ISDIR(st.st_mode));
        if (exists) {
            bool same_inode = false;
            for (int j = 0; j < g_steam.ndirs; j++) {
                if (g_steam.dirs[j].existed &&
                    g_steam.dirs[j].dev == st.st_dev &&
                    g_steam.dirs[j].ino == st.st_ino) {
                    same_inode = true;
                    break;
                }
            }
            if (same_inode) continue;
        }

        SteamDirState *ds = &g_steam.dirs[g_steam.ndirs++];
        str_copy(ds->dir, sizeof(ds->dir), dir);
        ds->existed = exists;
        if (!exists) continue;
        ds->mtime = st.st_mtim.tv_sec;
        ds->mtime_nsec = st.st_mtim.tv_nsec;
        ds->dev = st.st_dev;
        ds->ino = st.st_ino;

        DIR *d = opendir(dir);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strncmp(de->d_name, "appmanifest_", 12) != 0) continue;
            char path[1200];
            path_join(path, sizeof(path), dir, de->d_name);
            int id = 0;
            char name[192];
            if (!parse_manifest(path, &id, name, sizeof(name))) continue;
            char name_l[128];
            lower_copy(name_l, sizeof(name_l), name);
            steam_record_entry(name_l, id);
        }
        closedir(d);
    }
}

/* Map a window title (or a "steam_app_<id>" app id) to a Steam appid. */
static int steam_appid_for(const char *appid, const char *title) {
    if (appid && !strncmp(appid, "steam_app_", 10))
        return atoi(appid + 10);

    char title_l[128];
    lower_copy(title_l, sizeof(title_l), title);
    if (!title_l[0]) return 0;

    const char *home = env_or_empty("HOME");
    if (steam_needs_rescan(home))
        steam_scan(home);

    for (int i = 0; i < g_steam.nentries; i++)
        if (strcmp(g_steam.entries[i].name, title_l) == 0)
            return g_steam.entries[i].appid;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public application-icon lookup                                     */
/* ------------------------------------------------------------------ */

cairo_surface_t *icon_lookup_app(const char *appid, const char *title,
                                 int size, const char *fallback_icon) {
    if (size <= 0) return NULL;
    /* Key on appid alone when present so dynamic window titles (browser tabs,
     * terminal cwds, song titles) don't churn and exhaust the 256-slot cache. */
    bool use_appid = (appid && appid[0]);
    char key[256];
    char *kp = key;
    char *kend = key + sizeof(key) - 1;
    str_append(&kp, kend, "app:");
    str_append(&kp, kend, use_appid ? appid : (title ? title : ""));
    *kp = '\0';

    const IconEntry *hit = NULL;
    if (cache_find_entry(key, size, &hit))
        return hit ? hit->surface : NULL;

    cairo_surface_t *sur = NULL;

    /* 1-2. The app id (or bare single-token title) as theme icon names. */
    if (use_appid) sur = icon_lookup(appid, size);
    if (!sur && title && title[0] && !strpbrk(title, " /\\"))
        sur = icon_lookup(title, size);

    /* 3. Matching desktop entry (Icon= may be a theme name or a path). */
    if (!sur) {
        char icon[320];
        if (desktop_icon(appid, title, icon, sizeof(icon)))
            sur = icon_lookup(icon, size);
    }

    /* 4. Steam library artwork. */
    if (!sur) {
        int id = steam_appid_for(appid, title);
        if (id > 0) {
            char path[1200];
            if (steam_icon_path(id, path, sizeof(path)))
                sur = icon_lookup(path, size);
        }
    }

    /* 5. Configured fallback icon name (e.g. the bundled "app" icon), then
     *    the generic executable icon from the theme. */
    if (!sur && fallback_icon && fallback_icon[0])
        sur = icon_named(fallback_icon, size);
    if (!sur) sur = icon_lookup("application-x-executable", size);

    const IconEntry *ent =
        cache_put_entry(key, size, sur ? cairo_surface_reference(sur) : NULL,
                        false);
    return ent ? ent->surface : NULL;
}
