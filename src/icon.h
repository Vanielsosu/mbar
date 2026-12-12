/* icon.h — icon theme lookup with caching. */
#ifndef MP_ICON_H
#define MP_ICON_H

#include <cairo/cairo.h>

/* Look up `name` (theme icon name, absolute path or app id) at `size` px.
 * Returns a cached cairo surface, or NULL. Do not destroy the result. */
cairo_surface_t *icon_lookup(const char *name, int size);

/* True when an icon is available for name/size (cheap, uses icon_lookup). */
int icon_available(const char *name, int size);

#endif
