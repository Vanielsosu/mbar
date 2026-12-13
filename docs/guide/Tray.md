# Tray

mbar implements a StatusNotifierItem (SNI) host, the modern replaced-by-nothing
tray protocol used by KDE, Steam, Discord, Telegram, nm-applet, etc.

## How it works

- If nobody owns `org.kde.StatusNotifierWatcher`, mbar claims the name and acts
  as the watcher host: applications register their items and mbar renders them.
- If a watcher already exists (for example a desktop shell's), mbar runs in
  **observer mode**: it asks the existing watcher for its item list and follows
  its signals. Items registered by both name and object path are resolved
  (Steam registers a path-form `org/ayatana/NotificationItem/steam` item).
- Item metadata (`IconName`, `IconPixmap`, `Title`) is fetched asynchronously;
  icons come from the icon theme, with `IconPixmap` fallback. Applications
  without any icon/title are skipped instead of showing a `?` placeholder.
- Clicking an icon calls SNI `Activate` (left) or `ContextMenu` (right).

## Widget

```toml
[bar-1]
right = ["tray"]

[widget.tray]
padding = 6
spacing = 8
icon_size = 16
```

## Troubleshooting

- **No icons at all** — check whether a tray host is running at all:
  `gdbus call --session --dest org.kde.StatusNotifierWatcher --object-path /StatusNotifierWatcher --method org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems`
  (a stale watcher that never answers will be handled by mbar's bus fallback,
  but the app's own SNI item must exist).
- **Steam / an app shows no icon until restart** — the application registers its
  SNI item at startup; if its item process is gone, restart the application.
- **Icon shows but does nothing** — the app's `Activate` handler may ignore the
  call; try right click (`ContextMenu`) or the app's own window.
- **Multiple tray hosts** — do not run two bars that both host the watcher; mbar
  handles this by observer mode, but a second mbar instance adds another copy of
  every icon.
- Enable debug logging to see item discovery: `MBAR_DEBUG=1 mbar ...` prints
  `[tray] item added/resolved/activate` lines.
