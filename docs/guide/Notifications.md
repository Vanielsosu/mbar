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
history = 100        # ring buffer size (max. 128)
max_items = 10       # rows shown in the drop-down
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

With notifications disabled, the bell shows a muted/crossed state and toasts
are never shown. The rest of the bar is unaffected.

## Notification centre widget

Add `notifications` to a bar section (for example
`right = ["clock", "notifications"]`); its padding and icon size are listed in
[Widget-Options](Widget-Options.md#notifications).

- Left click opens the drop-down; second click closes it.
- Rows show the notification icon (28×28 px; raw `image-data` avatars are
  clipped to a circle), app name, summary, a body preview wrapped to at most
  two lines with an ellipsis and the age; a coloured stripe indicates urgency
  (red = critical, cyan = normal, grey = low).
- Click a row to dismiss that notification.
- "Clear all" dismisses the whole history.

## Protocol details

Implemented methods: `Notify`, `CloseNotification`, `GetCapabilities`,
`GetServerInformation`. Signals: `NotificationClosed`, `ActionInvoked` are
handled where applicable; `body`/`body-markup`/`icon-static` capabilities are
advertised. Notification icons (`image-data` hints and app icons) are decoded
with gdk-pixbuf; [Toasts](Toasts.md) describes how they are drawn in popups.

The server name is `mbar`; disabling `[notifications]` releases the name so a
real daemon can start afterwards.
