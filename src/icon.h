/* icon.h — icon theme lookup with caching. */
#ifndef MP_ICON_H
#define MP_ICON_H

#include <stdbool.h>

#include <cairo/cairo.h>

/* Look up `name` (theme icon name, absolute path or app id) at `size` px.
 * Returns a cached cairo surface, or NULL. Do not destroy the result. */
cairo_surface_t *icon_lookup(const char *name, int size);

/* True when an icon is available for name/size (cheap, uses icon_lookup). */
int icon_available(const char *name, int size);

/* Number of valid entries currently in the icon cache (used for memory
 * reports). */
int icon_cache_count(void);

/* Clear all cached icons, negative lookups, resolved theme/directory chains,
 * desktop entry mappings, and Steam library state. Do not call while callers
 * still hold borrowed pointers returned by icon_lookup() or icon_named(). */
void icon_clear_cache(void);

/* Resolve the icon of an application window: tries the app id and title as
 * theme icons, then a matching .desktop entry's Icon=, then Steam library
 * artwork, and finally the generic application icon. Returns a cached
 * surface owned by the icon cache (do not destroy). */
cairo_surface_t *icon_lookup_app(const char *appid, const char *title,
                                 int size, const char *fallback_icon);

/* Set the folder searched first for named icons ([general] icons-path).
 * NULL or "" disables the user folder; bundled defaults are still used.
 * Accepts a leading "~" (expanded with $HOME). */
void icon_set_path(const char *dir);

/* Look up a named icon file (e.g. "wifi" or "wifi.png") in the icons-path
 * folder, then in the bundled default folders. Returns a cached surface
 * (never destroy) or NULL when no file matches. */
cairo_surface_t *icon_named(const char *name, int size);

/* True when the named icon exists and is monochrome (grayscale/white), so it
 * should be tinted with the bar foreground colour when drawn. */
bool icon_named_is_mono(const char *name, int size);

/* Draw the named icon at x,y at size x size. Monochrome icons are tinted
 * with `color`; coloured icons are painted as-is. Returns false when the
 * icon is missing (caller can fall back to a glyph). */
bool icon_draw(cairo_t *cr, const char *name, int size, int x, int y,
               const char *color);

/* Fit a sw x sh image into a box_w x box_h box while preserving its aspect
 * ratio. Writes the drawn size (dw, dh) and the centred top-left offset
 * (dx, dy) inside the box. Degenerate inputs (non-positive dimensions) or
 * NULL outputs are handled gracefully; dw/dh are clamped to >= 1 for valid
 * inputs. Pure helper used by the tray pixmap decoder and unit tests. */
void icon_fit_box(int sw, int sh, int box_w, int box_h, int *dw, int *dh,
                  int *dx, int *dy);

/* Choose the best pixmap from a StatusNotifierItem IconPixmap list (ws[i] x
 * hs[i]) for a `want` px target: the index of the smallest pixmap whose
 * larger side is >= want, otherwise the index of the largest pixmap,
 * otherwise -1 (count <= 0, NULL arrays or no valid entry). Entries with
 * non-positive dimensions are ignored. Pure helper used by tray.c. */
int icon_pick_pixmap_size(const int *ws, const int *hs, int count, int want);

#endif
