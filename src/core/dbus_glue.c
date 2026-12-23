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
