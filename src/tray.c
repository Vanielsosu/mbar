/* tray.c — org.kde.StatusNotifierWatcher implementation. */

#include "log.h"
#include "tray.h"
#include "tray_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dbus/dbus.h>

#include "dbusmenu.h"
#include "icon.h"
#include "render.h"


/* Dynamic item array: grows on add_item(); count/cap live in TrayState. */
void tray_set_icon_size(int size) { T.icon_want = size; }

TrayState T;

static long long now_ms(void) {
    return render_now_ms();
}

/* Debug logging: only when MBAR_DEBUG is set in the environment. */
static void tray_dbg(const char *fmt, ...) {
    if (!getenv("MBAR_DEBUG")) return;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    log_warn("[tray] %s", msg);
}

static void scan_bus_items(void);
static void observer_init(void);

static void tray_changed(void) {
    if (T.cb) T.cb(T.cb_ud);
}

/* One entry per service name: a service may register several object paths,
 * but the tray shows a single icon per service. */
static int find_item_by_service(const char *service) {
    for (int i = 0; i < T.count; i++)
        if (!strcmp(T.items[i].service, service)) return i;
    return -1;
}

/* Resolved-only views: unresolved items are never drawn or clicked, so the
 * public API indexes a compact resolved list. */
static int resolved_count(void) {
    int n = 0;
    for (int i = 0; i < T.count; i++)
        if (T.items[i].resolved) n++;
    return n;
}

static int resolved_index(int n) {
    if (n < 0) return -1;
    int seen = 0;
    for (int i = 0; i < T.count; i++) {
        if (!T.items[i].resolved) continue;
        if (seen == n) return i;
        seen++;
    }
    return -1;
}

static void emit_item_signal(const char *member, const char *service) {
    if (!T.conn) return;
    DBusMessage *sig = dbus_message_new_signal("/StatusNotifierWatcher",
            "org.kde.StatusNotifierWatcher", member);
    if (!sig) return;
    dbus_message_append_args(sig, DBUS_TYPE_STRING, &service, DBUS_TYPE_INVALID);
    dbus_connection_send(T.conn, sig, NULL);
    dbus_message_unref(sig);
}

/* Subscribe to per-item signals of one tray service so that
 * NewIcon/NewTitle/NewStatus/NewToolTip from that item reach us. D-Bus match
 * rules match the sender's unique connection name, never its well-known
 * service name, so callers pass the resolved owner when known. */
static void add_item_match_rule(const char *sender, const char *path) {
    if (!T.conn || !sender || !sender[0]) return;
    DBusError derr;
    dbus_error_init(&derr);
    char rule[384];
    snprintf(rule, sizeof(rule),
             "type='signal',sender='%s',"
             "interface='org.kde.StatusNotifierItem',path='%s'",
             sender, path && path[0] ? path : "/StatusNotifierItem");
    dbus_bus_add_match(T.conn, rule, &derr);
    dbus_error_free(&derr);
}

/* Resolve the unique bus owner (:1.x) of a well-known SNI service name.
 * Safe outside the D-Bus filter only; bounded so a dead peer cannot stall. */
