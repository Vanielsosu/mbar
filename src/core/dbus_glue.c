/* dbus_glue.c — libdbus watch/timeout dispatch integrated with Reactor. */

#include "dbus_glue.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    DBusWatch *w;
    int fd;
} GWatch;

typedef struct {
    DBusTimeout *t;
    int timer_id;
} GTimeout;

struct DbusGlue {
    Reactor *reactor;
    DBusConnection *conn;
    GWatch *watches;
    int nwatches;
    int watches_cap;
    GTimeout *timeouts;
    int ntimeouts;
    int timeouts_cap;
    int dispatch_depth;
    bool destroy_pending;
    bool attached;
};

/* ---- watch helpers ------------------------------------------------------ */

static EventMask mask_for_watch(DBusWatch *w) {
    EventMask m = 0;
    int flags = dbus_watch_get_flags(w);
    if (flags & DBUS_WATCH_READABLE) m |= EV_READ;
    if (flags & DBUS_WATCH_WRITABLE) m |= EV_WRITE;
    return m;
}

static void glue_on_watch(void *ud, int fd, EventMask events);

/* Recompute the reactor watch for `fd` from all enabled DBusWatch entries
 * sharing it: union of event masks, or delete the reactor watch when no
 * enabled DBusWatch remains on that fd. */
static void glue_refresh_fd(DbusGlue *g, int fd) {
    if (!g || !g->reactor || fd < 0) return;
    EventMask union_mask = 0;
    int enabled = 0;
    for (int i = 0; i < g->nwatches; i++) {
        if (g->watches[i].fd != fd) continue;
        if (!dbus_watch_get_enabled(g->watches[i].w)) continue;
        union_mask |= mask_for_watch(g->watches[i].w);
        enabled++;
    }
    if (enabled > 0)
        (void)reactor_add_fd(g->reactor, fd, union_mask, glue_on_watch, g);
    else
        reactor_del_fd(g->reactor, fd);
}

static dbus_bool_t glue_watch_add(DBusWatch *w, void *ud) {
    DbusGlue *g = ud;
    if (!g || !w) return FALSE;
    int fd = dbus_watch_get_unix_fd(w);
    if (fd < 0) return FALSE;

    int idx = -1;
    for (int i = 0; i < g->nwatches; i++)
        if (g->watches[i].w == w) { idx = i; break; }
    if (idx < 0) {
        if (g->nwatches >= g->watches_cap) {
            int nc = g->watches_cap ? g->watches_cap * 2 : 8;
            GWatch *nw = realloc(g->watches, (size_t)nc * sizeof(*nw));
            if (!nw) return FALSE;
            g->watches = nw;
            g->watches_cap = nc;
        }
        idx = g->nwatches++;
        g->watches[idx].w = w;
        g->watches[idx].fd = -1;
    }
    int old_fd = g->watches[idx].fd;
    g->watches[idx].fd = fd;
    if (old_fd != fd && old_fd >= 0) glue_refresh_fd(g, old_fd);
    glue_refresh_fd(g, fd);
    return TRUE;
}

static void glue_watch_remove(DBusWatch *w, void *ud) {
    DbusGlue *g = ud;
    if (!g || !w) return;
    for (int i = 0; i < g->nwatches; i++) {
        if (g->watches[i].w != w) continue;
        int fd = g->watches[i].fd;
        memmove(&g->watches[i], &g->watches[i + 1],
                (size_t)(g->nwatches - i - 1) * sizeof(*g->watches));
        g->nwatches--;
        glue_refresh_fd(g, fd);
        return;
    }
}

static void glue_watch_toggle(DBusWatch *w, void *ud) {
    DbusGlue *g = ud;
    if (!g || !w) return;
    for (int i = 0; i < g->nwatches; i++) {
        if (g->watches[i].w == w) {
            glue_refresh_fd(g, g->watches[i].fd);
            return;
        }
    }
}

