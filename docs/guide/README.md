# mbar

**mbar** is a lightweight status bar for [MangoWM](https://github.com/mangowm/mango),
written in C on top of Wayland layer-shell. It talks to MangoWM over its IPC
socket, so it shows real compositor state and needs no GUI toolkit (only
cairo, pango, gdk-pixbuf and libdbus at runtime).

![screenshot](https://raw.githubusercontent.com/Vanielsosu/mbar/main/docs/screenshot.png)

## Features

- **Widget-based bars**: `taglist`, `taskbar`, `clock`, `date`, `weather`,
  `sysmon`, `caffeine`, `keyboard`, `tray`, `notifications`, and custom
  `lua:<name>` widgets.
- **Multiple bars** (`[bar-N]`), each with its own monitor, position, height,
  layer, colours and widget set. Run a bar on every output or one per monitor.
  Optional hover pill behind interactive widgets (`hover`, `hover_bg`,
  `hover_radius`, inset with `hover_margin_x` / `hover_margin_y`), active pill
  insets (`pill_margin_x` / `pill_margin_y`) and inner edge borders
  (`border_top`, `border_bottom`, `border_color`, `border_width`).
- **Event-driven updates**: tags, clients and keyboard layout arrive from the
  compositor's `watch all-monitors`, `watch all-clients` and `watch
  keyboardlayout` streams; Lua widgets can watch helper commands with
  `panel.watch` (audio `pactl subscribe`, network `nmcli monitor`, MPRIS
  `playerctl -F status`). Polling (`refresh_interval_ms`, keyboard
  `interval_ms`, Lua `tick_ms`) is only the fallback when a stream is
  unavailable.
- **0.8.0 core**: a single Reactor event loop (poll + signalfd + timerfd and a
  min-heap timer queue, no fixed wakeups), a topic-based StateBus with
  selective redraws and partial-damage commits, arena-backed transactional
  config with diff-based SIGHUP reload, pure bar layout/autohide/drop-down
  modules, and dynamic monitor/client/widget caps (no fixed `MAX_BARS`).
- **Pluggable compositor backend**: all compositor access goes through the
  `CompositorBackend` vtable (`src/platform/backend.h`), with MangoWM IPC as
  the first implementation; see [Backends](Backends.md).
- **Scriptable Lua state bus**: modules can `mbar.subscribe(topic, fn)` and
  `mbar.publish(topic, payload)` custom topics (e.g. workspaces imported from
  `hyprctl`/`swaymsg`) or built-in topics; each widget has its own environment
  and bound `panel`/`mbar` tables. The drop-down is no longer capped at 32
  rows, and `exec_async` output accumulates on the heap (still max 64 KiB).
- **Diagnostics**: `mbar --log FILE` writes timestamped `[WARN]`, `[INFO]` and
  `[MEM]` lines (startup and shutdown entries, memory every 30 minutes,
  `SIGUSR1` for an immediate report, icon-cache/Lua memory line, 2 MiB
  rotation).
- **Tag list** reads tag state from the compositor (no `count` option),
  supports tag subsets, left/right click and scroll, hover highlighting, and
  optional `underline` / `border` decorations on the active tag.
- **Taskbar** for the current monitor or all monitors, icons/text/both,
  click to focus the window, right-click for a window preview menu
  (Close/Hide) or `preview = "hover"` to open it on hover, middle-click to
  minimise. Icons are scaled to `icon_size` (8..64) and centred; optional
  `underline` marks the focused window. Application icons resolve through icon
  themes, `.desktop` entries and Steam library artwork.
- **System tray** (StatusNotifierItem host), with icon and menu activation.
  SNI pixmaps are scaled, premultiplied and centred; the item under the pointer
  is highlighted.
- **Notifications**: optional built-in notification server, popup toasts with
  32 px icons (circular avatars for `image-data` icons) and a
  notification-centre drop-down with 28 px avatars and two-line body previews.
- **Wallpaper engine** with per-monitor folders and frame-synced transitions.
- **Autohide** per bar — stays visible while a drop-down is open or the pointer
  is in it; the clock ticks on wall-clock minute boundaries.
- **Custom icon files**: `[general] icons-path` points at a folder of PNG/SVG
  icons; every widget icon (`caffeine`, `keyboard`, `notifications`, taskbar
  fallback, ...) and Lua `M.icon()` can use `icon = "name"` from it. A default
  icon set ships in `icons/` and `/usr/share/mbar/icons/` (caffeine, keyboard,
  wifi, ethernet, offline, bell, volume, mute, mic, mic_mute, app, play, pause,
  launcher, layout, layout-{tile,scroller,monocle,grid,deck,dwindle,fair},
  power).
- **Lua widgets** for anything else — text, `panel.exec` shell calls,
  non-blocking `panel.exec_async(cmd, callback)`, event watches via
  `panel.watch(cmd, callback)` and interactive drop-down menus with per-item
  callbacks (rows highlight on hover, configurable with `hover_bg`).
  `M.text(opts)` can also return `{ text=..., fg=..., bg=... }` for per-state
  colours and a rounded background pill; a module error shows `!<name>` and
  retries with exponential backoff (1 s → 30 s), reloading from disk.
  `SIGHUP` reloads the config and all Lua modules in place; compositor state,
  tray and notification history survive the reload, while toast and wallpaper
  options are reloaded from the new config without a restart.
  Bundled examples cover audio, NetworkManager, MPRIS media controls
  (`mpris.lua`), an application launcher (`launcher.lua`), a per-tag MangoWM
  layout switcher (`layout.lua`, `setlayout` via click/scroll/drop-down) and a
  power/session menu (`power.lua`); every bundled module has its own page under
  [Lua Widgets](Lua-Widgets.md).

## Documentation pages

- [Installation](Installation.md)
- [Configuration](Configuration.md)
- [Widgets](Widgets.md)
- [Lua Widgets](Lua-Widgets.md)
- [Toasts](Toasts.md)
- [Notifications](Notifications.md)
- [Tray](Tray.md)
- [Wallpaper](Wallpaper.md)
- [Backends](Backends.md)
- [Troubleshooting](Troubleshooting.md)
- [Development](Development.md)
- [Architecture](../ARCHITECTURE.md)
- [Credits and licenses](Credits.md)

## Quick start

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si                 # Arch Linux
mbar -c ~/.config/mbar/config.toml
```

See **[Installation](Installation.md)** for other distributions and
`exec-once` integration with MangoWM.

## Documentation

| Page | Contents |
|---|---|
| [Installation](Installation.md) | dependencies, building, packaging, autostart |
| [Configuration](Configuration.md) | config file location, `[general]`, `[bar-N]` |
| [Widgets](Widgets.md) | every built-in widget and its options |
| [Lua Widgets](Lua-Widgets.md) | writing `lua:<name>` widgets |
| [Toasts](Toasts.md) | notification popups: position, monitor, size |
| [Notifications](Notifications.md) | notification server, history, centre |
| [Tray](Tray.md) | StatusNotifierItem support and troubleshooting |
| [Wallpaper](Wallpaper.md) | folder cycling, effects, per-monitor config |
| [Backends](Backends.md) | `CompositorBackend` seam, MangoWM IPC backend and Wayland-standard scope |
| [Troubleshooting](Troubleshooting.md) | common issues and debug logging |
| [Development](Development.md) | source layout, tests, packaging |
| [Credits](Credits.md) | third-party code, licenses, GPL compatibility |

## License

GPL-3.0-or-later.