static bool service_owner_name(const char *name, char *out, size_t outlen) {
    if (!T.conn || !name || !name[0] || name[0] == ':') {
        if (outlen && name) snprintf(out, outlen, "%s", name ? name : "");
        return out && out[0];
    }
    DBusMessage *msg = dbus_message_new_method_call(
            "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "GetNameOwner");
    if (!msg) return false;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_LIVENESS_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    bool ok = false;
    if (reply) {
        DBusMessageIter it;
        if (dbus_message_iter_init(reply, &it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            const char *owner = NULL;
            dbus_message_iter_get_basic(&it, &owner);
            if (owner && owner[0] && strlen(owner) < outlen) {
                snprintf(out, outlen, "%s", owner);
                ok = true;
            }
        }
        dbus_message_unref(reply);
    }
    dbus_error_free(&err);
    return ok;
}

static void item_set_owner(TrayItem *it, const char *owner, bool add_rule) {
    if (!it) return;
    if (!owner) owner = "";
    if (!strcmp(it->owner, owner)) return;
    snprintf(it->owner, sizeof(it->owner), "%s", owner);
    if (add_rule && T.observer && owner[0])
        add_item_match_rule(owner, it->path);
}

static void add_item(const char *service, const char *path,
                     const char *owner_hint) {
    if (!path || !path[0]) path = "/StatusNotifierItem";
    if (!service || !service[0] ||
        strlen(service) >= sizeof(T.items[0].service) ||
        !dbus_validate_bus_name(service, NULL)) {
        tray_dbg("rejecting invalid SNI service name");
        return;
    }
    if (strlen(path) >= sizeof(T.items[0].path) ||
        !dbus_validate_path(path, NULL)) {
        tray_dbg("rejecting invalid SNI object path");
        return;
    }
    if (find_item_by_service(service) >= 0) return;
    if (T.count >= T.cap) {
        int nc = T.cap ? T.cap * 2 : 16;
        TrayItem *ni = realloc(T.items, (size_t)nc * sizeof(*ni));
        if (!ni) return;
        T.items = ni;
        T.cap = nc;
    }
    TrayItem *it = &T.items[T.count++];
    memset(it, 0, sizeof(*it));
    it->id = ++T.next_id;
    if (it->id == 0) it->id = ++T.next_id;
    snprintf(it->service, sizeof(it->service), "%s", service);
    snprintf(it->path, sizeof(it->path), "%s", path);
    it->path_form = (strcmp(path, "/StatusNotifierItem") != 0);
    /* Signals carry the unique connection name, while items may register a
     * well-known org.kde.StatusNotifierItem-* name; remember the owner so
     * NewIcon/NewTitle/NewStatus/NewToolTip can be matched. */
    if (owner_hint && owner_hint[0] == ':')
        item_set_owner(it, owner_hint, false);
    else if (service[0] == ':')
        item_set_owner(it, service, false);
    else if (!T.in_filter) {
        char owner[256];
        if (service_owner_name(service, owner, sizeof(owner)))
            item_set_owner(it, owner, false);
    }
    it->resolved = false;
    it->resolve_attempts = 0;
    /* Metadata is fetched lazily from tray_dispatch(): add_item() may run
     * inside the D-Bus filter (i.e. while dispatching a message), where a
     * blocking send_with_reply_and_block() would deadlock/time out. */
    it->meta_pending = true;
    it->meta_retry_at = 0;
    if (T.observer) {
        /* We are not the watcher: never emit watcher signals, just watch
         * the item's own signals instead. */
        if (it->owner[0])
            add_item_match_rule(it->owner, path);
        else
            add_item_match_rule(service, path);
    } else {
        emit_item_signal("StatusNotifierItemRegistered", service);
    }
    tray_dbg("item added %s%s", service, path);
    tray_changed();
    /* Resolve now when safe (tray_init/scan paths); resolve_item() defers
     * itself when called from inside the D-Bus filter. */
    resolve_item(it);
}

static void remove_item_at(int idx) {
    if (idx < 0 || idx >= T.count) return;
    tray_dbg("item removed %s%s", T.items[idx].service, T.items[idx].path);
    item_free(&T.items[idx]);
    if (idx < T.count - 1)
        memmove(&T.items[idx], &T.items[idx + 1],
                sizeof(T.items[0]) * (size_t)(T.count - idx - 1));
    T.count--;
    tray_changed();
}

static void reply_empty(DBusMessage *msg) {
    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (reply) {
        dbus_connection_send(T.conn, reply, NULL);
        dbus_message_unref(reply);
    }
}

static void add_sni_entry(const char *entry) {
    if (!entry || !entry[0] || entry[0] == '/') return;
    const char *slash = strchr(entry, '/');
    if (slash) {
        char svc[256];
        size_t slen = (size_t)(slash - entry);
        if (slen == 0 || slen >= sizeof(svc)) return;
        memcpy(svc, entry, slen);
        svc[slen] = '\0';
        add_item(svc, slash, NULL);
    } else {
        add_item(entry, "/StatusNotifierItem", NULL);
    }
}

static DBusHandlerResult tray_filter_inner(DBusConnection *conn, DBusMessage *msg,
                                           void *ud) {
    (void)conn;
    (void)ud;

    /* Signals from items: NewIcon / NewTitle / NewStatus / NewToolTip /
     * StatusNotifierItem unregister */
    if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_SIGNAL) {
        const char *member = dbus_message_get_member(msg);
        const char *sender = dbus_message_get_sender(msg);
        if (member && !strcmp(member, "NameOwnerChanged")) {
            const char *name = NULL, *old_owner = NULL, *new_owner = NULL;
            if (dbus_message_get_args(msg, NULL,
                    DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &old_owner,
                    DBUS_TYPE_STRING, &new_owner, DBUS_TYPE_INVALID) && name) {
                if (!strcmp(name, "org.kde.StatusNotifierWatcher")) {
                    if (!new_owner || !new_owner[0]) {
                        /* Watcher vanished: claim the name on the next dispatch
                         * iteration (blocking calls are not allowed here). */
                        if (T.observer) T.want_host = true;
                    } else if (!T.observer) {
                        /* Somebody else owns the watcher now: stop acting as host. */
                        T.want_observer = true;
                    }
                } else {
                    /* A well-known SNI service changed owner: drop the cached
                     * unique name and resolve it on the next dispatch pass. */
                    for (int i = 0; i < T.count; i++) {
                        if (!strcmp(T.items[i].service, name)) {
                            T.items[i].owner[0] = '\0';
                            T.items[i].owner_retry_at = 0;
                        }
                    }
                }
            }
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (member && sender && (!strcmp(member, "NewIcon") ||
                                 !strcmp(member, "NewTitle") ||
                                 !strcmp(member, "NewStatus") ||
                                 !strcmp(member, "NewToolTip"))) {
            for (int i = 0; i < T.count; i++) {
                if (!strcmp(T.items[i].service, sender) ||
                    (T.items[i].owner[0] && !strcmp(T.items[i].owner, sender))) {
                    if (!strcmp(member, "NewIcon")) {
                        T.items[i].icon_name[0] = '\0';
                        item_invalidate_icon(&T.items[i]);
                        item_free_pixbuf(&T.items[i]);
                    }
                    T.items[i].meta_pending = true;
                    T.items[i].meta_retry_at = 0;
                    tray_changed();
                }
            }
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        /* Observer mode: the real watcher announces item registration.
         * dbus_message_get_sender() returns the *unique* name (:1.x), so the
         * watcher is recognised by interface + path (the match rule already
         * limits delivery to the well-known watcher). */
        const char *iface = dbus_message_get_interface(msg);
        const char *objpath = dbus_message_get_path(msg);
        if (T.observer && member && iface && objpath &&
            !strcmp(iface, "org.kde.StatusNotifierWatcher") &&
            !strcmp(objpath, "/StatusNotifierWatcher")) {
            if (!strcmp(member, "StatusNotifierItemRegistered")) {
                const char *arg = NULL;
                dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &arg,
                                      DBUS_TYPE_INVALID);
                if (arg && arg[0] && arg[0] != '/') {
                    add_sni_entry(arg);
                    tray_changed();
                }
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            if (!strcmp(member, "StatusNotifierItemUnregistered")) {
                const char *arg = NULL;
                dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &arg,
                                      DBUS_TYPE_INVALID);
                if (arg && arg[0]) {
                    char svc[256];
                    const char *slash = strchr(arg, '/');
                    if (slash && (size_t)(slash - arg) < sizeof(svc)) {
                        size_t slen = (size_t)(slash - arg);
                        memcpy(svc, arg, slen);
                        svc[slen] = '\0';
                        arg = svc;
                    }
                    for (int i = 0; i < T.count; i++) {
                        if (!strcmp(T.items[i].service, arg)) {
                            remove_item_at(i);
                            break;
                        }
                    }
                }
                return DBUS_HANDLER_RESULT_HANDLED;
            }
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.kde.StatusNotifierWatcher",
                                    "RegisterStatusNotifierItem")) {
        const char *arg = NULL;
        dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &arg,
                              DBUS_TYPE_INVALID);
        const char *sender = dbus_message_get_sender(msg);
        char service[256];
        const char *path = "/StatusNotifierItem";
        if (arg && arg[0] == '/') {
            snprintf(service, sizeof(service), "%s", sender ? sender : "");
            path = arg;
        } else if (arg && arg[0]) {
            const char *slash = strchr(arg, '/');
            if (slash && (size_t)(slash - arg) < sizeof(service)) {
                size_t slen = (size_t)(slash - arg);
                memcpy(service, arg, slen);
                service[slen] = '\0';
                path = slash;
            } else {
                snprintf(service, sizeof(service), "%s", arg);
            }
        } else {
            snprintf(service, sizeof(service), "%s", sender ? sender : "");
        }
        add_item(service, path, sender);
        reply_empty(msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.kde.StatusNotifierWatcher",
                                    "RegisterStatusNotifierHost")) {
        reply_empty(msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.DBus.Properties",
                                    "Get")) {
        const char *iface = NULL, *prop = NULL;
        dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface,
                              DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID);
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (!reply) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        DBusMessageIter it, var, arr;
        dbus_message_iter_init_append(reply, &it);
        if (prop && !strcmp(prop, "RegisteredStatusNotifierItems")) {
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "as", &var);
            dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "s", &arr);
            for (int i = 0; i < T.count; i++) {
                const char *s = T.items[i].service;
                dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &s);
            }
            dbus_message_iter_close_container(&var, &arr);
            dbus_message_iter_close_container(&it, &var);
        } else if (prop && !strcmp(prop, "IsStatusNotifierHostRegistered")) {
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &var);
            dbus_bool_t v = 1;
            dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &v);
            dbus_message_iter_close_container(&it, &var);
        } else if (prop && !strcmp(prop, "ProtocolVersion")) {
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "i", &var);
            dbus_int32_t v = 0;
            dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &v);
            dbus_message_iter_close_container(&it, &var);
        } else {
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &var);
            const char *empty = "";
            dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &empty);
            dbus_message_iter_close_container(&it, &var);
        }
        dbus_connection_send(T.conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

/* Wrapper that tracks whether we are inside a D-Bus filter callback, so
 * resolve_item() can defer blocking metadata fetches instead of deadlocking. */
static DBusHandlerResult tray_filter(DBusConnection *conn, DBusMessage *msg,
                                     void *ud) {
    T.in_filter = true;
    DBusHandlerResult r = tray_filter_inner(conn, msg, ud);
    T.in_filter = false;
    return r;
}

/* List the service names the session bus currently exposes that look like
 * StatusNotifierItem registrations. Returns a malloc'd array of names
 * (*out, caller frees each and the array) and sets *out_n. */
static char **list_sni_services(int *out_n) {
    *out_n = 0;
    if (!T.conn) return NULL;
    DBusMessage *msg = dbus_message_new_method_call(
            "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "ListNames");
    if (!msg) return NULL;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_ENUM_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) { dbus_error_free(&err); return NULL; }

    char **names = NULL;
    int n = 0, cap = 0;
    DBusMessageIter it, arr;
    if (dbus_message_iter_init(reply, &it)) {
        /* ListNames returns "as"; some proxies wrap it in a variant. */
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
            DBusMessageIter var;
            dbus_message_iter_recurse(&it, &var);
            it = var;
        }
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&it, &arr);
            while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING) {
                const char *name = NULL;
                dbus_message_iter_get_basic(&arr, &name);
                dbus_message_iter_next(&arr);
                if (!name) continue;
                if (strncmp(name, "org.kde.StatusNotifierItem-",
                            sizeof("org.kde.StatusNotifierItem-") - 1) != 0)
                    continue;
                if (n == cap) {
                    cap = cap ? cap * 2 : 8;
                    char **tmp = realloc(names, (size_t)cap * sizeof(char *));
                    if (!tmp) break;
                    names = tmp;
                }
                names[n] = strdup(name);
                if (!names[n]) break;
                n++;
            }
        }
    }
    dbus_message_unref(reply);
    *out_n = n;
    return names;
}

