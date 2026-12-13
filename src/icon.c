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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "render.h"

#define MAX_ICONS 256
#define MAX_DESKTOP 64   /* cached app_id -> icon name entries */
#define MAX_STEAM 256    /* cached title/app_id -> steam appid entries */
#define MAX_THEMES 8

typedef struct {
    char key[256];
    int size;
    cairo_surface_t *surface;
} IconEntry;

static IconEntry cache[MAX_ICONS];
static int ncache;

static struct {
    char key[512];   /* lower-case app id or title */
    char icon[512];  /* theme icon name or absolute path */
    bool found;      /* false = scanned, no entry */
} desktop_cache[MAX_DESKTOP];
static int ndesktop;

static struct {
    char name[128];  /* lower-case manifest name (or steam_app_<id> key) */
    int appid;
} steam_cache[MAX_STEAM];
static int nsteam;

static const int sizes[] = { 16, 22, 24, 32, 48, 64, 96, 128, 256 };

static bool file_exists(const char *p) {
    return access(p, R_OK) == 0;
}

/* Bounded string helpers. Keeping the snprintf calls in helpers whose
 * arguments are ordinary pointers keeps -Wformat-truncation quiet while the
 * truncation itself can never overflow the destination. */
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

static void path_join(char *dst, size_t dstlen, const char *a, const char *b) {
    if (!dstlen) return;
    char *p = dst;
    char *end = dst + dstlen - 1;
    str_append(&p, end, a ? a : "");
    str_append(&p, end, "/");
    str_append(&p, end, b ? b : "");
    *p = '\0';
}

static void path_join3(char *dst, size_t dstlen, const char *a, const char *b,
                       const char *c) {
    if (!dstlen) return;
    char *p = dst;
    char *end = dst + dstlen - 1;
    str_append(&p, end, a ? a : "");
    str_append(&p, end, "/");
    str_append(&p, end, b ? b : "");
    str_append(&p, end, "/");
    str_append(&p, end, c ? c : "");
    *p = '\0';
}

static void path_join_num(char *dst, size_t dstlen, const char *a,
                          const char *b, int num) {
    if (!dstlen) return;
    char *p = dst;
    char *end = dst + dstlen - 1;
    str_append(&p, end, a ? a : "");
    str_append(&p, end, "/");
    str_append(&p, end, b ? b : "");
    str_append(&p, end, "/");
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

/* Read the configured icon theme from the GTK settings files. */
static bool gtk_icon_theme(char *out, size_t len) {
    const char *home = getenv("HOME");
    const char *names[] = { "/gtk-4.0/settings.ini", "/gtk-3.0/settings.ini" };
    for (int i = 0; i < 2; i++) {
        char path[512];
        path_join(path, sizeof(path), home ? home : "", names[i]);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *p = strstr(line, "gtk-icon-theme-name");
            if (!p) continue;
            p = strchr(p, '=');
            if (!p) continue;
            p++;
            while (*p == ' ' || *p == '\t') p++;
            char *e = p;
            while (*e && *e != '\n' && *e != '\r') e++;
            *e = '\0';
            if (*p) {
                str_copy(out, len, p);
                fclose(f);
                return true;
            }
        }
        fclose(f);
    }
    return false;
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r'))
        *--e = '\0';
    return s;
}

/* Parse Inherits= from <dir>/<theme>/index.theme, appending parent themes. */
static void theme_parents(const char *dir, const char *theme, char themes[][96],
                          int *nthemes) {
    char path[1024];
    path_join3(path, sizeof(path), dir, theme, "index.theme");
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = strchr(line, '=');
        if (!p) continue;
        *p = '\0';
        if (strcasecmp(trim(line), "Inherits") != 0) continue;
        char *save = NULL;
        for (char *tok = strtok_r(trim(p + 1), ",;", &save); tok;
             tok = strtok_r(NULL, ",;", &save)) {
            char *t = trim(tok);
            if (!*t || *nthemes >= MAX_THEMES) continue;
            bool dup = false;
            for (int i = 0; i < *nthemes; i++)
                if (strcasecmp(themes[i], t) == 0) dup = true;
            if (!dup) snprintf(themes[(*nthemes)++], 96, "%s", t);
        }
    }
    fclose(f);
}

