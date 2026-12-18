/* dbus_glue.h — bridge libdbus watch/timeout callbacks onto a Reactor.
 *
 * libdbus normally expects the application to poll its connection fd via
 * dbus_connection_read_write_dispatch() or to supply watch/timeout
 * functions for a main loop. Attaching a DbusGlue installs watch and
 * timeout functions that register the connection's fds and timers on an
 * mbar Reactor, so D-Bus I/O and timeout dispatch run on the same poll()
 * loop as Wayland, the compositor IPC and Lua watch pipes.
 *
 * The glue does not own the connection: detach it before destroying or
 * closing the DBusConnection.
 */
#ifndef MBAR_CORE_DBUS_GLUE_H
#define MBAR_CORE_DBUS_GLUE_H

#include <dbus/dbus.h>

#include "reactor.h"

typedef struct DbusGlue DbusGlue;

/* Attach watch/timeout dispatch for `conn` to `r`. Returns NULL on OOM or
 * bad arguments. The caller must keep `r` alive and call dbus_glue_detach()
 * before destroying `conn` or the reactor. */
DbusGlue *dbus_glue_attach(Reactor *r, DBusConnection *conn);

/* Remove all watches/timers registered by the glue and restore libdbus's
 * default watch/timeout functions. Safe with NULL. */
void dbus_glue_detach(DbusGlue *g);

#endif /* MBAR_CORE_DBUS_GLUE_H */
