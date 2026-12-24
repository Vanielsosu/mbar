/* tray_internal.h — shared state between tray.c (SNI watcher/D-Bus menu
 * glue) and tray_icon.c (IconPixmap/icon decoding, metadata and resolve). */
#ifndef TRAY_INTERNAL_H
#define TRAY_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <cairo/cairo.h>
#include <dbus/dbus.h>

#include "tray.h"

/* Upper bounds for async D-Bus calls so a dead peer times out promptly
 * without stalling the main loop. */
#define TRAY_PROP_TIMEOUT_MS 300
#define TRAY_PROBE_TIMEOUT_MS 500
#define TRAY_ENUM_TIMEOUT_MS 800

/* Lazy ListNames rescan cadence and metadata retry spacing. */
#define TRAY_SCAN_INTERVAL_MS 5000
#define TRAY_META_RETRY_MS 3000
/* Liveness sweep cadence: how often every tracked service name is checked
 * for an owner, so items of exited applications disappear from the bar. */
#define TRAY_LIVENESS_INTERVAL_MS 1000
/* Upper bound for the per-name async GetNameOwner probe. The probe is only a
 * hint: on timeout or error the item is kept (the resolve retry backoff
 * still drops genuinely dead services after TRAY_MAX_RESOLVE_ATTEMPTS). */
#define TRAY_LIVENESS_TIMEOUT_MS 100
/* Unresolved items are retried at most this many times, then dropped so a
 * phantom "?" box never lingers forever. */
#define TRAY_MAX_RESOLVE_ATTEMPTS 5

typedef struct {
    uint64_t id;               /* monotonic ID for stable menu ownership */
    char service[256];         /* D-Bus max name length is 255 + NUL */
    char owner[256];           /* unique connection name (:1.x) of service */
    long long owner_retry_at;  /* monotonic ms deadline for owner lookup retry */
    char path[256];            /* registered/given object path */
    bool path_form;            /* registered at a custom (non-default) path */
    bool resolved;             /* metadata + activation path confirmed */
    bool use_fdo_iface;        /* org.freedesktop.StatusNotifierItem fallback */
    int resolve_attempts;      /* failed resolve rounds so far */
    char icon_theme_path[256]; /* IconThemePath property, for file fallback */
    char icon_name[160];
    char title[128];
    char status[32];
    cairo_surface_t *icon;
    int icon_size;
    bool icon_owned;           /* we own it->icon (pixmap or file) */
    bool icon_from_pixmap;     /* it->icon decoded directly from IconPixmap */
    bool meta_pending;         /* metadata fetch needs retry */
    long long meta_retry_at;   /* monotonic ms deadline for the retry */
    bool has_activate;         /* StatusNotifierItem.Activate exists */
    bool has_context_menu;     /* StatusNotifierItem.ContextMenu exists */
    bool has_dbusmenu;         /* Menu property -> com.canonical.dbusmenu works */
    bool item_is_menu;         /* ItemIsMenu property */
    char menu_path[256];       /* dbusmenu object path from the Menu property */
    /* In-flight async D-Bus calls owned by this item (always cancelled in
     * item_free() before removal or tray_shutdown()). Callbacks locate the
     * item by matching the DBusPendingCall* handle, so realloc/memmove of
     * T.items never invalidates callback state. */
    DBusPendingCall *pending_meta;
    DBusPendingCall *pending_introspect;
    DBusPendingCall *pending_owner;
    uint8_t meta_cand_idx;     /* 0 = it->path, 1 = "/StatusNotifierItem" */
    uint8_t meta_iface_idx;    /* 0 = org.kde.*, 1 = org.freedesktop.* */
    bool meta_resolving;       /* true during initial resolve, false on refresh */
    bool owner_check_liveness; /* true when pending_owner is a liveness sweep */
} TrayItem;

typedef struct {
    DBusConnection *conn;
    bool active;
    bool observer; /* true when another process owns the watcher name */
    uint64_t next_id;
    TrayItem *items; /* dynamic array (no fixed item cap) */
    int count;
    int cap;
    void (*cb)(void *ud);
    void *cb_ud;
    long long next_scan_at;     /* monotonic ms deadline for ListNames scan */
    long long next_liveness_at; /* monotonic ms deadline for liveness sweep */
    bool want_host;             /* watcher name became free: try to claim it */
    bool want_observer;         /* someone else took the watcher name: observe it */
    int icon_want;              /* preferred tray icon size (0 -> 16 px default) */
    /* Global in-flight async calls (cancelled in tray_shutdown()). */
    DBusPendingCall *pending_scan;
    DBusPendingCall *pending_observer;
    char **pending_paths;       /* observer path-form entries awaiting ListNames */
    int npending_paths;
} TrayState;

extern TrayState T;

int tray_icon_want(void);
const char *tray_item_iface(const TrayItem *it);
void tray_notify_changed(void);
void tray_item_add_match(const TrayItem *it);
cairo_surface_t *tray_item_icon_at(TrayItem *it, int size);
void item_invalidate_icon(TrayItem *it);
void item_free(TrayItem *it);
bool tray_item_resolve_async(TrayItem *it);
bool tray_item_refresh_async(TrayItem *it, bool force);

#endif
