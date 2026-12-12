/* tray.h — StatusNotifierItem host (system tray). */
#ifndef MP_TRAY_H
#define MP_TRAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <cairo/cairo.h>

/* Start the SNI watcher. Returns the DBus fd to poll, or -1 when the tray is
 * unavailable (no session bus or another watcher already running). */
int tray_init(char *err, size_t errlen);
void tray_shutdown(void);
bool tray_active(void);
int tray_fd(void);
void tray_dispatch(void);

void tray_set_callback(void (*cb)(void *ud), void *ud);

int tray_item_count(void);
const char *tray_item_title(int idx);
cairo_surface_t *tray_item_icon(int idx, int size);
void tray_item_activate(int idx);
void tray_item_menu(int idx);

#endif