/* Find the first org.kde.StatusNotifierItem-* service name that we do not
 * already track. Returns a malloc'd name or NULL. Used to map a registered
 * object path back to the bus name that owns it. */
static char *find_untracked_sni_service(void) {
    int n = 0;
    char **names = list_sni_services(&n);
    char *found = NULL;
    for (int i = 0; i < n; i++) {
        if (find_item_by_service(names[i]) < 0) {
            found = strdup(names[i]);
            break;
        }
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    return found;
}

/* Fetch metadata for items whose first fetch timed out. Bounded: retries are
 * spaced TRAY_META_RETRY_MS apart, so a dead service is never polled in a
 * tight loop. After TRAY_MAX_RESOLVE_ATTEMPTS failed rounds the item is
 * dropped so no phantom "?" box lingers. */
static void retry_pending_meta(void) {
    long long now = now_ms();
    for (int i = 0; i < T.count; ) {
        TrayItem *it = &T.items[i];
        if (now < it->meta_retry_at) { i++; continue; }
        if (it->resolved) {
            /* Resolved but metadata invalidated (e.g. NewIcon): re-fetch.
             * On failure back off so a dead service is not polled in a
             * tight loop on every dispatch. */
            if (it->meta_pending) {
                if (fetch_item_meta(it, tray_icon_want())) {
                    it->meta_pending = false;
                    it->meta_retry_at = 0;
                    tray_changed();
                } else {
                    it->meta_retry_at = now + TRAY_META_RETRY_MS;
                }
            }
            i++;
            continue;
        }
        if (it->resolve_attempts >= TRAY_MAX_RESOLVE_ATTEMPTS) {
            remove_item_at(i);
            continue; /* index shifted; do not advance */
        }
        if (resolve_item(it)) tray_changed();
        i++;
    }
}

/* True when the bus daemon reports that `name` currently has no owner.
 * Uses a raw GetNameOwner call with a short timeout (dbus_bus_name_has_owner
 * would block indefinitely). Per the D-Bus spec an ownerless name yields the
 * NameHasNoOwner error (or, defensively, an empty owner string): that is
 * proof the owning application exited, so the item is dropped. A timeout or
 * any other error is NOT proof of death, so the caller keeps the item. */
static bool bus_name_has_no_owner(const char *name) {
    if (!T.conn || !name || !name[0]) return false;
    DBusMessage *msg = dbus_message_new_method_call(
            "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "GetNameOwner");
    if (!msg) return false;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_LIVENESS_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) {
        bool gone = dbus_error_is_set(&err) &&
                    err.name && !strcmp(err.name, DBUS_ERROR_NAME_HAS_NO_OWNER);
        dbus_error_free(&err);
        return gone; /* timeout / other error: unknown, keep the item */
    }
    bool has_no_owner = false;
    DBusMessageIter it;
    if (dbus_message_iter_init(reply, &it) &&
        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
        const char *owner = NULL;
        dbus_message_iter_get_basic(&it, &owner);
        has_no_owner = !owner || !owner[0];
    }
    dbus_message_unref(reply);
    return has_no_owner;
}

/* Drop items whose owning bus name is gone (the application exited). Without
 * this, stale icons linger in the bar forever and clicking them does nothing.
 * Covers both registration styles: items tracked by their unique connection
 * name (:1.x) and by the well-known org.kde.StatusNotifierItem-* name.
 * Runs from tray_dispatch() at TRAY_LIVENESS_INTERVAL_MS cadence; each probe
 * is bounded by TRAY_LIVENESS_TIMEOUT_MS, so a dead peer can never stall the
 * UI loop. Items that merely time out are kept: the existing resolve retry
 * backoff (TRAY_MAX_RESOLVE_ATTEMPTS) still drops unreachable services. */
static void sweep_dead_items(void) {
    for (int i = 0; i < T.count; ) {
        char svc[sizeof(T.items[i].service)];
        snprintf(svc, sizeof(svc), "%s", T.items[i].service);
        if (bus_name_has_no_owner(svc)) {
            tray_dbg("item service gone, removing %s", svc);
            remove_item_at(i);
            continue; /* index shifted; do not advance */
        }
        i++;
    }
}

/* Watch org.kde.StatusNotifierWatcher ownership changes so the panel can take
 * the watcher name over when the previous owner (a shell) exits, and can fall
 * back to observer mode if somebody else claims it. */
static void add_owner_match(void) {
    DBusError derr;
    dbus_error_init(&derr);
    dbus_bus_add_match(T.conn,
        "type='signal',sender='org.freedesktop.DBus',"
        "interface='org.freedesktop.DBus',"
        "path='/org/freedesktop/DBus',member='NameOwnerChanged',"
        "arg0='org.kde.StatusNotifierWatcher'", &derr);
    dbus_error_free(&derr);
}

static void observer_init(void) {
    T.observer = true;
    add_owner_match();

    const char *iface = "org.kde.StatusNotifierWatcher";
    const char *prop = "RegisteredStatusNotifierItems";
    DBusMessage *msg = dbus_message_new_method_call(
            "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
            "org.freedesktop.DBus.Properties", "Get");
    if (!msg) {
        tray_dbg("observer: watcher did not answer; scanning bus\n");
        return;
    }
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface,
                             DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(T.conn, msg,
            TRAY_ENUM_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) {
        dbus_error_free(&err);
        tray_dbg("observer: watcher did not answer; scanning bus\n");
        return;
    }

    DBusMessageIter it, var, arr;
    if (dbus_message_iter_init(reply, &it) &&
        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &var);
        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&var, &arr);
            while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING) {
                const char *entry = NULL;
                dbus_message_iter_get_basic(&arr, &entry);
                dbus_message_iter_next(&arr);
                if (!entry) continue;
                if (entry[0] == '/') {
                    /* Path-form registration: the SNI object lives on the
                     * caller's unique bus name at a custom path. Map it back
                     * to a StatusNotifierItem-* service name via ListNames. */
                    char *svc = find_untracked_sni_service();
                    if (svc) {
                        add_item(svc, entry, NULL);
                        free(svc);
                    } else {
                        tray_dbg("observer: no service for path item %s\n",
                                 entry);
                    }
                    continue;
                }
                add_sni_entry(entry);
            }
        }
    }
    dbus_message_unref(reply);
}

