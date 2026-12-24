/* theme.h — GTK/Qt desktop colour palette support.
 *
 * When [general] theme is "gtk", "qt" or "auto", mbar loads the desktop's
 * colour palette and (a) maps its own built-in default colours onto it and
 * (b) resolves "@token" colour strings in the configuration.
 */
#ifndef MBAR_THEME_H
#define MBAR_THEME_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    double r, g, b, a;
} Rgba;

/* "none" (default), "auto", "gtk" or "qt". */
void theme_load(const char *source);
bool theme_active(void);
const char *theme_source(void);
/* Monotonic counter incremented on every theme_load() call so colour caches
 * automatically invalidate across theme switches and SIGHUP reloads. */
uint64_t theme_generation(void);

/* Resolve a "@token" (always, using mbar's built-in default palette when
 * inactive) or a known mbar default hex colour (when a desktop theme is
 * active) directly to its pre-parsed Rgba in O(1). Returns false for
 * custom/literal colours so callers can parse them as hex. */
bool theme_resolve_rgba(const char *in, Rgba *out);

/* Map a colour string: "@token" resolves to the palette (or mbar defaults when
 * inactive), known mbar default colours are mapped onto the active palette,
 * everything else is returned as-is. */
const char *theme_color(const char *in);

#endif
