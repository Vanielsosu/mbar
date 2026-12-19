/* dbusmenu.c — minimal com.canonical.dbusmenu client.
 *
 * AppIndicator-style tray items (Steam, EasyEffects, etc.) do not implement
 * org.kde.StatusNotifierItem.Activate/ContextMenu; instead they expose a
 * com.canonical.dbusmenu object through the item's "Menu" property. We fetch
 * its layout on demand and send "clicked" events with Event().
 */

#include "dbusmenu.h"

#include <stdio.h>
#include <string.h>

#define DBM_IFACE "com.canonical.dbusmenu"
#define DBM_TIMEOUT_MS 600
#define DBM_MAX_DEPTH 4

/* dbusmenu labels use '_' as the mnemonic marker; drop it so "&File" style
 * menus render without stray underscores. */
static void set_label(char *dst, size_t len, const char *src) {
    size_t o = 0;
    if (!src) { dst[0] = '\0'; return; }
    for (size_t i = 0; src[i] && o + 1 < len; i++) {
        if (src[i] == '_' && src[i + 1] && src[i + 1] != '_') continue;
        dst[o++] = src[i];
    }
    dst[o] = '\0';
}

static bool parse_props(DBusMessageIter *props, DbmRow *row) {
    bool visible = true;
    if (dbus_message_iter_get_arg_type(props) != DBUS_TYPE_ARRAY) return visible;
    DBusMessageIter it;
    dbus_message_iter_recurse(props, &it);
    while (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter de, var;
        dbus_message_iter_recurse(&it, &de);
        const char *key = NULL;
        if (dbus_message_iter_get_arg_type(&de) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&de, &key);
        if (!dbus_message_iter_next(&de) ||
            dbus_message_iter_get_arg_type(&de) != DBUS_TYPE_VARIANT) {
            dbus_message_iter_next(&it);
            continue;
        }
        dbus_message_iter_recurse(&de, &var);
        if (key && !strcmp(key, "label") &&
            dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRING) {
            const char *s = NULL;
            dbus_message_iter_get_basic(&var, &s);
            set_label(row->label, sizeof(row->label), s);
            /* dbusmenu wraps ampersands as "&&". */
            char *amp;
            while ((amp = strstr(row->label, "&&")) != NULL) {
                *amp = '&';
                memmove(amp + 1, amp + 2, strlen(amp + 2) + 1);
            }
        } else if (key && !strcmp(key, "enabled") &&
                   dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t b = 0;
            dbus_message_iter_get_basic(&var, &b);
            row->enabled = b != 0;
        } else if (key && !strcmp(key, "visible") &&
                   dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t b = 1;
            dbus_message_iter_get_basic(&var, &b);
            if (!b) visible = false;
        } else if (key && !strcmp(key, "type") &&
                   dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRING) {
            const char *s = NULL;
            dbus_message_iter_get_basic(&var, &s);
            if (s && !strcmp(s, "separator")) row->separator = true;
        } else if (key && !strcmp(key, "children-display") &&
                   dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRING) {
            const char *s = NULL;
            dbus_message_iter_get_basic(&var, &s);
            if (s && !strcmp(s, "submenu")) row->submenu = true;
        }
        dbus_message_iter_next(&it);
    }
    return visible;
}

/* Parse one layout struct: (i a{sv} av). Returns visibility, fills row. */
static bool parse_layout_struct(DBusMessageIter *st, DbmRow *row) {
    dbus_int32_t id = 0;
    if (dbus_message_iter_get_arg_type(st) == DBUS_TYPE_INT32) {
        dbus_message_iter_get_basic(st, &id);
        row->id = id;
    }
    if (!dbus_message_iter_next(st)) return true;
    return parse_props(st, row);
    /* children array is not descended here: callers fetch one level at a time */
}