static cairo_surface_t *try_load(const char *dir, const char *theme,
                                 const char *category, int size,
                                 const char *name) {
    char path[512];
    const char *exts[] = { "png", "svg", "xpm" };
    for (int e = 0; e < 3; e++) {
        if (size > 0) {
            snprintf(path, sizeof(path), "%s/%s/%dx%d/%s/%s.%s", dir, theme,
                     size, size, category, name, exts[e]);
            if (file_exists(path))
                return render_image_load(path, size, size, RENDER_MODE_FIT);
        }
        snprintf(path, sizeof(path), "%s/%s/scalable/%s/%s.%s", dir, theme,
                 category, name, exts[e]);
        if (file_exists(path))
            return render_image_load(path, size, size, RENDER_MODE_FIT);
    }
    return NULL;
}

static cairo_surface_t *load_uncached(const char *name, int size) {
    char tmp[512];
    if (name[0] == '/') {
        if (file_exists(name))
            return render_image_load(name, size, size, RENDER_MODE_FIT);
        return NULL;
    }

    const char *home = getenv("HOME");
    char dirs[8][256];
    int ndirs = 0;
    snprintf(dirs[ndirs++], 256, "%s/.local/share/icons", home ? home : "");
    snprintf(dirs[ndirs++], 256, "%s/.icons", home ? home : "");
    snprintf(dirs[ndirs++], 256, "/usr/local/share/icons");
    snprintf(dirs[ndirs++], 256, "/usr/share/icons");
    const char *xdg = getenv("XDG_DATA_DIRS");
    if (xdg) {
        char copy[1024];
        snprintf(copy, sizeof(copy), "%s", xdg);
        char *save = NULL;
        for (char *tok = strtok_r(copy, ":", &save); tok && ndirs < 8;
             tok = strtok_r(NULL, ":", &save)) {
            snprintf(dirs[ndirs++], 256, "%s/icons", tok);
        }
    }

    /* Theme order: the configured GTK theme, its Inherits parents, then the
     * common fallbacks and hicolor (where most application icons live). */
    char themes[MAX_THEMES][96];
    int nthemes = 0;
    char configured[96] = "";
    if (gtk_icon_theme(configured, sizeof(configured)))
        snprintf(themes[nthemes++], 96, "%s", configured);
    const char *fallbacks[] = { "hicolor", "Adwaita", "breeze", "breeze-dark",
                                "Papirus", "Papirus-Dark" };
    for (int i = 0; i < 6; i++) {
        bool dup = false;
        for (int j = 0; j < nthemes; j++)
            if (strcasecmp(themes[j], fallbacks[i]) == 0) dup = true;
        if (!dup && nthemes < MAX_THEMES)
            snprintf(themes[nthemes++], 96, "%s", fallbacks[i]);
    }
    /* Add Inherits parents of the configured theme (before the fallbacks is
     * ideal, but inheriting after still finds the icons). */
    if (configured[0]) {
        for (int d = 0; d < ndirs; d++)
            theme_parents(dirs[d], configured, themes, &nthemes);
    }

    const char *cats[] = { "apps", "applications", "actions", "status",
                           "devices", "mimetypes", "places" };
    const int ncats = (int)(sizeof(cats) / sizeof(cats[0]));

    for (int d = 0; d < ndirs; d++) {
        if (!home && d < 2) continue;
        for (int t = 0; t < nthemes; t++) {
            for (int c = 0; c < ncats; c++) {
                for (int s = 0; s < (int)(sizeof(sizes) / sizeof(sizes[0])); s++) {
                    if (sizes[s] < size) continue;
                    cairo_surface_t *sur =
                        try_load(dirs[d], themes[t], cats[c], sizes[s], name);
                    if (sur) return sur;
                }
                cairo_surface_t *sur =
                    try_load(dirs[d], themes[t], cats[c], 0, name);
                if (sur) return sur;
            }
        }
    }

    /* pixmaps and flat names */
    snprintf(tmp, sizeof(tmp), "/usr/share/pixmaps/%s.png", name);
    if (file_exists(tmp)) return render_image_load(tmp, size, size, RENDER_MODE_FIT);
    snprintf(tmp, sizeof(tmp), "/usr/share/pixmaps/%s.svg", name);
    if (file_exists(tmp)) return render_image_load(tmp, size, size, RENDER_MODE_FIT);
    return NULL;
}