/* Scan the session bus for org.kde.StatusNotifierItem-* service names and
 * add any we do not track yet. This catches items that were already running
 * before the panel started (host and observer mode alike) and late starters
 * whose watcher signal never reaches us. Deduplicates by service name. Also
 * retries resolution for already-tracked-but-unresolved items (backoff
 * honored). */
static void scan_bus_items(void) {
    if (!T.conn) return;
    int n = 0;
    char **names = list_sni_services(&n);
    for (int i = 0; i < n; i++) {
        if (find_item_by_service(names[i]) >= 0) continue;
        add_item(names[i], "/StatusNotifierItem", NULL);
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);

    /* Retry unresolved items on every scan, honoring the retry backoff. */
    retry_pending_meta();
}

/* Try to become the StatusNotifierWatcher host. Safe to call from
 * tray_dispatch(); returns true when we own the name. */
static bool become_host(void) {
    if (!T.conn) return false;
    DBusError derr;
    dbus_error_init(&derr);
    int rc = dbus_bus_request_name(T.conn, "org.kde.StatusNotifierWatcher",
                                   0, &derr);
    if (dbus_error_is_set(&derr) || rc != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        dbus_error_free(&derr);
        return false;
    }
    dbus_error_free(&derr);
    static DBusObjectPathVTable vtable = { NULL, tray_filter, NULL, NULL, NULL, NULL };
    dbus_connection_register_object_path(T.conn, "/StatusNotifierWatcher",
                                         &vtable, NULL);
    dbus_bus_add_match(T.conn,
        "type='signal',interface='org.kde.StatusNotifierItem'", NULL);
    dbus_bus_add_match(T.conn,
        "type='signal',interface='org.kde.StatusNotifierWatcher'", NULL);
    add_owner_match();
    T.observer = false;
    T.want_host = false;
    tray_dbg("host: claimed StatusNotifierWatcher");
    scan_bus_items();
    return true;
}