static void glue_pump(DbusGlue *g) {
    if (!g || !g->conn || !g->attached) return;
    DBusConnection *conn = g->conn;
    g->dispatch_depth++;
    /* Dispatch every queued message. Outgoing replies are written by the
     * D-Bus writable watches (and the non-blocking read_write pumps); do NOT
     * call dbus_connection_flush() here — it blocks until the peer drains the
     * socket, freezing the whole panel on a stuck peer. */
    while (g->attached) {
        DBusDispatchStatus st = dbus_connection_dispatch(conn);
        if (st != DBUS_DISPATCH_DATA_REMAINS) break;
    }
    g->dispatch_depth--;
    if (g->dispatch_depth == 0 && g->destroy_pending)
        free(g);
}

static void glue_on_watch(void *ud, int fd, EventMask events) {
    DbusGlue *g = ud;
    if (!g || !g->conn) return;
    size_t count = 0;
    for (int i = 0; i < g->nwatches; i++)
        if (g->watches[i].fd == fd && dbus_watch_get_enabled(g->watches[i].w))
            count++;
    if (count == 0) return;
    DBusWatch **snap = malloc(count * sizeof(*snap));
    if (!snap) return;
    size_t n = 0;
    for (int i = 0; i < g->nwatches && n < count; i++)
        if (g->watches[i].fd == fd && dbus_watch_get_enabled(g->watches[i].w))
            snap[n++] = g->watches[i].w;

    for (size_t k = 0; k < n; k++) {
        DBusWatch *w = snap[k];
        /* The previous handle() may have removed/toggled watches. */
        bool present = false;
        for (int i = 0; i < g->nwatches; i++)
            if (g->watches[i].w == w) { present = true; break; }
        if (!present || !dbus_watch_get_enabled(w)) continue;
        unsigned int flags = 0;
        if (events & EV_READ) flags |= DBUS_WATCH_READABLE;
        if (events & EV_WRITE) flags |= DBUS_WATCH_WRITABLE;
        if (events & EV_ERR) flags |= DBUS_WATCH_ERROR;
        if (events & EV_HUP) flags |= DBUS_WATCH_HANGUP;
        if (flags) dbus_watch_handle(w, flags);
    }
    free(snap);
    glue_pump(g);
}

/* ---- timeout helpers ---------------------------------------------------- */

static void glue_on_timeout(void *ud, int timer_id);

static void glue_add_timeout_timer(DbusGlue *g, int idx) {
    if (idx < 0 || idx >= g->ntimeouts) return;
    if (g->timeouts[idx].timer_id) {
        reactor_cancel_timer(g->reactor, g->timeouts[idx].timer_id);
        g->timeouts[idx].timer_id = 0;
    }
    if (!dbus_timeout_get_enabled(g->timeouts[idx].t)) return;
    int interval = dbus_timeout_get_interval(g->timeouts[idx].t);
    if (interval < 1) interval = 1;
    g->timeouts[idx].timer_id =
        reactor_add_timer(g->reactor, interval, true, glue_on_timeout, g);
}

static dbus_bool_t glue_timeout_add(DBusTimeout *t, void *ud) {
    DbusGlue *g = ud;
    if (!g || !t) return FALSE;
    int idx = -1;
    for (int i = 0; i < g->ntimeouts; i++)
        if (g->timeouts[i].t == t) { idx = i; break; }
    if (idx < 0) {
        if (g->ntimeouts >= g->timeouts_cap) {
            int nc = g->timeouts_cap ? g->timeouts_cap * 2 : 4;
            GTimeout *nt = realloc(g->timeouts, (size_t)nc * sizeof(*nt));
            if (!nt) return FALSE;
            g->timeouts = nt;
            g->timeouts_cap = nc;
        }
        idx = g->ntimeouts++;
        g->timeouts[idx].t = t;
        g->timeouts[idx].timer_id = 0;
    }
    glue_add_timeout_timer(g, idx);
    return TRUE;
}