static cairo_surface_t *cache_put(const char *key, int size,
                                  cairo_surface_t *sur) {
    if (!sur) return NULL;
    if (ncache < MAX_ICONS) {
        snprintf(cache[ncache].key, sizeof(cache[ncache].key), "%s", key);
        cache[ncache].size = size;
        cache[ncache].surface = sur;
        ncache++;
    }
    return sur;
}

cairo_surface_t *icon_lookup(const char *name, int size) {
    if (!name || !*name || size <= 0) return NULL;
    char key[192];
    snprintf(key, sizeof(key), "%s", name);

    for (int i = 0; i < ncache; i++)
        if (cache[i].size == size && strcmp(cache[i].key, key) == 0)
            return cache[i].surface;

    return cache_put(key, size, load_uncached(key, size));
}

int icon_available(const char *name, int size) {
    return icon_lookup(name, size) != NULL;
}

/* ------------------------------------------------------------------ */
/* .desktop entry resolution                                          */
/* ------------------------------------------------------------------ */

static void app_dirs(char dirs[][1024], int *ndirs) {
    int n = 0;
    const char *home = getenv("HOME");
    const char *xdg_home = getenv("XDG_DATA_HOME");
    char p[1024];
    if (xdg_home && xdg_home[0])
        snprintf(p, sizeof(p), "%s/applications", xdg_home);
    else
        snprintf(p, sizeof(p), "%s/.local/share/applications", home ? home : "");
    snprintf(dirs[n++], 1024, "%s", p);

    const char *xdg = getenv("XDG_DATA_DIRS");
    char copy[1024];
    snprintf(copy, sizeof(copy), "%s", xdg && xdg[0] ? xdg
             : "/usr/local/share:/usr/share");
    char *save = NULL;
    for (char *tok = strtok_r(copy, ":", &save); tok && n < 8;
         tok = strtok_r(NULL, ":", &save))
        snprintf(dirs[n++], 1024, "%s/applications", tok);
    *ndirs = n;
}

/* Scan one .desktop file; returns non-empty Icon= on match, NULL otherwise. */
static bool desktop_match(const char *path, const char *appid_l,
                          const char *title_l, char *icon_out, size_t icon_len) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char name[160] = "", icon[320] = "", exec[320] = "", wmclass[160] = "";
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(line);
        char *v = trim(eq + 1);
        if (!strcmp(k, "Name")) snprintf(name, sizeof(name), "%s", v);
        else if (!strcmp(k, "Icon")) snprintf(icon, sizeof(icon), "%s", v);
        else if (!strcmp(k, "Exec")) snprintf(exec, sizeof(exec), "%s", v);
        else if (!strcmp(k, "StartupWMClass"))
            snprintf(wmclass, sizeof(wmclass), "%s", v);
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
    if (wm_l[0] && (strcmp(wm_l, appid_l) == 0 || strcmp(wm_l, title_l) == 0))
        match = true;
    else if (strcmp(base_l, appid_l) == 0 || strcmp(base_l, title_l) == 0)
        match = true;
    else if (name_l[0] && (strcmp(name_l, appid_l) == 0 ||
                           strcmp(name_l, title_l) == 0))
        match = true;
    else if (exe_l[0] && strcmp(exe_l, appid_l) == 0)
        match = true;
    else if (base_l[0] && strncmp(base_l, appid_l, strlen(base_l)) == 0 &&
             appid_l[strlen(base_l)] == '.')
        match = true; /* e.g. app_id "thunar.0" vs thunar.desktop */

    if (!match) return false;
    snprintf(icon_out, icon_len, "%s", icon);
    return true;
}

