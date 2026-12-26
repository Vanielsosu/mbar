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
  drop-down; otherwise left click calls `Activate` and right click calls
  `ContextMenu` (when supported). The drop-down draws two floating cards: a
  header card with the item title (inside a submenu it also shows a clickable
  `‹ Back` affordance), and an items card with hovered rows, separators,
  dimmed label-disabled entries and `▸` submenu arrows. An empty menu shows
  `No items` in the items card.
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

### Inline collapsible mode

Set `collapsible = true` under `[widget.tray]` to fold unpinned icons behind a
toggle button directly inside the bar:

- `collapsed` defaults to `true` when `collapsible = true` (set `false` to
  start expanded).
- `pinned` is a comma-separated list of case-insensitive substrings matched
  against each item's title (or its numeric item ID when the title is empty).
  Pinned items stay visible while collapsed; unpinned items appear when the
  toggle button is clicked.
- `collapse_icon` / `expand_icon` pick custom icon names from `icons-path`
  (falling back to `▸`/`◂` on horizontal/rotated bars and `▾`/`▴` on upright
  vertical bars).
- `toggle_position` places the toggle at `"start"` (default) or `"end"`.
- `hide_empty` (`true` by default) hides the toggle button when there are no
  tray items.

```toml
[widget.tray]
collapsible = true
collapsed = true
pinned = "nm-applet, discord"
toggle_position = "start"
hide_empty = true
```

### Drag-to-reorder

Press and drag any tray icon past 6 px to reorder it within that tray widget
for the current session (each tray widget maintains its own order without
mutating the global SNI list). During a drag the pointer switches from `grab`
to `grabbing`, the dragged icon dims and a 2 px cyan insertion bar marks the
drop slot; releasing before crossing 6 px triggers the normal left-click action.
In collapsed mode, reordering pinned icons preserves the relative positions of
hidden (unpinned) items.

## Troubleshooting

- **No icons at all** — check whether a tray host is running at all:
  `gdbus call --session --dest org.kde.StatusNotifierWatcher --object-path /StatusNotifierWatcher --method org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems`
  (a stale watcher that never answers will be handled by mbar's bus fallback,
  but the app's own SNI item must exist).
- **Steam / an app shows no icon until restart** — the application registers its
  SNI item at startup; if its item process is gone, restart the application.
- **Icon shows but does nothing** — check that the item exposes a
  `dbusmenu`: run `gdbus introspect --session --dest <item-service>
  --object-path <item-path>` or look for `[tray] resolved ... (iface=...
  dbusmenu=1)` and `[tray] caps ... (activate=0 context=0 dbusmenu=1)` in
  `MBAR_DEBUG=1` output. `Activate` is a no-op for
  items that only implement a menu.
- **An app that was started before the bar shows no icon** — the app registered
  its SNI item when no watcher existed; restart the app once with mbar running
  (mbar then becomes the watcher and the app registers normally).
- **Multiple tray hosts** — do not run two bars that both host the watcher; mbar
  handles this by observer mode, but a second mbar instance adds another copy of
  every icon.
- Enable debug logging to see item discovery: `MBAR_DEBUG=1 mbar ...` prints
  `[tray] item added/resolved/activate` lines.
