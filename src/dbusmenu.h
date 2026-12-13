/* dbusmenu.h — minimal com.canonical.dbusmenu client for tray menus. */
#ifndef MBAR_DBUSMENU_H
#define MBAR_DBUSMENU_H

#include <stdbool.h>

#include <dbus/dbus.h>

#define DBM_LABEL_MAX 128

typedef struct {
    int id;
    char label[DBM_LABEL_MAX];
    bool separator;
    bool enabled;
    bool submenu;   /* item opens a submenu: label gets a ">" marker */
} DbmRow;

/* Fetch the children of menu item `parent_id` (0 = root) of the dbusmenu at
 * (service, menu_path). Sends AboutToShow first so lazily-filled menus work.
 * Fills out[] with at most max rows and returns the number of rows, or -1 on
 * failure. */
int dbm_fetch(DBusConnection *conn, const char *service, const char *menu_path,
              int parent_id, DbmRow *out, int max);

/* Send Event(id, "clicked") to the dbusmenu item. */
void dbm_click(DBusConnection *conn, const char *service, const char *menu_path,
               int id);

#endif
