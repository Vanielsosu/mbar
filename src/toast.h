/* toast.h — transient notification popups on top of the screen. */
#ifndef MP_TOAST_H
#define MP_TOAST_H

#include <stdbool.h>

#include "config.h"
#include "wayland.h"

typedef struct Toast Toast;

/* Create the toast layer. Returns NULL when there is no notification server
 * (disabled or another daemon owns the name) — toasts then simply do not
 * exist and the panel keeps working. */
Toast *toast_init(const Config *cfg, Wl *wl);
void toast_destroy(Toast *t);
/* Apply a new config generation in place (SIGHUP reload). The toast struct
 * keeps its own copy of the settings: it never points into the config arena.
 * Geometry changes drop existing surfaces; the next toast_sync() recreates
 * them. */
void toast_reload(Toast *t, const Config *cfg);

/* Pick the output the toasts appear on ("", NULL or unknown => compositor
 * default). Changing the output recreates the toast surfaces. */
void toast_set_output(Toast *t, const char *output);

/* Create, update, reposition and remove toast surfaces to match the set of
 * currently-popupped notifications. Cheap enough to call every loop pass. */
void toast_sync(Toast *t, long long now_ms);

/* Absolute monotonic deadline for the next toast change (0 = none). */
long long toast_next_deadline(Toast *t);

#endif