static void glue_timeout_remove(DBusTimeout *t, void *ud) {
    DbusGlue *g = ud;
    if (!g || !t) return;
    for (int i = 0; i < g->ntimeouts; i++) {
        if (g->timeouts[i].t != t) continue;
        if (g->timeouts[i].timer_id)
            reactor_cancel_timer(g->reactor, g->timeouts[i].timer_id);
        memmove(&g->timeouts[i], &g->timeouts[i + 1],
                (size_t)(g->ntimeouts - i - 1) * sizeof(*g->timeouts));
        g->ntimeouts--;
        return;
    }
}

static void glue_timeout_toggle(DBusTimeout *t, void *ud) {
    DbusGlue *g = ud;
    if (!g || !t) return;
    for (int i = 0; i < g->ntimeouts; i++)
        if (g->timeouts[i].t == t) {
            glue_add_timeout_timer(g, i);
            return;
        }
}

static void glue_on_timeout(void *ud, int timer_id) {
    DbusGlue *g = ud;
    if (!g || !g->conn || !g->attached) return;
    DBusTimeout *t = NULL;
    for (int i = 0; i < g->ntimeouts; i++) {
        if (g->timeouts[i].timer_id != timer_id) continue;
        t = g->timeouts[i].t;
        break;
    }
    if (!t) return;
    dbus_timeout_handle(t);
    glue_pump(g);
}

/* ---- public API --------------------------------------------------------- */

DbusGlue *dbus_glue_attach(Reactor *r, DBusConnection *conn) {
    if (!r || !conn) return NULL;
    DbusGlue *g = calloc(1, sizeof(*g));
    if (!g) return NULL;
    g->reactor = r;
    g->conn = conn;
    g->attached = true;
    /* The setters synchronously invoke add callbacks for watches/timeouts
     * already present on the connection. */
    if (!dbus_connection_set_watch_functions(conn, glue_watch_add,
                                             glue_watch_remove,
                                             glue_watch_toggle, g, NULL) ||
        !dbus_connection_set_timeout_functions(conn, glue_timeout_add,
                                               glue_timeout_remove,
                                               glue_timeout_toggle, g, NULL)) {
        dbus_glue_detach(g);
        return NULL;
    }
    return g;
}

void dbus_glue_detach(DbusGlue *g) {
    if (!g) return;
    g->attached = false;
    if (g->conn) {
        /* Restore libdbus's default watch/timeout handling first; this may
         * invoke our remove callbacks while the glue is still intact. */
        dbus_connection_set_watch_functions(g->conn, NULL, NULL, NULL, NULL,
                                            NULL);
        dbus_connection_set_timeout_functions(g->conn, NULL, NULL, NULL, NULL,
                                              NULL);
    }
    /* Cancel anything the restore did not remove. */
    for (int i = 0; i < g->ntimeouts; i++)
        if (g->timeouts[i].timer_id)
            reactor_cancel_timer(g->reactor, g->timeouts[i].timer_id);
    for (int i = 0; i < g->nwatches; i++) {
        if (g->watches[i].fd >= 0)
            reactor_del_fd(g->reactor, g->watches[i].fd);
    }
    free(g->watches);
    free(g->timeouts);
    g->watches = NULL;
    g->timeouts = NULL;
    g->nwatches = g->watches_cap = 0;
    g->ntimeouts = g->timeouts_cap = 0;
    g->conn = NULL;
    if (g->dispatch_depth > 0) {
        g->destroy_pending = true;
        return;
    }
    free(g);
}

/* ---- Shared D-Bus message & iterator helpers ---------------------------- */

bool dbus_iter_unwrap_variant(DBusMessageIter *iter, DBusMessageIter *val_out) {
    if (!iter || !val_out) return false;
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_VARIANT) return false;
    dbus_message_iter_recurse(iter, val_out);
    return true;
}

bool dbus_iter_enter_array(DBusMessageIter *iter, DBusMessageIter *arr_out) {
    if (!iter || !arr_out) return false;
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_ARRAY) return false;
    dbus_message_iter_recurse(iter, arr_out);
    return true;
}

