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
/* Underlying libdbus connection (for attaching a core DbusGlue); NULL when
 * the tray is unavailable. */
struct DBusConnection *tray_connection(void);

void tray_set_callback(void (*cb)(void *ud), void *ud);

/* Preferred tray icon pixel size: when an item offers several IconPixmap
 * variants, metadata fetch picks the smallest one >= this size (or the
 * largest available). The tray widget calls this from its create with its
 * configured icon_size; default is 16 px. */
void tray_set_icon_size(int size);

int tray_item_count(void);
uint64_t tray_item_id(int idx);
int tray_item_index_by_id(uint64_t id);
const char *tray_item_title(int idx);
cairo_surface_t *tray_item_icon(int idx, int size);
void tray_item_activate(int idx);
void tray_item_menu(int idx);

/* Menu support. Items that expose a com.canonical.dbusmenu object need a
 * client-side drop-down instead of Activate/ContextMenu calls. */
#define TRAY_MENU_MAX 48

typedef struct {
    int id;
    char label[128];
    bool separator;
    bool enabled;
    bool submenu;
} TrayMenuRow;

enum {
    TRAY_MENU_NONE = 0,
    TRAY_MENU_ACTIVATE = 1,
    TRAY_MENU_CONTEXT = 2,
    TRAY_MENU_DBUS = 3,
};

int tray_item_menu_kind(int idx);
int tray_menu_fetch(int idx, int parent_id, TrayMenuRow *rows, int max);
void tray_menu_activate(int idx, int id);

#endif
