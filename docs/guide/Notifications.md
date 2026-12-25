# Notifications

mbar can act as the session notification server
(`org.freedesktop.Notifications`) and shows notifications in two places:

1. **Toast popups** — transient overlay windows (see [Toasts](Toasts.md)).
2. **Notification centre** — the `notifications` bell widget with an unread
   counter and a drop-down history.

## Configuration

```toml
[notifications]
enabled = true       # own org.freedesktop.Notifications
history = 100        # ring buffer size (1..128)
max_items = 10       # rows shown in the drop-down (1..32)
icon = "bell"        # icon name for the bell
```

## Opting out

If another daemon already owns `org.freedesktop.Notifications` (dunst, mako,
swaync, GNOME Shell, ...), mbar prints a warning and does not take the name —
you can simply leave `[notifications] enabled = true` and keep using your
daemon, but mbar's history/toasts will then receive nothing.

To use another daemon explicitly:

```toml
[notifications]
enabled = false
```

With notifications disabled, the bell shows a muted colour state (no
crossed-bell icon is drawn) and toasts are never shown. The rest of the bar is
unaffected.

## Notification centre widget

Add `notifications` to a bar section (for example
`right = ["clock", "notifications"]`); its padding and icon size are listed in
[Widget-Options](Widget-Options.md#notifications).

- Left click opens the drop-down; second click closes it.
- Rows show the notification icon (28×28 px; raw `image-data` avatars are
  clipped to a circle), `summary` (falling back to `app_name` only when
  `summary` is empty), a body preview wrapped to at most two lines with an
  ellipsis, and the age; a coloured stripe indicates urgency (red = critical,
  cyan = normal, grey = low).
- Click a row to dismiss that notification.
- "Clear all" dismisses the whole history.

## Protocol details

Implemented methods: `Notify`, `CloseNotification`, `GetCapabilities`,
`GetServerInformation`. Only the `NotificationClosed` signal is emitted; the
`actions` array passed to `Notify` is currently ignored (no `ActionInvoked`
signal is emitted). Advertised capabilities: `body`, `body-markup`,
`icon-static`, `persistence`. Raw `image-data`/`icon_data` hints are decoded
directly from raw RGB/RGBA bytes and area-downscaled at ingest to at most
`96×96` premultiplied Cairo ARGB32 surfaces (shared with toasts via
refcounting); application icons resolve via `icon_lookup()`.
[Toasts](Toasts.md) describes how they are drawn in popups.

The server name is `mbar`; disabling `[notifications]` releases the name so a
real daemon can start afterwards.
