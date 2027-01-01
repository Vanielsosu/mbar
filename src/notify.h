/* notify.h — freedesktop notification server (libdbus). */
#ifndef MP_NOTIFY_H
#define MP_NOTIFY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <cairo/cairo.h>

#include "config.h"

typedef struct {
    int id;
    char app_name[64];
    char summary[256];
    char body[1024];
    char icon[256];
    int urgency; /* 0 low, 1 normal, 2 critical */
    long long time_ms;
    long long expire_at; /* 0 = never (kept for compatibility) */
    bool popup;          /* a toast should currently be shown */
    long long popup_until; /* absolute monotonic ms to hide toast; 0 = never */
    int icon_w, icon_h;
    cairo_surface_t *icon_data; /* downscaled ARGB32 thumbnail (<= 96x96), owned */
} Notification;

typedef struct Notify Notify;

/* Copy updated [notifications] configuration without clearing notification
 * history or DND state. */
void notify_update_cfg(Notify *n, const NotificationCfg *cfg);

/* Do-Not-Disturb state (persists across SIGHUP reloads and notify restarts). */
bool notify_get_dnd(const Notify *n);
void notify_set_dnd(Notify *n, bool dnd);
bool notify_toggle_dnd(Notify *n);

/* Decide whether a notification sound should play and write the selected
 * preset name or file path into `out`.
 * Precedence:
 *   1. DND active -> false
 *   2. cfg->respect_sound_hints && suppress_sound -> false
 *   3. cfg->respect_sound_hints && non-empty hint_sound_file -> strip file://
 *      prefix, reject control chars, use if valid
 *   4. Per-urgency override (sound_low / sound_normal / sound_critical), else
 *      cfg->sound; "none" or "" -> false */
bool notify_resolve_sound_choice(const NotificationCfg *cfg, uint8_t urgency,
                                 bool suppress_sound,
                                 const char *hint_sound_file,
                                 bool dnd, char *out, size_t out_sz);

/* Returns NULL when notifications are disabled in the config or when another
 * notification daemon already owns the bus name. err is filled in that case. */
Notify *notify_init(const NotificationCfg *cfg, char *err, size_t errlen);
void notify_destroy(Notify *n);

int notify_fd(Notify *n);
void notify_dispatch(Notify *n);
/* Underlying libdbus connection (for attaching a core DbusGlue); NULL when
 * the notification server is disabled/unavailable. */
struct DBusConnection *notify_connection(Notify *n);
long long notify_next_deadline(Notify *n);
void notify_tick(Notify *n, long long now_ms);

/* Callback invoked whenever notifications change (new, expired, dismissed). */
void notify_set_callback(Notify *n, void (*cb)(void *ud), void *ud);

int notify_count(Notify *n);
/* Effective [notifications] limits after clamping (history 1..128,
 * max_items 1..32). */
int notify_history_limit(Notify *n);
int notify_max_items(Notify *n);
const Notification *notify_get(Notify *n, int idx);
void notify_dismiss(Notify *n, int id);
void notify_clear(Notify *n);
int notify_unread(Notify *n);
int notify_popup_count(Notify *n);

/* Fills out with pointers to currently-popupped notifications, newest first.
 * Returns the number written (bounded by max). */
int notify_popup_list(Notify *n, const Notification **out, int max);

/* Hides the toast for id (keeps it in history); no NotificationClosed. */
void notify_popup_hide(Notify *n, int id);

/* Push an internal notification (e.g. SIGHUP config or Lua reload error)
 * directly into the notification server so it appears as a transient toast
 * and in history without requiring a D-Bus round-trip. Returns the assigned
 * notification id (> 0), or 0 when n is NULL. */
int notify_push_local(Notify *n, const char *app_name, const char *summary,
                      const char *body, int urgency, int expire_ms);

/* Icon for a notification (cached surface) or NULL. */
cairo_surface_t *notify_notification_icon(Notify *n, const Notification *nt);

/* Process-wide instance used by the notification-center widget. */
void notify_set_global(Notify *n);
Notify *notify_global(void);

#endif
