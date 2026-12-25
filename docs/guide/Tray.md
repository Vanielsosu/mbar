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
  icons come from the icon theme, with `IconPixmap` fallback. Unresolved items
  are skipped until their async metadata resolves; once resolved, an item
  lacking an icon is drawn as a `#4a4a4a` rounded square with the first
  character of its title (or `?` when the title is empty).
- `com.canonical.dbusmenu` (`Menu` property) takes priority over native SNI
  actions — Steam, EasyEffects, Discord and most AppIndicator apps expose it.
  When dbusmenu is available, both left and right clicks open the menu as a bar
  drop-down with separators and nested submenus; otherwise left click calls
  `Activate` and right click calls `ContextMenu` (when supported).
- If the existing watcher disappears while mbar runs in observer mode, mbar
  re-claims `org.kde.StatusNotifierWatcher` on the next dispatch (no restart
  needed), and switches back to observer mode if another watcher appears.

## Widget

Add `tray` to a bar section and set its padding, spacing or icon size as
described in [Widget-Options](Widget-Options.md#tray). mbar picks the best
matching `IconPixmap` variant an item offers, converts it to premultiplied
ARGB32, scales it with its aspect ratio and centres it in the slot; themed and
file icons are rendered at the requested size too. The item under the pointer
is highlighted, and clicks in the gaps between icons are ignored.

## Troubleshooting

- **No icons at all** — check whether a tray host is running at all:
  `gdbus call --session --dest org.kde.StatusNotifierWatcher --object-path /StatusNotifierWatcher --method org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems`
  (a stale watcher that never answers will be handled by mbar's bus fallback,
  but the app's own SNI item must exist).
- **Steam / an app shows no icon until restart** — the application registers its
  SNI item at startup; if its item process is gone, restart the application.
- **Icon shows but does nothing** — check that the item exposes a
  `dbusmenu`: run `gdbus introspect --session --dest <item-service>
  --object-path <item-path>` or look for `[tray] resolved ... (activate=0
  context=0 dbusmenu=1)` in `MBAR_DEBUG=1` output. `Activate` is a no-op for
  items that only implement a menu.
- **An app that was started before the bar shows no icon** — the app registered
  its SNI item when no watcher existed; restart the app once with mbar running
  (mbar then becomes the watcher and the app registers normally).
- **Multiple tray hosts** — do not run two bars that both host the watcher; mbar
  handles this by observer mode, but a second mbar instance adds another copy of
  every icon.
- Enable debug logging to see item discovery: `MBAR_DEBUG=1 mbar ...` prints
  `[tray] item added/resolved/activate` lines.