static bool desktop_icon(const char *appid, const char *title, char *out,
                         size_t outlen) {
    char key[512];
    snprintf(key, sizeof(key), "%s|%s", appid ? appid : "",
             title ? title : "");
    char key_l[512];
    lower_copy(key_l, sizeof(key_l), key);
    for (int i = 0; i < ndesktop; i++) {
        if (strcmp(desktop_cache[i].key, key_l) != 0) continue;
        if (!desktop_cache[i].found) return false;
        snprintf(out, outlen, "%s", desktop_cache[i].icon);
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

    if (ndesktop < MAX_DESKTOP) {
        snprintf(desktop_cache[ndesktop].key,
                 sizeof(desktop_cache[ndesktop].key), "%s", key_l);
        snprintf(desktop_cache[ndesktop].icon,
                 sizeof(desktop_cache[ndesktop].icon), "%s", icon);
        desktop_cache[ndesktop].found = found;
        ndesktop++;
    }
    if (!found) return false;
    snprintf(out, outlen, "%s", icon);
    return true;
}

/* ------------------------------------------------------------------ */
/* Steam library artwork                                              */
/* ------------------------------------------------------------------ */

/* Choose the best icon file inside a Steam librarycache/<appid>/ folder. */
static bool steam_icon_path(int appid, char *out, size_t outlen) {
    const char *home = getenv("HOME");
    char roots[4][1024];
    int nroots = 0;
    snprintf(roots[nroots++], 1024, "%s/.local/share/Steam", home ? home : "");
    snprintf(roots[nroots++], 1024, "%s/.steam/steam", home ? home : "");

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
            snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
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
            snprintf(out, outlen, "%s", best);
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
            snprintf(name, namelen, "%s", vopen + 1);
    }
    fclose(f);
    return *appid > 0 && name[0] != '\0';
}

/* Map a window title (or a "steam_app_<id>" app id) to a Steam appid. */
static int steam_appid_for(const char *appid, const char *title) {
    if (appid && !strncmp(appid, "steam_app_", 10))
        return atoi(appid + 10);

    char title_l[128];
    lower_copy(title_l, sizeof(title_l), title);
    if (!title_l[0]) return 0;
    for (int i = 0; i < nsteam; i++)
        if (strcmp(steam_cache[i].name, title_l) == 0)
            return steam_cache[i].appid;

    /* Scan the manifests of every Steam library folder. */
    const char *home = getenv("HOME");
    char roots[16][1024];
    int nroots = 0;
    const char *steam_home = "/.local/share/Steam";
    snprintf(roots[nroots++], 1024, "%s%s", home ? home : "", steam_home);
    /* Extra libraries from libraryfolders.vdf */
    char vdf[1024];
    snprintf(vdf, sizeof(vdf), "%s/.local/share/Steam/steamapps/libraryfolders.vdf",
             home ? home : "");
    FILE *vf = fopen(vdf, "r");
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
            if (nroots < 16)
                snprintf(roots[nroots++], 1024, "%s", v1 + 1);
        }
        fclose(vf);
    }

    for (int r = 0; r < nroots; r++) {
        char dir[1024];
        path_join(dir, sizeof(dir), roots[r], "steamapps");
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
            if (nsteam < MAX_STEAM) {
                snprintf(steam_cache[nsteam].name,
                         sizeof(steam_cache[nsteam].name), "%s", name_l);
                steam_cache[nsteam].appid = id;
                nsteam++;
            }
            if (strcmp(name_l, title_l) == 0) {
                closedir(d);
                return id;
            }
        }
        closedir(d);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public application-icon lookup                                     */
/* ------------------------------------------------------------------ */

cairo_surface_t *icon_lookup_app(const char *appid, const char *title,
                                 int size) {
    if (size <= 0) return NULL;
    char key[256];
    snprintf(key, sizeof(key), "app:%s|%s", appid ? appid : "",
             title ? title : "");
    for (int i = 0; i < ncache; i++)
        if (cache[i].size == size && strcmp(cache[i].key, key) == 0)
            return cache[i].surface;

    cairo_surface_t *sur = NULL;

    /* 1-2. The app id / title as theme icon names. */
    if (appid && appid[0]) sur = icon_lookup(appid, size);
    if (!sur && title && title[0]) sur = icon_lookup(title, size);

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

    /* 5. Generic executable icon. */
    if (!sur) sur = icon_lookup("application-x-executable", size);

    return cache_put(key, size, sur);
}