bool dbus_iter_next_dict_entry(DBusMessageIter *arr_iter, const char **key_out,
                               DBusMessageIter *var_out) {
    if (!arr_iter || !key_out || !var_out) return false;
    while (dbus_message_iter_get_arg_type(arr_iter) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter de;
        dbus_message_iter_recurse(arr_iter, &de);
        dbus_message_iter_next(arr_iter);
        const char *key = NULL;
        if (dbus_message_iter_get_arg_type(&de) != DBUS_TYPE_STRING) continue;
        dbus_message_iter_get_basic(&de, &key);
        if (!key) continue;
        if (!dbus_message_iter_next(&de) ||
            dbus_message_iter_get_arg_type(&de) != DBUS_TYPE_VARIANT)
            continue;
        *key_out = key;
        *var_out = de;
        return true;
    }
    return false;
}

bool dbus_iter_get_variant_str(DBusMessageIter *iter, const char **out) {
    DBusMessageIter var;
    if (!out || !dbus_iter_unwrap_variant(iter, &var)) return false;
    if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_STRING) return false;
    const char *s = NULL;
    dbus_message_iter_get_basic(&var, &s);
    if (!s) return false;
    *out = s;
    return true;
}

bool dbus_iter_get_variant_objpath(DBusMessageIter *iter, const char **out) {
    DBusMessageIter var;
    if (!out || !dbus_iter_unwrap_variant(iter, &var)) return false;
    int t = dbus_message_iter_get_arg_type(&var);
    if (t != DBUS_TYPE_OBJECT_PATH && t != DBUS_TYPE_STRING) return false;
    const char *s = NULL;
    dbus_message_iter_get_basic(&var, &s);
    if (!s) return false;
    *out = s;
    return true;
}

bool dbus_iter_get_variant_u32(DBusMessageIter *iter, uint32_t *out) {
    DBusMessageIter var;
    if (!out || !dbus_iter_unwrap_variant(iter, &var)) return false;
    if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_UINT32) return false;
    dbus_uint32_t v = 0;
    dbus_message_iter_get_basic(&var, &v);
    *out = (uint32_t)v;
    return true;
}

bool dbus_iter_get_variant_i32(DBusMessageIter *iter, int32_t *out) {
    DBusMessageIter var;
    if (!out || !dbus_iter_unwrap_variant(iter, &var)) return false;
    if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_INT32) return false;
    dbus_int32_t v = 0;
    dbus_message_iter_get_basic(&var, &v);
    *out = (int32_t)v;
    return true;
}

bool dbus_iter_get_variant_bool(DBusMessageIter *iter, bool *out) {
    DBusMessageIter var;
    if (!out || !dbus_iter_unwrap_variant(iter, &var)) return false;
    if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_BOOLEAN) return false;
    dbus_bool_t v = 0;
    dbus_message_iter_get_basic(&var, &v);
    *out = (v != 0);
    return true;
}

bool dbus_iter_get_variant_byte(DBusMessageIter *iter, uint8_t *out) {
    DBusMessageIter var;
    if (!out || !dbus_iter_unwrap_variant(iter, &var)) return false;
    if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_BYTE) return false;
    unsigned char v = 0;
    dbus_message_iter_get_basic(&var, &v);
    *out = (uint8_t)v;
    return true;
}

bool dbus_iter_append_variant_basic(DBusMessageIter *iter, const char *sig,
                                    int type, const void *val) {
    if (!iter || !sig || !val) return false;
    DBusMessageIter var;
    if (!dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, sig, &var))
        return false;
    if (!dbus_message_iter_append_basic(&var, type, val)) {
        dbus_message_iter_abandon_container(iter, &var);
        return false;
    }
    return dbus_message_iter_close_container(iter, &var) != 0;
}

bool dbus_send_and_unref(DBusConnection *conn, DBusMessage *msg) {
    if (!msg) return false;
    bool ok = conn && dbus_connection_send(conn, msg, NULL) != 0;
    dbus_message_unref(msg);
    return ok;
}

bool dbus_send_empty_reply(DBusConnection *conn, DBusMessage *req) {
    if (!conn || !req) return false;
    return dbus_send_and_unref(conn, dbus_message_new_method_return(req));
}

