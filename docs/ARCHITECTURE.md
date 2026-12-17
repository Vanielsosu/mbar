# mbar architecture and modularisation notes

This page records what the code is made of today, which parts already are
independent enough to be libraries, and which extractions would be worth the
churn. It is meant for contributors who want to reuse pieces of mbar in
another Wayland panel or split the tree later.

## Layers of the current tree

```
main.c                  event loop (wl fd + dbus fds + IPC watch fds + timers)
├── wayland.c/.h        registry, layer-shell surfaces, shm buffers, pointer
│                       routing, frame callbacks, idle-inhibit
├── ipc.c/.h            mango WM IPC: request/response + streaming watch
├── bar.c/.h            one bar surface per output: widget layout, pointer
│                       routing, drop-down popup surface, autohide
│   └── widgets/*.c     taglist, taskbar, clock, date, weather, sysmon, tray,
│                       notifications, caffeine, lua:<name>
├── config.c/.h         TOML parser for [general]/[bar-N]/[widget.*] etc.
├── log.c/.h            optional --log file logging: timestamped [WARN]/[INFO]/
│                       [MEM] lines, 2 MiB rotation to <file>.1
├── render.c/.h         cairo/pango drawing helpers + gdk-pixbuf loading
├── theme.c/.h          GTK/Qt palette extraction + colour tokens
├── icon.c/.h           icon theme + .desktop + Steam artwork resolution
├── capture.c/.h        window screenshot via grim (subprocess)
├── toast.c/.h          notification popup surfaces
├── notify.c/.h         org.freedesktop.Notifications server
├── tray.c/.h           StatusNotifierItem host/observer discovery + menu glue
├── tray_icon.c         tray SNI metadata/icon fetch and resolve
├── tray_internal.h     shared tray structs/prototypes
├── dbusmenu.c/.h       com.canonical.dbusmenu client for tray menus
├── lua_widget.c/.h     Lua 5.3 widget modules: lifecycle, styling, drop-down
├── lua_children.c      panel.exec / watch / exec_async child plumbing + poll
├── lua_widget_internal.h  shared Lua widget structs/constants
├── wallpaper.c/.h      per-output wallpaper surface + animation
└── generated/          wlr-layer-shell, idle-inhibit protocol code
```

## Already independent pieces

These modules have no panel-specific dependencies beyond `render`/`wayland`
and are the easiest candidates to compile into small libraries as-is:

| Module | LOC | Dependencies | Reuse potential |
|---|---|---|---|
| `render.c` | 231 | cairo, pango, gdk-pixbuf | drawing helpers usable by any cairo bar |
| `theme.c` | 460 | GTK settings files, cairo | palette extraction for any GTK/Qt app |
| `icon.c` | 645 | cairo, gdk-pixbuf | XDG icon + .desktop + Steam artwork lookup |
| `capture.c` | 160 | grim, cairo | "screenshot a region" helper (Wayland or X11) |
| `dbusmenu.c` | 207 | libdbus | client for tray menus independent of SNI hosting |
| `idle-inhibit` + `wayland.c` | 821 | libwayland, layer-shell | thin layer-shell toolkit |

`notify.c` (498) is a complete `org.freedesktop.Notifications` server; it
depends on the panel only for the history callback, so it can be lifted out
with a small callback interface.

`toast.c` (291) is a standalone notification-popup surface built on
`wayland.c`; its only input is the notification list and its placement config.

## Coupled pieces

- `bar.c` (653) owns layout, input routing and the popup surface; every widget
  draws through `Bar` accessors (`widget_int.h`). Extracting a "panel core"
  would mean promoting `WidgetOps` + `Bar` accessors into a small API.
- `widgets/*` are already self-contained: each has `*_widget_create()`, a
  static `WidgetOps` table, and talks to the bar only through
  `widget_int.h`/`widget.h`. A third-party widget could be added without
  touching `bar.c`.
- `tray.c` keeps SNI discovery/host, menu glue and the item table; metadata
  fetching/icon resolution moved to `tray_icon.c` in 0.7.0 (`tray_internal.h`
  holds shared structs). `dbusmenu.c` holds the menu protocol.
- `lua_widget.c` keeps widget/module lifecycle, styling and drop-down rendering;
  `panel.exec`/`watch`/`exec_async` child plumbing and polling live in
  `lua_children.c` (`lua_widget_internal.h` holds shared structs/defines).
- `main.c` (389) is the composition root; it can stay small because all
  subsystems expose init/tick/destroy.

## Suggested split if mbar ever ships libraries

1. `libmbar-render` — `render.c`, `theme.c`, `icon.c` (no Wayland deps).
2. `libmbar-wayland` — `wayland.c` + generated layer-shell/idle-inhibit code,
   exposing a "create layered surface, get shm buffer, route input" API.
3. `libmbar-tray` — `tray.c` + `dbusmenu.c` + SNI name watcher.
4. `libmbar-notify` — `notify.c` + `toast.c` (popup server/host).
5. `mbar` — `main.c`, `bar.c`, `config.c`, `ipc.c`, widgets, Lua.

The split is mechanical for 1, 3 and 4; 2 needs the `WlSurfaceCfg` struct kept
stable; 5 stays the application.

## Simplifications applied in 0.5.0

- Drop-down drawing uses a dedicated `PangoLayout` per popup surface
  (`bar_dd_layout()`) instead of reusing the bar layout, removing a class of
  Pango/cairo mismatches.
- Hover hooks live in the generic widget interface
  (`hover_enter`/`hover_leave`/`dropdown_close`), so any widget can implement
  hover menus, not just the taskbar.
- Preview capture moved out of the taskbar draw path into `capture_region()`;
  menus hide the preview area entirely when a capture is unavailable.
- Icon resolution moved out of the widgets into `icon_lookup_app()`; widgets
  now ask for an app icon by app_id/title only.
- `dbusmenu.c` isolated from `tray.c`; the SNI host and menu protocol no longer
  share state.
- Container data for `[toast]`, `[wallpaper]` and `[widget.*]` stays in
  `config.[ch]` with no other module parsing TOML.
