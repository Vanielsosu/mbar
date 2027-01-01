# mbar

![screenshot](docs/screenshot.png)

A lightweight Wayland status bar built in C with native [MangoWM](https://github.com/mangowm/mango)
IPC and multi-compositor `wlr-layer-shell` support (Sway, Hyprland, Niri, River
via bundled Lua IPC widgets). Widget-based bars, several independent bars per
output, a StatusNotifierItem tray host, a built-in notification server with
popup toasts and history center, a drag-and-drop wallpaper engine and 17
bundled Lua widgets — with no GUI toolkit dependency (cairo / pango /
gdk-pixbuf / dbus).

> [!WARNING]
> **AI-assisted codebase:** Significant portions of mbar's code, tests and
> documentation were written with AI coding assistants. While the codebase is
> covered by automated C/Lua test suites and AddressSanitizer/UBSan checks,
> please review the code before deploying it in sensitive environments and
> report any bugs or edge cases you run into.

## Widgets overview

Enable built-in C widgets by name (e.g. `"clock"`, `"sysmon"`) and Lua widgets
as `"lua:<name>"` in any bar's `left`, `center` or `right` list. Full options
live in [Widget-Options](docs/guide/Widget-Options.md).

### Built-in C widgets

| Widget | Description |
|---|---|
| `taglist` | Workspace/tag indicators with hover minimap previews (MangoWM IPC) |
| `taskbar` | Per-monitor or global window list with icons and hover previews (MangoWM IPC) |
| `tray` | StatusNotifierItem (SNI) system tray host with optional collapsible pinning |
| `clock` | Configurable date/time readout with interactive drop-down calendar |
| `sysmon` | CPU, RAM, GPU, VRAM and temp in `text`, `bars` or `sparkline` style + Task Manager |
| `notifications` | Unread badge bell, Do-Not-Disturb toggle and notification history center |
| `keyboard` | Active keyboard layout indicator and switcher (MangoWM IPC) |
| `weather` | Async weather readout and forecast drop-down |
| `caffeine` | Wayland `idle-inhibit-unstable-v1` toggle to prevent screen sleep |
| `pill-N` | Rounded container capsule grouping multiple widgets with shared styling |

### Bundled Lua widgets (12)

Installed to `/usr/share/mbar/modules/` (docs: [Bundled Lua Widgets](docs/guide/Bundled-Lua-Widgets.md)).

| Widget | Purpose | Backend / Tool |
|---|---|---|
| `lua:audio` | Output volume, mute, sink picker and per-app mixer | `pactl` (PipeWire / PulseAudio) |
| `lua:audio_mic` | Microphone volume, mute, source picker and recording mixer | `pactl` |
| `lua:clock_extra` | Pure-Lua clock with seconds and 12 h / 24 h toggle | Pure Lua |
| `lua:cpu_temp` | Zero-fork CPU package temperature and sensor drop-down | Linux `hwmon` sysfs |
| `lua:hello` | Minimal starter template for writing custom Lua widgets | Pure Lua |
| `lua:launcher` | Application launcher with configurable favorites menu | `rofi` (configurable) |
| `lua:layout` | Per-tag layout switcher and picker | Native MangoWM C IPC |
| `lua:mpris` | Media playback bar, artwork, seek slider and player switcher | `playerctl` / `gdbus` |
| `lua:network` | Wi-Fi/Ethernet status, saved profiles and network scanner | `nmcli` |
| `lua:pomodoro` | Drift-free 25/5 Pomodoro timer | Pure Lua |
| `lua:power` | Session actions (Lock, Logout, Suspend, Reboot, Shutdown) + battery | `loginctl` / `systemctl` / sysfs |
| `lua:quickmenu` | Drop-down keybinding cheatsheet template | Pure Lua |

### Custom-IPC Lua widgets (5)

Event-driven widgets for non-MangoWM compositors (docs: [Custom IPC (Lua)](docs/guide/Custom-IPC-Lua.md)).

| Widget | Purpose | Supported compositors / tools |
|---|---|---|
| `lua:ipc_workspaces` | Workspace/tag indicators, cycling and picker | Hyprland, Sway, Niri, River |
| `lua:ipc_taskbar` | Active window title, count and clickable window switcher | Hyprland, Sway, Niri, River |
| `lua:ipc_layout` | Layout indicator and switcher | Hyprland, Sway, Niri, River |
| `lua:ipc_keyboard` | Keyboard layout indicator and switcher | Hyprland, Sway, Niri, River |
| `lua:ipc_tray` | Scriptable D-Bus / custom command tray widget | Any compositor (`gdbus` or custom hooks) |

## Compositor compatibility matrix

mbar renders panels, drop-downs, toasts and wallpapers over standard
`wlr-layer-shell`. When no MangoWM IPC socket is present, mbar runs cleanly in
generic `wlr-layer-shell` mode without polling or noisy warnings; pair it with
the `lua:ipc_*` widgets for workspaces, taskbar, layout and keyboard state.

| Feature | MangoWM | Sway | Hyprland | Niri | River |
|---|---|---|---|---|---|
| Multi-bar `wlr-layer-shell` & autohide | Native | Native | Native | Native | Native |
| SNI tray (`tray`) & notifications / toasts | Native | Native | Native | Native | Native |
| Wallpaper engine & drag-and-drop | Native | Native | Native | Native | Native |
| System & media widgets (`clock`, `sysmon`, `weather`, `caffeine`, `lua:audio`, `lua:mpris`, `lua:network`, `lua:power`) | Native | Native | Native | Native | Native |
| Workspaces / tags | Native (`taglist`) | `lua:ipc_workspaces` | `lua:ipc_workspaces` | `lua:ipc_workspaces` | `lua:ipc_workspaces` |
| Taskbar / window switcher | Native (`taskbar`) | `lua:ipc_taskbar` | `lua:ipc_taskbar` | `lua:ipc_taskbar` | `lua:ipc_taskbar` |
| Layout switcher | Native (`lua:layout`) | `lua:ipc_layout` | `lua:ipc_layout` | `lua:ipc_layout` | `lua:ipc_layout` |
| Keyboard layout | Native (`keyboard`) | `lua:ipc_keyboard` | `lua:ipc_keyboard` | `lua:ipc_keyboard` | `lua:ipc_keyboard` |

## What's new in 0.10.3

`v0.10.3` adds ready-to-use starter presets, surfaces configuration and Lua
reload failures as local notifications, and runs cleanly in generic
wlr-layer-shell mode on non-Mango compositors. Full notes live in
[CHANGELOG.md](CHANGELOG.md).

### Features

- **Starter config presets** — `minimal`, `telemetry` and `dual-monitor` are
  installed in `/usr/share/mbar/presets/` and validated by the test suite;
  copy one to `~/.config/mbar/config.toml` to start from a working layout.
- **Reload error notifications** — a failed `SIGHUP` reload pushes a local
  `Config reload failed` toast with the config path and error, and a failed
  Lua module reload pushes a deduplicated `Lua widget reload failed` toast,
  while the previous valid configuration stays active.
- **Generic wlr-layer-shell mode** — when no MangoWM IPC socket is found, mbar
  logs an info line instead of a warning, disables backend polling and watches,
  and keeps bars, tray, wallpaper and bundled `lua:ipc_*` widgets working on
  Sway, Hyprland, Niri and River.

### Fixes & housekeeping

- README widget overview, compositor compatibility matrix, presets and
  installation instructions expanded; guides and architecture updated for
  generic mode, presets and reload notifications.
- Tests: **C 1003** (including preset load/validate checks), core 108,
  bytebuf 100, **Lua 438**; warning-free and ASan/UBSan clean.

## What's new in 0.10.2

`v0.10.2` adds file drag-and-drop to the wallpaper engine and keeps regular
drop-downs open when the pointer leaves. Full notes live in
[CHANGELOG.md](CHANGELOG.md).

### Features

- **Wallpaper drag-and-drop** — drop image files from a file manager onto the
  desktop to import and display them. PNG/JPEG/WebP files are copied directly,
  other convertible formats are converted to PNG with `ffmpeg`, imports run in
  a background worker with unique atomic names, and unreadable files are
  ignored. While dragging, the wallpaper shows a blurred backdrop, scrim and a
  centered icon badge configured with `[wallpaper] drag-n-drop-icon` (also
  per-monitor, alias `drag_n_drop_icon`).
- **Drop-downs stay open** — click- and keyboard-opened drop-downs no longer
  auto-close when the pointer leaves; dismiss with `Esc`, clicking outside or
  selecting an action. Hover previews (taglist minimaps, taskbar
  `preview = "hover"`) still auto-close after `preview-autohide-delay`
  (`0` disables) and the taskbar opts in explicitly.

### Fixes & housekeeping

- Wallpaper drop workers validate files by magic bytes instead of decoding with
  GdkPixbuf/Cairo in the forked child, avoiding a deadlock in the multithreaded
  bar; decoding happens in the parent with the `ffmpeg` fallback.
- Wallpaper, Widgets, Widget Options and Architecture guides updated for
  drag-and-drop and drop-down behavior.
- Tests: **C 994** (including `drag-n-drop-icon` global/per-monitor config
  checks), core 108, bytebuf 100, **Lua 438**; warning-free and ASan/UBSan
  clean.

Older release notes (`0.10.1` and earlier): [GitHub Releases](https://github.com/Vanielsosu/mbar/releases).

## Install

Arch Linux:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Prebuilt packages on the [releases page](https://github.com/Vanielsosu/mbar/releases):
`mbar-0.10.3-1-x86_64.pkg.tar.zst`, `mbar_0.10.3_amd64.deb` and
`mbar-0.10.3-1.x86_64.rpm`. Manual build: `make && sudo make install PREFIX=/usr`.

Debian / Ubuntu, Fedora, dependencies and autostart are covered in
[Installation](docs/guide/Installation.md); maintainer package builds live in
[Development](docs/guide/Development.md#packaging).

## Run

```sh
mbar -c ~/.config/mbar/config.toml
```

Start it from your compositor's autostart list (e.g. MangoWM `exec-once`).
Reload configuration and Lua modules live with `killall -HUP mbar` (or via the
bar right-click menu); if `config.toml` or a reloaded Lua module contains an
error, mbar surfaces a toast notification with the file and line number while
keeping the previous valid configuration running.

### Starter config presets

A baseline config is installed at `/usr/share/mbar/config.toml` (source:
[config/config.toml](config/config.toml)), alongside three ready-to-use presets
in `/usr/share/mbar/presets/` (source: `config/presets/`):

| Preset | File | Layout |
|---|---|---|
| **Minimal** | [config/presets/minimal.toml](config/presets/minimal.toml) | Floating rounded top bar with `taglist`, `clock`, collapsible `tray` and `notifications` |
| **Power-User Telemetry** | [config/presets/telemetry.toml](config/presets/telemetry.toml) | Pill-grouped bar with `sysmon` sparklines, `lua:cpu_temp`, `lua:network`, `lua:audio`, `lua:mpris` and `lua:power` |
| **Dual-Monitor** | [config/presets/dual-monitor.toml](config/presets/dual-monitor.toml) | Full primary bar (`bar-1`) plus lean secondary bar (`bar-2`) |

Copy any preset to get started:

```sh
mkdir -p ~/.config/mbar
cp /usr/share/mbar/presets/telemetry.toml ~/.config/mbar/config.toml
```

Every option is documented in [Widget-Options](docs/guide/Widget-Options.md);
see [Configuration](docs/guide/Configuration.md) for sections, the panel menu,
`--log` diagnostics and `SIGHUP` live reload.

## Documentation

Full documentation lives in the **[wiki](https://github.com/Vanielsosu/mbar/wiki)**
(also as markdown in [docs/guide](docs/guide/README.md)). Internal module layout
and extraction notes: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

| Page | Contents |
|---|---|
| [Installation](docs/guide/Installation.md) | dependencies, building, CLI flags, autostart |
| [Configuration](docs/guide/Configuration.md) | config file, example config, `[general]`, `[bar-N]`, panel menu, colours, reload, logging |
| [Widgets](docs/guide/Widgets.md) | behaviour and interactions of every built-in widget |
| [Widgets and options](docs/guide/Widget-Options.md) | every option of the built-in and bundled Lua widgets |
| [Lua Widgets](docs/guide/Lua-Widgets.md) · [Bundled Lua](docs/guide/Bundled-Lua-Widgets.md) · [Custom IPC (Lua)](docs/guide/Custom-IPC-Lua.md) | module contract, `panel`/`mbar` API, 12 bundled + 5 custom-IPC Lua widgets |
| [Notifications](docs/guide/Notifications.md) · [Toasts](docs/guide/Toasts.md) | notification server, history, centre, popup toasts |
| [Tray](docs/guide/Tray.md) · [Wallpaper](docs/guide/Wallpaper.md) | SNI host, wallpaper engine |
| [Backends](docs/guide/Backends.md) · [Troubleshooting](docs/guide/Troubleshooting.md) | backend seam, common issues, debug logging |
| [Development](docs/guide/Development.md) · [Architecture](docs/ARCHITECTURE.md) · [Contributing](CONTRIBUTING.md) | tests, packaging, internal design, PR checklist |
| [Changelog](CHANGELOG.md) · [Credits](docs/guide/Credits.md) | release history, third-party code, dependencies and licenses |

## License

GPL-3.0-or-later. See [LICENSE](LICENSE). Bundled protocol files are MIT; the
runtime dependencies keep their own licenses (all GPL-compatible). Full audit:
[Credits](docs/guide/Credits.md).