/* Iterate a variant-wrapped array of layout structs and append visible rows. */
static int parse_children(DBusMessageIter *children, DbmRow *out, int max,
                          int count) {
    if (dbus_message_iter_get_arg_type(children) != DBUS_TYPE_ARRAY) return count;
    DBusMessageIter arr;
    dbus_message_iter_recurse(children, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_VARIANT) {
        DBusMessageIter var;
        dbus_message_iter_recurse(&arr, &var);
        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRUCT) {
            DBusMessageIter st;
            dbus_message_iter_recurse(&var, &st);
            DbmRow row;
            memset(&row, 0, sizeof(row));
            row.enabled = true;
            bool visible = parse_layout_struct(&st, &row);
            /* Skip explicitly hidden items and invisible fillers. */
            if (visible && (row.separator || row.label[0])) {
                if (count < max) out[count++] = row;
            }
        }
        dbus_message_iter_next(&arr);
    }
    return count;
}

int dbm_fetch(DBusConnection *conn, const char *service, const char *menu_path,
              int parent_id, DbmRow *out, int max) {
    if (!conn || !service || !menu_path || !service[0] || !menu_path[0])
        return -1;
    if (max < 0 || !out) return -1;

    /* Ask the app to build the menu now (many appindicators are lazy). */
    DBusMessage *show = dbus_message_new_method_call(service, menu_path,
            DBM_IFACE, "AboutToShow");
    if (show) {
        dbus_int32_t id = parent_id;
        dbus_message_append_args(show, DBUS_TYPE_INT32, &id, DBUS_TYPE_INVALID);
        DBusError serr;
        dbus_error_init(&serr);
        DBusMessage *srep = dbus_connection_send_with_reply_and_block(conn,
                show, DBM_TIMEOUT_MS, &serr);
        dbus_error_free(&serr);
        if (srep) dbus_message_unref(srep);
        dbus_message_unref(show);
    }

    DBusMessage *msg = dbus_message_new_method_call(service, menu_path,
            DBM_IFACE, "GetLayout");
    if (!msg) return -1;
    dbus_int32_t parent = parent_id;
    dbus_int32_t depth = DBM_MAX_DEPTH;
    /* Signature is (iias): parentId, recursionDepth, propertyNames. */
    DBusMessageIter ia;
    dbus_message_iter_init_append(msg, &ia);
    dbus_message_iter_append_basic(&ia, DBUS_TYPE_INT32, &parent);
    dbus_message_iter_append_basic(&ia, DBUS_TYPE_INT32, &depth);
    DBusMessageIter arr;
    dbus_message_iter_open_container(&ia, DBUS_TYPE_ARRAY, "s", &arr);
    dbus_message_iter_close_container(&ia, &arr);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg,
            DBM_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (!reply) {
        dbus_error_free(&err);
        return -1;
    }

    int count = -1;
    DBusMessageIter it;
    if (dbus_message_iter_init(reply, &it)) {
        /* skip revision (u); layout follows as a struct */
        if (dbus_message_iter_next(&it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRUCT) {
            DBusMessageIter st;
            dbus_message_iter_recurse(&it, &st);
            DbmRow root;
            memset(&root, 0, sizeof(root));
            parse_layout_struct(&st, &root); /* id, props */
            if (dbus_message_iter_next(&st)) {
                count = parse_children(&st, out, max, 0);
            }
        }
    }
    dbus_message_unref(reply);
    return count;
}

void dbm_click(DBusConnection *conn, const char *service, const char *menu_path,
               int id) {
    if (!conn || !service || !menu_path) return;
    DBusMessage *msg = dbus_message_new_method_call(service, menu_path,
            DBM_IFACE, "Event");
    if (!msg) return;
    dbus_int32_t item = id;
    const char *event = "clicked";
    dbus_uint32_t ts = 0;
    DBusMessageIter it, var;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &item);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &event);
    dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "i", &var);
    dbus_int32_t zero = 0;
    dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &zero);
    dbus_message_iter_close_container(&it, &var);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &ts);
    dbus_connection_send(conn, msg, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(msg);
}
