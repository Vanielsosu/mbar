# mbar

![screenshot](docs/screenshot.png)

A lightweight Wayland status bar for [MangoWM](https://github.com/mangowm/mango),
written in C. Widget-based bars, several independent bars per output, a
StatusNotifierItem tray host, a built-in notification server with popup toasts,
a wallpaper engine and custom Lua widgets — with no GUI toolkit dependency
(cairo / pango / gdk-pixbuf / dbus).

> [!WARNING]
> **AI-assisted codebase:** Significant portions of mbar's code, tests and
> documentation were written with AI coding assistants. While the codebase is
> covered by automated C/Lua test suites and AddressSanitizer/UBSan checks,
> please review the code before deploying it in sensitive environments and
> report any bugs or edge cases you run into.

## What's new in 0.8.4

- **Transparency controls** — new `opacity` and `bg_opacity` options (global
  and per bar), `dropdown_opacity` / `dropdown_bg_opacity` for drop-downs,
  and shared per-widget `opacity` / `bg` / `radius` styling for built-in
  widgets. `bg_opacity = 0` makes the bar strip invisible while keeping
  widget pills readable.
- **Upright vertical bars** — `rotate = false` keeps vertical bar content
  upright; taskbar, tray, taglist and drop-down geometry follow the bar
  orientation.
- **Keyboard layout improvements** — MangoWM config reading follows
  `source` / `source_optional` includes and globs; click/scroll cycling uses
  MangoWM's 1-based layout index and scroll-down targets the previous layout.
- **Custom IPC Lua guide** — new [Custom IPC (Lua)](docs/guide/Custom-IPC-Lua.md)
  page with workspaces, taskbar, layout, keyboard and tray examples.
- **Review fixes** — clock ticks every second for `%S`/`%T`/`%X` formats;
  weather honours `unit = "F"`; notification history / `max_items` options are
  applied and body markup is stripped; caffeine survives config reload; output
  hotplug rebuilds bars; tray SNI signals resolve well-known names to unique
  owners and use per-item match paths; child processes reset inherited signal
  masks; capture no longer risks unreaped zombies; config validation messages
  fixed. D-Bus reply flushes no longer block the main loop, and the compact
  taskbar icon keeps its aspect ratio.
- **Tests** — C 688, core 100, bytebuf 100, Lua 213, all passing; sanitizer
  clean.

Older release notes: [GitHub Releases](https://github.com/Vanielsosu/mbar/releases).

## Unreleased since v0.8.4

`main` carries the performance wave after the `v0.8.4` tag. No new release has
been tagged yet, so the version strings and package metadata still read 0.8.4;
the full change list is in [SPEC §12.21](docs/SPEC.md).

- **Direct MangoWM IPC** — compositor queries, actions and watches use
  MangoWM's AF_UNIX socket directly; `mmsg` is no longer spawned.
- **Async capture and tray** — window previews stream raw PPM from `grim` over
  a Reactor pipe (no temp files, bounded timeouts); tray metadata and icon
  probes use async D-Bus calls.
- **Caching and memory** — positive/negative icon LRU caches, single-buffered
  SHM for static wallpapers, generation-tagged Rgba colour cache, shared
  sysmon/weather state and a table-driven config parser.
- **Lua performance** — shared `_util`/`_pactl` helpers, deduplicated
  `panel.watch` children, `panel.monitors()` / `panel.active_layout()` hooks
  and async network/MPRIS/audio refreshes.
- **Tests** — C 837, core 100, bytebuf 100, Lua 290, all passing; sanitizer
  clean.

## Install

Arch Linux:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Prebuilt packages on the [releases page](https://github.com/Vanielsosu/mbar/releases):
`mbar-0.8.4-1-x86_64.pkg.tar.zst`, `mbar_0.8.4_amd64.deb` and
`mbar-0.8.4-1.x86_64.rpm`. Manual build: `make && sudo make install PREFIX=/usr`.

Debian / Ubuntu, Fedora, dependencies and autostart are covered in
[Installation](docs/guide/Installation.md); maintainer package builds live in
[Development](docs/guide/Development.md#packaging).

## Run

```sh
mbar -c ~/.config/mbar/config.toml
```

Start it from MangoWM's `exec-once` list. A minimal example config is
installed at `/usr/share/mbar/config.toml` (source: [config/config.toml](config/config.toml));
every option is in [Widget-Options](docs/guide/Widget-Options.md). See
[Configuration](docs/guide/Configuration.md) for sections, the panel menu,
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
| [Lua Widgets](docs/guide/Lua-Widgets.md) · [Custom IPC (Lua)](docs/guide/Custom-IPC-Lua.md) | module contract, `panel`/`mbar` API, drop-downs, state bus, custom-IPC Lua widget examples |
| [Notifications](docs/guide/Notifications.md) · [Toasts](docs/guide/Toasts.md) | notification server, history, centre, popup toasts |
| [Tray](docs/guide/Tray.md) · [Wallpaper](docs/guide/Wallpaper.md) | SNI host, wallpaper engine |
| [Backends](docs/guide/Backends.md) · [Troubleshooting](docs/guide/Troubleshooting.md) | backend seam, common issues, debug logging |
| [Development](docs/guide/Development.md) · [Architecture](docs/ARCHITECTURE.md) | tests, packaging, internal design |
| [Credits](docs/guide/Credits.md) | third-party code, dependencies and licenses |

## License

GPL-3.0-or-later. See [LICENSE](LICENSE). Bundled protocol files are MIT; the
runtime dependencies keep their own licenses (all GPL-compatible). Full audit:
[Credits](docs/guide/Credits.md).
