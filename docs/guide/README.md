# mbar

**mbar** is a lightweight status bar for [MangoWM](https://github.com/mangowm/mango)
and other Wayland compositors, written in C on top of `wlr-layer-shell`. It
talks to MangoWM over its IPC socket for native compositor state, runs in
generic layer-shell mode with bundled `lua:ipc_*` widgets on Sway, Hyprland,
Niri and River, and needs no GUI toolkit (only wayland, cairo, pango,
gdk-pixbuf, libdbus and lua at runtime).

![screenshot](https://raw.githubusercontent.com/Vanielsosu/mbar/main/docs/screenshot.png)

## Quick start

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si                 # Arch Linux
mbar -c ~/.config/mbar/config.toml
```

Other distributions, building and autostart: [Installation](Installation.md).
Starter configs (`minimal`, `telemetry`, `dual-monitor`) are installed in
`/usr/share/mbar/presets/`.

## What it does

- **Bars** — multiple `[bar-N]` panels (`1..64`), horizontal or vertical, each on
  one monitor or all, with autohide, hover pills, active-pill insets, edge
  borders, per-element transparency (`opacity` / `bg_opacity`) and theme-aware
  colour palettes.
- **Built-in widgets** — tag list (with workspace previews), taskbar (window
  previews and restore/minimise actions), clock/date, weather, system monitor,
  keyboard layout (click/scroll cycling and a layout drop-down), caffeine, tray,
  notifications and custom Lua widgets.
- **Panel menu** — right-click unused bar space for reload, quick settings
  (autohide, theme, wallpaper, edit config) and your own commands from
  `[quick_menu]`.
- **Compositor integration** — event-driven tag/client/keyboard streams and a
  single Reactor event loop; selective redraw with partial-damage commits;
  generic wlr-layer-shell mode with `lua:ipc_*` widgets when no MangoWM IPC
  socket is present.
- **Desktop services** — a StatusNotifierItem tray host with app menus, a
  built-in `org.freedesktop.Notifications` server with toasts and a notification
  centre, and a wallpaper engine with per-monitor folders.
- **Lua scripting** — `lua:<name>` widgets with `panel.exec`,
  non-blocking `panel.exec_async`, event watches (`panel.watch`), interactive
  drop-downs and a publish/subscribe state bus (`mbar.subscribe` /
  `mbar.publish`).
- **Operations** — diff-based `SIGHUP` reload, recoverable Lua errors, and
  timestamped file logging with memory/cache reports.
- **Extensible backend** — compositor access goes through a
  `CompositorBackend` seam; MangoWM IPC is the first implementation.

## Documentation

| Page | Contents |
|---|---|
| [Installation](Installation.md) | dependencies, building, CLI flags, autostart |
| [Configuration](Configuration.md) | config location, example config, `[general]`, `[bar-N]`, panel menu, colours, reload, logging |
| [Widgets](Widgets.md) | behaviour and interactions of every built-in widget |
| [Widgets and options](Widget-Options.md) | every option of the built-in and bundled Lua widgets: defaults and ranges |
| [Lua Widgets](Lua-Widgets.md) | module contract, `panel`/`mbar` API, drop-downs, state bus |
| [Bundled Lua Widgets](Bundled-Lua-Widgets.md) | behaviour and interactions of the 12 bundled Lua widgets (`audio`, `mpris`, `network`, `power`, ...) |
| [Custom IPC (Lua)](Custom-IPC-Lua.md) | bundled `ipc_*` Lua widgets for Hyprland (`.conf` & 0.56+ Lua), Sway, Niri, River (classic), and custom tray IPC |
| [Notifications](Notifications.md) | notification server, history, centre |
| [Toasts](Toasts.md) | notification popups: position, monitor, size, expiry |
| [Tray](Tray.md) | StatusNotifierItem support and troubleshooting |
| [Wallpaper](Wallpaper.md) | folder cycling, effects, per-monitor config |
| [Backends](Backends.md) | `CompositorBackend` seam, MangoWM IPC backend and Wayland-standard scope |
| [Troubleshooting](Troubleshooting.md) | common issues and debug logging |
| [Development](Development.md) | source layout, tests, packaging |
| [Architecture](../ARCHITECTURE.md) | internal module layout and data flow |
| [Credits](Credits.md) | third-party code, licenses, GPL compatibility |

## License

GPL-3.0-or-later.