int tray_init(char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    DBusError derr;
    dbus_error_init(&derr);
    T.conn = dbus_bus_get_private(DBUS_BUS_SESSION, &derr);
    if (!T.conn) {
        if (err && errlen) snprintf(err, errlen, "no session bus");
        dbus_error_free(&derr);
        return -1;
    }
    dbus_connection_set_exit_on_disconnect(T.conn, false);

    if (!become_host()) {
        /* Observer mode: another process owns the watcher name. Do not emit
         * watcher signals; just observe the existing watcher. */
        observer_init();
    }

    /* Connection-wide filter: signals are dispatched by path, and in
     * observer mode we own no object path at all. The filter receives every
     * incoming message and ignores what it does not care about. */
    dbus_connection_add_filter(T.conn, tray_filter, NULL, NULL);

    /* Items that were already running before we started never send a
     * RegisterStatusNotifierItem call, so enumerate the bus once now. */
    scan_bus_items();
    T.next_scan_at = now_ms() + TRAY_SCAN_INTERVAL_MS;
    T.next_liveness_at = now_ms() + TRAY_LIVENESS_INTERVAL_MS;

    T.active = true;
    int fd = -1;
    dbus_connection_get_unix_fd(T.conn, &fd);
    return fd;
}

void tray_shutdown(void) {
    /* icon surfaces are owned by the icon theme cache; nothing to destroy */
    for (int i = 0; i < T.count; i++)
        item_free(&T.items[i]);
    free(T.items);
    T.items = NULL;
    T.cap = 0;
    T.count = 0;
    if (T.conn) {
        dbus_connection_remove_filter(T.conn, tray_filter, NULL);
        if (!T.observer) {
            dbus_connection_unregister_object_path(T.conn, "/StatusNotifierWatcher");
            dbus_bus_release_name(T.conn, "org.kde.StatusNotifierWatcher", NULL);
        }
        dbus_connection_close(T.conn);
        dbus_connection_unref(T.conn);
        T.conn = NULL;
    }
    T.active = false;
    T.observer = false;
}

