/* theme.h — GTK/Qt desktop colour palette support.
 *
 * When [general] theme is "gtk", "qt" or "auto", mbar loads the desktop's
 * colour palette and (a) maps its own built-in default colours onto it and
 * (b) resolves "@token" colour strings in the configuration.
 */
#ifndef MBAR_THEME_H
#define MBAR_THEME_H

#include <stdbool.h>

/* "none" (default), "auto", "gtk" or "qt". */
void theme_load(const char *source);
bool theme_active(void);
const char *theme_source(void);

/* Map a colour string: "@token" resolves to the palette, known mbar default
 * colours are mapped onto the palette, everything else is returned as-is. */
const char *theme_color(const char *in);

#endif
