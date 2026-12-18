# mbar

![screenshot](docs/screenshot.png)

A lightweight Wayland status bar for [MangoWM](https://github.com/mangowm/mango),
written in C. Widget-based bars, several independent bars per output, a
StatusNotifierItem tray host, a built-in notification server with popup toasts,
a wallpaper engine and custom Lua widgets — with no GUI toolkit dependency
(cairo / pango / gdk-pixbuf / dbus).

## Features

- **Multiple bars** — any number of `[bar-N]` sections, each with its own
  output/monitor, position, height, layer, colours and widget set. Optional
  hover pill behind interactive widgets (`hover`, `hover_bg`, `hover_radius`,
  inset with `hover_margin_x` / `hover_margin_y`), active pill insets
  (`pill_margin_x` / `pill_margin_y`, overridable per widget for taglist,
  taskbar and caffeine) and inner edge borders (`border_top`, `border_bottom`,
  `border_color`, `border_width`).
- **Event-driven updates** — tags, clients and keyboard layout arrive from the
  compositor's `watch all-monitors`, `watch all-clients` and `watch
  keyboardlayout` streams; Lua widgets can register `panel.watch(cmd, callback)`
  helper watches (audio `pactl subscribe`, network `nmcli monitor`, MPRIS
  `playerctl -F status`). Polling is only the fallback when a stream is
  unavailable; the clock ticks on wall-clock minute boundaries. A topic-based
  StateBus fans state changes out to only the widgets subscribed to each topic,
  and the bar commits only the dirty regions as partial damage instead of
  repainting the whole strip.
- **Single event loop** — the Reactor (`src/core/reactor.c`) watches Wayland
  and compositor event streams, D-Bus traffic, timers (`timerfd` + min-heap)
  and signals (`signalfd`) in one `poll()`; there are no fixed 250 ms wakeups.
- **Widgets** — tag list (live watch streams, optional tag subsets, hover
  highlighting, optional `underline` / `border` on the active tag), taskbar
  (icon / text / both; four client filters — `monitor`, `all`, `visible`,
  `visible-on-display` — click to focus, middle-click to minimise, right-click
  for a live preview with Close/Hide — or `preview = "hover"` to open it
  without clicking; icons scaled to `icon_size` 8..64 and centred; optional
  `underline` on the focused window),
  clock with calendar drop-down, date, weather,
  system monitor (CPU, RAM, GPU, VRAM, temperatures; per-core drop-down with
  optional columns), keyboard layout indicator, system tray with app menus
  (`com.canonical.dbusmenu` — Steam, EasyEffects, Discord, ...; icons scaled,
  premultiplied and centred, hovered item highlighted), notification centre,
  and custom **Lua widgets** (`lua:<name>`).
- **Autohide** per bar — when hidden the bar is fully transparent; touch the
  screen edge to reveal it. It stays visible while a drop-down is open or the
  pointer is in it. Exclusive-zone handling included.
- **Theme-aware colours** — `[general] theme = "auto"` reads the GTK or Qt
  palette (or use `@bg` / `@fg` / `@sel` / ... tokens in any colour option).
- **Wallpaper engine** — cycle a folder of images per monitor, with simple
  display-refresh-synced transitions; a single image is shown statically.
- **Notifications** — optional built-in `org.freedesktop.Notifications` server
  with configurable popup toasts (position, monitor, size, count) and a history
  drop-down. Toasts show the notification icon at 32 px (raw `image-data`
  avatars clipped to a circle); notification-centre rows show 28 px avatars with
  a two-line body preview. Disable it if you run dunst/mako/swaync.
- **Lua scripting** — `lua:<name>` widgets can call shell commands
  (`panel.exec`, non-blocking `panel.exec_async(cmd, callback)` for slow
  commands), watch helper commands for events (`panel.watch(cmd, callback)`),
  publish/subscribe custom state across modules (`mbar.publish(topic, payload)`,
  `mbar.subscribe(topic, fn)` — e.g. workspace lists imported from
  `hyprctl`/`swaymsg`; built-in topic names also notify the C bar), dispatch
  compositor commands and build interactive drop-down menus with per-item
  callbacks (clickable rows highlight on hover; `[widget.lua.<name>] hover_bg`
  changes the fill). Each widget module runs in its own environment with
  `panel`/`mbar` bound to that widget; drop-down rows are unlimited (the old
  32-row cap is gone). `M.text(opts)` may return
  `{ text=..., fg=..., bg=... }` for per-state colours and a rounded background
  pill (`bg_radius`, `bg_margin_x`, `bg_margin_y`). Bundled examples include
  PulseAudio/PipeWire volume and microphone widgets (scroll ±5%, event-driven),
  a NetworkManager status/connection picker built on `nmcli` (event-driven), an
  MPRIS media widget (`mpris.lua`, `playerctl` or `gdbus`, active-player
  selection, event-driven), an application launcher (`launcher.lua`, `cmd` >
  `launcher`/`launcher_args` > `rofi`), a per-tag MangoWM layout switcher
  (`layout.lua`, `setlayout` via click/scroll/drop-down, `watch all-monitors`)
  and a power/session menu (`power.lua`, with optional battery percentage).
  Each bundled module has its own wiki page.
- **Recovery & live reload** — a Lua module that errors shows a `!<name>`
  placeholder and retries with exponential backoff (1 s → 30 s), reloading the
  file from disk each time, so fixing the module recovers the widget without a
  restart. `kill -HUP "$(pidof mbar)"` reloads the config file and all Lua
  modules in place with a diff-based transaction: invalid configs keep the
  running one, notification history and the compositor connection survive, and
  toast/wallpaper options are reloaded from the new config.
- **Compositor backend seam** — all compositor access goes through a
  `CompositorBackend` vtable (`src/platform/backend.h`); MangoWM IPC
  (`src/platform/mango_ipc.c`) is the first implementation, so a new backend
  only has to fill the hooks (queries, dispatch, watch streams, parsers).
- **Dynamic limits** — bar widget lists, the Lua widget registry, Lua
  subscriptions and drop-down rows, watch/`exec_async` children, polled file
  descriptors, monitor/client arrays and config widget-type options all grow on
  demand; no fixed 16-widget-per-side, 32-widget, 32-row, 8-watch or
  `MAX_BARS` caps.
- **Diagnostics** — `mbar --log FILE` appends timestamped `[WARN]`, `[INFO]`
  and `[MEM]` lines: startup/shutdown, a memory report every 30 minutes and on
  `SIGUSR1`, plus icon-cache and Lua heap counts; the file rotates to `FILE.1`
  at 2 MiB.
- **Proper app icons** — taskbar/notification icons resolve through icon
  themes, `.desktop` entries and Steam library artwork (Steam games, Thunar,
  osu! and friends).
- **Custom icon files** — point `[general] icons-path` at a folder of PNG/SVG
  icons and pick them per element with `icon = "name"` (caffeine, keyboard,
  notifications, network, audio, media, launcher, power, taskbar fallback, ...).
  The bundled default set in [icons/](icons/) covers caffeine, keyboard, wifi,
  ethernet, offline, bell, volume, mute, mic, mic_mute, play, pause, launcher,
  layout, layout-{tile,scroller,monocle,grid,deck,dwindle,fair}, power and a
  generic app fallback.
- **TOML configuration**, no rebuild needed to rearrange the bar.

## What's new in 0.8.1

- **CI builds on Ubuntu 24.04 (Pango 1.52, GCC 13)** — `PANGO_WRAP_NONE`
  (new in Pango 1.56) is guarded and older Pango uses `PANGO_WRAP_WORD_CHAR`
  for single-line ellipsized labels; three `-Wformat-truncation` warnings in
  the clock, date and keyboard widgets are fixed. Both the normal and the
  ASan/UBSan CI jobs are warning-free.
- **SVG icon tests on minimal systems** — CI installs `librsvg2-common` so
  `gdk-pixbuf` can load SVG test icons; the `.deb` suggests and `.rpm`
  recommends `librsvg`/`librsvg2` for SVG icons and wallpapers.
- **Automated release pipeline verified** — the tag-triggered Release
  workflow runs end-to-end on `v0.8.1`: source tarball, `.deb`, `.rpm`, Arch
  package and `SHA256SUMS`.
- No behaviour changes; test counts stay at C 271, core 100, bytebuf 100,
  Lua 203.

## What's new in 0.8.0

- **Reactor event loop** — one `poll()` drives Wayland, compositor watches,
  D-Bus (libdbus watch/timeout glue), timers, `signalfd` signals and Lua child
  processes; timers fire at their deadline instead of a fixed tick.
- **StateBus and selective redraw** — compositor state is published on topics
  (`monitors`, `clients`, `keyboard`, `tray`, `notify`, `theme`, `config`);
  widgets subscribe to the topics they care about, mark only their dirty region,
  and the bar commits partial damage. Layout, autohide and drop-down logic moved
  into pure, headless-testable modules.
- **Transactional config and diff-based SIGHUP** — config is arena-backed and
  parsed transactionally (invalid reloads keep the current config); services
  keep their own config state; notifications enable/disable, toast and wallpaper
  are reloaded in place, and Lua modules are rebuilt in fresh environments.
- **Scriptable Lua StateBus and per-widget contexts** — every widget module has
  its own environment with `panel`/`mbar` bound to it; modules can
  `mbar.subscribe(topic, fn)` / `mbar.publish(topic, payload)` for custom data
  (workspaces from `hyprctl`/`swaymsg`) or built-in topics. Drop-down rows are
  unified and grow dynamically; `exec_async` output uses a heap `ByteBuf`
  (still capped at 64 KiB).
- **Static archives and backend seam** — the build splits into
  `libmbar_core.a`, `libmbar_gfx.a`, `libmbar_wayland.a` and
  `libmbar_services.a`; all compositor access goes through
  `CompositorBackend` (`src/platform/backend.h`), with MangoWM IPC
  (`src/platform/mango_ipc.c`) as the first backend.
- **Scroll direction normalized** — Wayland's positive-down wheel axis is
  converted to the documented `delta > 0 = scroll up` convention, so scrolling
  down now lowers volume (audio/audio_mic) and cycles backward (layout/mpris).
- **More dynamic limits** — monitor/client arrays, config widget types/options,
  Lua subscriptions and drop-down rows, `exec_async` jobs; no `MAX_BARS` or
  fixed monitor/client caps.
- **Tests** — C 271 passed, `core_selftest` 100 checks, `bytebuf_selftest`
  100 checks, Lua 203 passed; `make SANITIZE=1 test` clean; a warning-free
  normal build.
- **Docs** — [Architecture](docs/ARCHITECTURE.md) rewritten for 0.8.0;
  Lua and backend guides cover the new environment model and
  `CompositorBackend` seam; the wiki pages are mirrored.

## What's new in 0.7.0

- **Dynamic Lua styling** — `M.text(opts)` can return
  `{ text=..., fg=..., bg=... }` to colour a widget per state and draw a rounded
  background pill (`bg_radius`, `bg_margin_x`, `bg_margin_y` options).
- **Recoverable Lua errors** — syntax/runtime errors show `!<name>` and retry
  with exponential backoff (1 s, 2 s, 4 s, 8 s, 16 s, then 30 s), reloading the
  module from disk on each retry and resuming on success.
- **Live reload** — `SIGHUP` re-reads `config.toml` and all Lua modules in
  place (bars recreated; compositor state, tray, notifications and wallpaper
  kept); invalid new configs are rejected with the old config left running.
- **Dynamic capacities** — no fixed widget-per-side, bar-widget, Lua widget or
  per-widget watch limits; poll fds, child arrays and tray items grow on demand.
- **Cleaner architecture** — Lua child-process plumbing moved to
  `src/lua_children.c`; tray/metadata/icon resolution moved to
  `src/tray_icon.c`; shared internals in `lua_widget_internal.h` /
  `tray_internal.h`.
- **Backend scope** — new [Backends](docs/guide/Backends.md) page documents the
  MangoWM IPC backend and why Wayland-standard `ext-workspace-v1` /
  `zwlr_foreign_toplevel_management_v1` backends are not shipped in 0.7.0
  (plus the mapping and steps to add them).
- **CI** — GitHub Actions workflows build and test on every push/PR and run an
  ASan/UBSan test build (`make SANITIZE=1`); tag pushes `v*` build the tarball,
  `.deb`, `.rpm`, Arch package and `SHA256SUMS` and publish a GitHub Release.
- **Docs** — Lua widget guide covers styling/recovery/watch limits, the
  configuration guide covers SIGHUP reload, and every guide page is mirrored in
  the wiki.

## What's new in 0.6.1

- **Event-driven Lua widgets** — `panel.watch(cmd, callback)` runs a helper
  command and refreshes the widget on every stdout line (max 8 watches per
  widget, respawn 2 s after exit; polling `tick_ms` stays as fallback).
  `audio.lua` / `audio_mic.lua` watch `pactl subscribe`, `network.lua` watches
  `nmcli monitor`, `mpris.lua` watches `playerctl -F status`.
- **Audio scroll** — the mouse wheel over the audio widgets changes the default
  sink/source volume by ±5%.
- **MPRIS active player** — with several players on the bus the best active one
  is shown (Playing > Paused; the preferred `player` or the player chosen from
  the drop-down wins when it is Playing).
- **Launcher precedence** — `cmd` > `launcher` with optional `launcher_args` >
  `rofi -show drun`; e.g. `launcher = "tablonch"`.
- **Notification/toast polish** — toasts draw the notification icon at 32 px
  (circular `image-data` avatars); the notification centre shows 28 px avatars
  and wraps the body to two lines.
- **Pill and hover margins** — `hover_margin_x`/`hover_margin_y` shrink the
  hover pill; `pill_margin_x`/`pill_margin_y` inset active pills bar-wide, with
  per-widget overrides for taglist, taskbar and caffeine.
- **`--log` diagnostics** — `mbar --log FILE` (or `--log=FILE`) writes
  timestamped warnings, info and memory reports (every 30 min, on `SIGUSR1`,
  and at shutdown), with a cache line (icon count + Lua memory) and 2 MiB
  rotation to `FILE.1`.
- **Docs** — every bundled Lua module has a wiki page; wiki and guide pages
  cover the new APIs and options.

## Install

Arch Linux — straight from a git clone:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

or install the release package: `sudo pacman -U mbar-0.8.1-1-x86_64.pkg.tar.zst`.

Debian / Ubuntu:

```sh
sudo apt install ./mbar_0.8.1_amd64.deb
# or build from a checkout:  sudo apt build-dep . && dpkg-buildpackage -b -uc -us
```

Fedora / RHEL:

```sh
sudo dnf install ./mbar-0.8.1-1.x86_64.rpm
# or build from a checkout:  sudo dnf builddep mbar.spec && rpmbuild -bb rpm/mbar.spec
```

Manual build (any distribution):

```sh
make
sudo make install PREFIX=/usr
```

Build packages yourself: `make pkg` (Arch), `make deb`, `make rpm`, or all at
once with `make packages`. Without dpkg/rpmbuild you can also use
`nfpm package -f packaging/nfpm.yaml -p deb` / `-p rpm`.

Run the test suite with `make test`: C unit tests cover the config parser, IPC
JSON parsing and the colour/clock helpers, and Lua tests exercise every bundled
module offline against stubbed shell output.

## Run

```sh
mbar -c ~/.config/mbar/config.toml
```

Start it from the MangoWM `exec-once`/autostart list. A documented example
config is installed at `/usr/share/mbar/config.toml`.

For diagnostics, pass a log file:

```sh
mbar -c ~/.config/mbar/config.toml --log ~/.cache/mbar.log
```

`--log FILE` (or `--log=FILE`) appends timestamped `[WARN]`, `[INFO]` and
`[MEM]` lines — warnings, a startup line, memory reports every 30 minutes, on
`SIGUSR1` and at shutdown, plus an icon-cache/Lua-memory line — and rotates
the file to `FILE.1` at 2 MiB. Warnings keep going to stderr as well.

## Documentation

Full documentation lives in the **[wiki](https://github.com/Vanielsosu/mbar/wiki)**
(also as markdown in [docs/guide](docs/guide/README.md)):
Installation, Configuration, Widgets, Lua widgets, Toasts, Notifications,
Tray, Wallpaper, Backends, Troubleshooting, Development. Internal module layout and
extraction notes: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Dependencies

- build: `make`, `gcc`, `pkgconf`
- runtime: `wayland`, `cairo`, `pango`, `gdk-pixbuf2`, `dbus`, `lua`
- optional: `curl` (weather widget), `librsvg` (SVG icons and wallpapers),
  `grim` (window previews in the taskbar drop-down), `pactl` (audio Lua
  examples), `nmcli` (NetworkManager Lua module), `playerctl` or `gdbus`
  (MPRIS media widget), `rofi` and `gtk-launch` (launcher widget),
  `loginctl` and `systemctl` (power/session widget)

## Credits

mbar would not exist without these projects — see
[docs/guide/Credits.md](docs/guide/Credits.md) for the full list and licenses:

- **Drew DeVault and the wlroots contributors** — the
  [wlr-layer-shell-unstable-v1](protocols/wlr-layer-shell-unstable-v1.xml)
  protocol (MIT), which makes the bar a real Wayland layer surface.
- **Samsung Electronics and wayland-protocols contributors** — the
  [idle-inhibit-unstable-v1](protocols/idle-inhibit-unstable-v1.xml) protocol
  (MIT), used by the caffeine widget.
- **MangoWM** ([mangowm/mango](https://github.com/mangowm/mango)) — the
  compositor mbar is built for, including its IPC protocol and the inspiration
  for the original status bar.
- **Wayland, cairo, pango, gdk-pixbuf, D-Bus and Lua** — the libraries that do
  the actual drawing, IPC and scripting.
- **Default icon set** — the PNG icons in [icons/](icons/) were generated
  locally with Qwen-Image-2.1 as original work for this project; no third-party
  icon assets are bundled.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE). Bundled protocol files are MIT; the
runtime dependencies keep their own licenses (all compatible with the GPL).
Full audit: [docs/guide/Credits.md](docs/guide/Credits.md).