bool tray_active(void) { return T.active; }

int tray_fd(void) {
    int fd = -1;
    if (T.conn) dbus_connection_get_unix_fd(T.conn, &fd);
    return fd;
}

struct DBusConnection *tray_connection(void) {
    return T.conn;
}

void tray_dispatch(void) {
    if (!T.conn) return;
    dbus_connection_read_write_dispatch(T.conn, 0);

    if (T.want_observer && !T.observer) {
        T.want_observer = false;
        tray_dbg("host: lost watcher name; switching to observer mode");
        observer_init();
    }
    if (T.want_host && T.observer) {
        if (!become_host()) T.want_host = false;
    }

    long long now = now_ms();
    if (now >= T.next_scan_at) {
        T.next_scan_at = now + TRAY_SCAN_INTERVAL_MS;
        scan_bus_items();
    }
    /* Drop items whose owning application exited (stale tray icons). */
    if (now >= T.next_liveness_at) {
        T.next_liveness_at = now + TRAY_LIVENESS_INTERVAL_MS;
        sweep_dead_items();
    }
    /* Items registered from inside the D-Bus filter cannot do blocking
     * GetNameOwner calls there; resolve their unique owner here so item
     * signals (NewIcon/NewTitle/NewStatus/NewToolTip) match again. */
    for (int i = 0; i < T.count; i++) {
        TrayItem *it = &T.items[i];
        if (it->owner[0] || it->service[0] == ':' || now < it->owner_retry_at)
            continue;
        char owner[256];
        if (service_owner_name(it->service, owner, sizeof(owner)))
            item_set_owner(it, owner, true);
        else
            it->owner_retry_at = now + 2000;
    }
    retry_pending_meta();
}

