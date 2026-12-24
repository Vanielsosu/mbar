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

#include <stdbool.h>
#include <stdint.h>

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

/* ---- Shared D-Bus message & iterator helpers ---------------------------- */

/* If `iter` points at a DBUS_TYPE_VARIANT, recurse into `val_out` and return
 * true. Safe with NULL arguments. */
bool dbus_iter_unwrap_variant(DBusMessageIter *iter, DBusMessageIter *val_out);

/* If `iter` points at a DBUS_TYPE_ARRAY, recurse into `arr_out` and return
 * true. Safe with NULL arguments. */
bool dbus_iter_enter_array(DBusMessageIter *iter, DBusMessageIter *arr_out);

/* Step through a dict-entry array (a{sv}). Skips malformed entries; on success
 * sets `*key_out` (non-NULL string) and `*var_out` (positioned at the entry's
 * DBUS_TYPE_VARIANT value), advances `arr_iter`, and returns true. */
bool dbus_iter_next_dict_entry(DBusMessageIter *arr_iter, const char **key_out,
                               DBusMessageIter *var_out);

/* Unwrap a DBUS_TYPE_VARIANT at `iter` and extract a typed basic value.
 * Return true on match, leaving `*out` unchanged on mismatch.
 * `dbus_iter_get_variant_objpath` accepts DBUS_TYPE_OBJECT_PATH or
 * DBUS_TYPE_STRING (some SNI implementations send paths as strings). */
bool dbus_iter_get_variant_str(DBusMessageIter *iter, const char **out);
bool dbus_iter_get_variant_objpath(DBusMessageIter *iter, const char **out);
bool dbus_iter_get_variant_u32(DBusMessageIter *iter, uint32_t *out);
bool dbus_iter_get_variant_i32(DBusMessageIter *iter, int32_t *out);
bool dbus_iter_get_variant_bool(DBusMessageIter *iter, bool *out);
bool dbus_iter_get_variant_byte(DBusMessageIter *iter, uint8_t *out);

/* Append a DBUS_TYPE_VARIANT wrapping a single basic value (`sig` must match
 * `type`, e.g. "s"/DBUS_TYPE_STRING, "i"/DBUS_TYPE_INT32, "b"/DBUS_TYPE_BOOLEAN). */
bool dbus_iter_append_variant_basic(DBusMessageIter *iter, const char *sig,
                                    int type, const void *val);

/* Send `msg` non-blockingly on `conn` and always unref `msg` (even if `conn`
 * is NULL). Returns true when queued. */
bool dbus_send_and_unref(DBusConnection *conn, DBusMessage *msg);

/* Send an empty method-return reply to `req` and unref it. */
bool dbus_send_empty_reply(DBusConnection *conn, DBusMessage *req);

/* Send a D-Bus error reply to `req` and unref it. */
bool dbus_send_reply_error(DBusConnection *conn, DBusMessage *req,
                           const char *err_name, const char *err_msg);

/* Send `msg` synchronously with `timeout_ms` timeout, always unreffing `msg`.
 * Returns the reply message (caller unrefs) or NULL on error/timeout. */
DBusMessage *dbus_call_sync_unref(DBusConnection *conn, DBusMessage *msg,
                                  int timeout_ms);

/* Callback for asynchronous D-Bus method calls.
 * On success: `reply` is the non-NULL method-return message (borrowed for the
 * duration of the callback), and `err_name`/`err_msg` are NULL.
 * On error/timeout/disconnect: `reply` is NULL and `err_name`/`err_msg`
 * describe the failure. `pending` is the completed DBusPendingCall handle. */
typedef void (*DbusPendingCb)(DBusPendingCall *pending, DBusMessage *reply,
                              const char *err_name, const char *err_msg,
                              void *ud);

/* Send `msg` asynchronously with `timeout_ms` timeout. Does NOT consume a ref
 * on `msg` (caller still unrefs `msg`). When `out_pending` is non-NULL, any
 * existing handle in `*out_pending` is cancelled first and the new caller-owned
 * DBusPendingCall* ref is stored there for later cancellation via
 * dbus_pending_cancel(). `cb` is never invoked synchronously. */
bool dbus_call_method_async(DBusConnection *conn, DBusMessage *msg,
                            int timeout_ms, DbusPendingCb cb, void *ud,
                            DBusPendingCall **out_pending);

/* Async org.freedesktop.DBus.Properties.GetAll(iface) call. */
bool dbus_get_all_props_async(DBusConnection *conn, const char *dest,
                              const char *path, const char *iface,
                              int timeout_ms, DbusPendingCb cb, void *ud,
                              DBusPendingCall **out_pending);

/* Cancel (if still in flight) and release a pending call stored in `*slot`,
 * clearing `*slot` to NULL. Safe with NULL slot/value and safe to call inside
 * DbusPendingCb to drop the caller's ref on the completed handle. */
void dbus_pending_cancel(DBusPendingCall **slot);

#endif /* MBAR_CORE_DBUS_GLUE_H */
