/* icon.c — small XDG icon theme lookup with a cache. */

#include "icon.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "render.h"

#define MAX_ICONS 256

typedef struct {
    char key[192];
    int size;
    cairo_surface_t *surface;
} IconEntry;

static IconEntry cache[MAX_ICONS];
static int ncache;

static const int sizes[] = { 16, 22, 24, 32, 48, 64, 96, 128, 256 };

static bool file_exists(const char *p) {
    return access(p, R_OK) == 0;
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

    const char *themes[] = { "hicolor", "Adwaita", "breeze", "Papirus" };
    const char *cats[] = { "apps", "applications", "actions", "status", "devices", "mimetypes", "places" };
    const int ncats = (int)(sizeof(cats) / sizeof(cats[0]));

    for (int d = 0; d < ndirs; d++) {
        if (!home && d < 2) continue;
        for (int t = 0; t < 4; t++) {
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

cairo_surface_t *icon_lookup(const char *name, int size) {
    if (!name || !*name || size <= 0) return NULL;
    char key[192];
    snprintf(key, sizeof(key), "%s", name);

    for (int i = 0; i < ncache; i++)
        if (cache[i].size == size && strcmp(cache[i].key, key) == 0)
            return cache[i].surface;

    cairo_surface_t *sur = load_uncached(key, size);
    if (!sur) return NULL;
    if (ncache < MAX_ICONS) {
        snprintf(cache[ncache].key, sizeof(cache[ncache].key), "%s", key);
        cache[ncache].size = size;
        cache[ncache].surface = sur;
        ncache++;
    }
    return sur;
}

int icon_available(const char *name, int size) {
    return icon_lookup(name, size) != NULL;
}