void tray_set_callback(void (*cb)(void *ud), void *ud) {
    T.cb = cb;
    T.cb_ud = ud;
}

/* Resolved-item indexing: the public API only ever sees items whose object
 * path and metadata are confirmed, so unresolved "?" phantoms never draw. */
int tray_item_count(void) { return resolved_count(); }

uint64_t tray_item_id(int idx) {
    int i = resolved_index(idx);
    return i < 0 ? 0 : T.items[i].id;
}

int tray_item_index_by_id(uint64_t id) {
    if (id == 0) return -1;
    int seen = 0;
    for (int i = 0; i < T.count; i++) {
        if (!T.items[i].resolved) continue;
        if (T.items[i].id == id) return seen;
        seen++;
    }
    return -1;
}

const char *tray_item_title(int idx) {
    int i = resolved_index(idx);
    if (i < 0) return "";
    const char *t = T.items[i].title;
    return t[0] ? t : T.items[i].icon_name;
}

cairo_surface_t *tray_item_icon(int idx, int size) {
    int i = resolved_index(idx);
    if (i < 0) return NULL;
    return tray_item_icon_at(&T.items[i], size);
}

static void item_call(int idx, const char *method) {
    if (idx < 0 || idx >= T.count || !T.conn) return;
    TrayItem *it = &T.items[idx];
    /* If the item is not resolved yet, try once (bounded) to find its path
     * before activating, so a click on a freshly-registered item works. */
    if (!it->resolved) resolve_item(it);
    tray_dbg("activate %s%s (%s)", it->service, it->path, method);
    DBusMessage *msg = dbus_message_new_method_call(it->service, it->path,
            "org.kde.StatusNotifierItem", method);
    if (!msg) return;
    dbus_int32_t x = 0, y = 0;
    dbus_message_append_args(msg, DBUS_TYPE_INT32, &x, DBUS_TYPE_INT32, &y,
                             DBUS_TYPE_INVALID);
    dbus_connection_send(T.conn, msg, NULL);
    dbus_message_unref(msg);
}