bool dbus_send_reply_error(DBusConnection *conn, DBusMessage *req,
                           const char *err_name, const char *err_msg) {
    if (!conn || !req || !err_name) return false;
    return dbus_send_and_unref(conn,
                               dbus_message_new_error(req, err_name, err_msg));
}

DBusMessage *dbus_call_sync_unref(DBusConnection *conn, DBusMessage *msg,
                                  int timeout_ms) {
    if (!msg) return NULL;
    if (!conn) {
        dbus_message_unref(msg);
        return NULL;
    }
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply =
        dbus_connection_send_with_reply_and_block(conn, msg, timeout_ms, &err);
    dbus_message_unref(msg);
    dbus_error_free(&err);
    return reply;
}

/* ---- Async pending call helpers ----------------------------------------- */

typedef struct {
    DbusPendingCb cb;
    void *ud;
} AsyncCall;

static void async_call_free(void *ud) {
    free(ud);
}

static void async_call_notify(DBusPendingCall *pc, void *ud) {
    AsyncCall *ac = ud;
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    DBusMessage *ok_reply = NULL;
    DBusError err;
    dbus_error_init(&err);
    const char *err_name = NULL;
    const char *err_msg = NULL;

    if (!reply) {
        err_name = DBUS_ERROR_NO_REPLY;
        err_msg = "no reply";
    } else if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR) {
        dbus_set_error_from_message(&err, reply);
        err_name = err.name ? err.name : DBUS_ERROR_FAILED;
        err_msg = err.message ? err.message : "";
    } else {
        ok_reply = reply;
    }

    DbusPendingCb cb = ac->cb;
    void *cb_ud = ac->ud;
    if (cb) cb(pc, ok_reply, err_name, err_msg, cb_ud);

    dbus_error_free(&err);
    if (reply) dbus_message_unref(reply);
}

void dbus_pending_cancel(DBusPendingCall **slot) {
    if (!slot || !*slot) return;
    DBusPendingCall *pc = *slot;
    *slot = NULL;
    if (!dbus_pending_call_get_completed(pc))
        dbus_pending_call_cancel(pc);
    dbus_pending_call_unref(pc);
}

bool dbus_call_method_async(DBusConnection *conn, DBusMessage *msg,
                            int timeout_ms, DbusPendingCb cb, void *ud,
                            DBusPendingCall **out_pending) {
    if (out_pending) dbus_pending_cancel(out_pending);
    if (!conn || !msg || !cb) return false;
    if (!dbus_connection_get_is_connected(conn)) return false;

    AsyncCall *ac = calloc(1, sizeof(*ac));
    if (!ac) return false;
    ac->cb = cb;
    ac->ud = ud;

    DBusPendingCall *pc = NULL;
    if (!dbus_connection_send_with_reply(conn, msg, &pc, timeout_ms) || !pc) {
        free(ac);
        return false;
    }

    if (dbus_pending_call_get_completed(pc)) {
        dbus_pending_call_unref(pc);
        free(ac);
        return false;
    }

    if (!dbus_pending_call_set_notify(pc, async_call_notify, ac,
                                      async_call_free)) {
        dbus_pending_call_cancel(pc);
        dbus_pending_call_unref(pc);
        free(ac);
        return false;
    }

    if (out_pending)
        *out_pending = pc;
    else
        dbus_pending_call_unref(pc);
    return true;
}

bool dbus_get_all_props_async(DBusConnection *conn, const char *dest,
                              const char *path, const char *iface,
                              int timeout_ms, DbusPendingCb cb, void *ud,
                              DBusPendingCall **out_pending) {
    if (out_pending) dbus_pending_cancel(out_pending);
    if (!conn || !dest || !path || !iface || !cb) return false;
    DBusMessage *msg = dbus_message_new_method_call(
        dest, path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!msg) return false;
    if (!dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface,
                                  DBUS_TYPE_INVALID)) {
        dbus_message_unref(msg);
        return false;
    }
    bool ok = dbus_call_method_async(conn, msg, timeout_ms, cb, ud,
                                     out_pending);
    dbus_message_unref(msg);
    return ok;
}
