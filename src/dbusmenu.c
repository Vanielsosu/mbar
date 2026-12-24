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

#include "core/dbus_glue.h"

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
    DBusMessageIter arr, val;
    if (!dbus_iter_enter_array(props, &arr)) return visible;
    const char *key = NULL;
    while (dbus_iter_next_dict_entry(&arr, &key, &val)) {
        const char *s = NULL;
        bool b = false;
        if (!strcmp(key, "label") && dbus_iter_get_variant_str(&val, &s)) {
            set_label(row->label, sizeof(row->label), s);
            /* dbusmenu wraps ampersands as "&&". */
            char *amp;
            while ((amp = strstr(row->label, "&&")) != NULL) {
                *amp = '&';
                memmove(amp + 1, amp + 2, strlen(amp + 2) + 1);
            }
        } else if (!strcmp(key, "enabled") &&
                   dbus_iter_get_variant_bool(&val, &b)) {
            row->enabled = b;
        } else if (!strcmp(key, "visible") &&
                   dbus_iter_get_variant_bool(&val, &b)) {
            if (!b) visible = false;
        } else if (!strcmp(key, "type") &&
                   dbus_iter_get_variant_str(&val, &s)) {
            if (!strcmp(s, "separator")) row->separator = true;
        } else if (!strcmp(key, "children-display") &&
                   dbus_iter_get_variant_str(&val, &s)) {
            if (!strcmp(s, "submenu")) row->submenu = true;
        }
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
    DBusMessageIter arr, var;
    if (!dbus_iter_enter_array(children, &arr)) return count;
    while (dbus_iter_unwrap_variant(&arr, &var)) {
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
        DBusMessage *srep = dbus_call_sync_unref(conn, show, DBM_TIMEOUT_MS);
        if (srep) dbus_message_unref(srep);
    }

    DBusMessage *msg = dbus_message_new_method_call(service, menu_path,
            DBM_IFACE, "GetLayout");
    if (!msg) return -1;
    dbus_int32_t parent = parent_id;
    dbus_int32_t depth = DBM_MAX_DEPTH;
    /* Signature is (iias): parentId, recursionDepth, propertyNames. */
    DBusMessageIter ia, arr;
    dbus_message_iter_init_append(msg, &ia);
    dbus_message_iter_append_basic(&ia, DBUS_TYPE_INT32, &parent);
    dbus_message_iter_append_basic(&ia, DBUS_TYPE_INT32, &depth);
    dbus_message_iter_open_container(&ia, DBUS_TYPE_ARRAY, "s", &arr);
    dbus_message_iter_close_container(&ia, &arr);

    DBusMessage *reply = dbus_call_sync_unref(conn, msg, DBM_TIMEOUT_MS);
    if (!reply) return -1;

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
    dbus_int32_t zero = 0;
    dbus_uint32_t ts = 0;
    DBusMessageIter it;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &item);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &event);
    dbus_iter_append_variant_basic(&it, "i", DBUS_TYPE_INT32, &zero);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &ts);
    dbus_send_and_unref(conn, msg);
}