void tray_item_activate(int idx) {
    int i = resolved_index(idx);
    if (i < 0) return;
    item_call(i, "Activate");
}

void tray_item_menu(int idx) {
    int i = resolved_index(idx);
    if (i < 0) return;
    item_call(i, "ContextMenu");
}
/* ---------------------------------------------------------------- */
/* Menu interaction: dbusmenu items vs classic Activate/ContextMenu */
/* ---------------------------------------------------------------- */

int tray_item_menu_kind(int idx) {
    int i = resolved_index(idx);
    if (i < 0) return TRAY_MENU_NONE;
    TrayItem *it = &T.items[i];
    if (it->has_dbusmenu) return TRAY_MENU_DBUS;
    if (it->has_context_menu) return TRAY_MENU_CONTEXT;
    if (it->has_activate) return TRAY_MENU_ACTIVATE;
    return TRAY_MENU_NONE;
}

int tray_menu_fetch(int idx, int parent_id, TrayMenuRow *rows, int max) {
    int i = resolved_index(idx);
    if (i < 0 || !rows || max <= 0) return -1;
    TrayItem *it = &T.items[i];
    if (!it->has_dbusmenu) return -1;
    DbmRow tmp[TRAY_MENU_MAX];
    int want = max > TRAY_MENU_MAX ? TRAY_MENU_MAX : max;
    int n = dbm_fetch(T.conn, it->service, it->menu_path, parent_id, tmp, want);
    if (n < 0) return -1;
    for (int k = 0; k < n; k++) {
        rows[k].id = tmp[k].id;
        snprintf(rows[k].label, sizeof(rows[k].label), "%s", tmp[k].label);
        rows[k].separator = tmp[k].separator;
        rows[k].enabled = tmp[k].enabled;
        rows[k].submenu = tmp[k].submenu;
    }
    return n;
}

void tray_menu_activate(int idx, int id) {
    int i = resolved_index(idx);
    if (i < 0) return;
    TrayItem *it = &T.items[i];
    if (!it->has_dbusmenu) return;
    tray_dbg("menu click %s%s item %d", it->service, it->menu_path, id);
    dbm_click(T.conn, it->service, it->menu_path, id);
    tray_changed();
}
