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

## What's new in 0.10.1

`v0.10.1` is the interaction and runtime-control release: hover tooltips,
keyboard-navigable drop-downs, opt-in micro-animations and markup, the
`mbar --ctl` control socket, and targeted Lua hot-reload. Full notes live in
[CHANGELOG.md](CHANGELOG.md).

### Features

- **Bar hover tooltips** — tray, taskbar, sysmon, clock, weather, keyboard,
  caffeine and notifications show a hover overlay after
  `[general] tooltip_delay_ms` (default 400 ms; `0` disables), delegated
  through `pill-NAME` containers; Lua widgets can provide `M.tooltip(opts)`.
- **Universal drop-down keyboard navigation** — consistent
  `Up`/`Down`/`j`/`k`/`Tab`/`Shift+Tab`, `Enter`/`Space`, `Left`/`Right`, `m`
  mute, `/` search (sysmon Task Manager) and `Esc` across built-in and Lua
  drop-downs, with hover previews never stealing keyboard focus.
- **Opt-in micro-animations** — `[general] animations = true` and
  `animation_ms` (50–1000, default 150) animate bar hover pill fades,
  drop-down/tooltip fade-in, toast fade-in/out and autohide slides, with zero
  idle timers once settled.
- **Markup, progress bars and sparklines** — Lua widgets can opt into Pango
  markup (`markup = true`) and render inline progress bars/sparklines in
  `M.text()`, `type = "sparkline"` drop-down items, and
  `style = "text" | "bars" | "sparkline"` with Overview CPU/Memory sparklines
  for `[widget.sysmon]`.
- **Runtime control CLI (`mbar --ctl`)** — a Unix socket server
  (`--ctl-socket` / `$MBAR_CTL_SOCKET`) to query `status`, `reload` config,
  `reload-lua [name]`, `bar show|hide|toggle [output]`, `dnd on|off|toggle`,
  `publish <topic> [payload]` and `quit` from scripts or keybindings.
- **Targeted Lua hot-reload** — `[lua] hot_reload = true` (default) watches the
  Lua module directory with inotify (150 ms debounce) and reloads only the
  affected `lua:<name>` widgets in place; `reload-lua` triggers it on demand.
- **Bundled Lua async clean-up** — network, MPRIS, power, CPU temperature and
  the shared-IPC widgets share `_ipc.lua`/`_util.lua` coalesced refresh helpers
  and cached sysfs probes; docs are consolidated into
  [Bundled Lua Widgets](docs/guide/Bundled-Lua-Widgets.md).

### Fixes & housekeeping

- Drop-down blinking fixed: SHM resize buffers are retired once released by
  the compositor, geometry updates commit atomically, redraws coalesce on
  frame pacing, and Lua drop-down heights use a short shrink-hold debounce.
- Toplevel window previews now trim oversized pure-black/transparent edge
  padding (rotation-aware, capped to buffer-over-window excess) before
  downscaling, fixing Firefox CSD/subsurface captures with black bars or
  shadow margins.
- Wayland protocol sources are generated at build time with `wayland-scanner`
  into `src/generated/`; sysmon is split into `sysmon_store.c`/`sysmon_ui.c`;
  [CONTRIBUTING.md](CONTRIBUTING.md) documents the PR checklist.
- Tests: **C 993** (new config, easing, markup, ctl socket, art-cache and
  preview-padding checks), core 108, bytebuf 100, **Lua 438**; warning-free and
  ASan/UBSan clean.

Older release notes (`0.10.0` and earlier): [GitHub Releases](https://github.com/Vanielsosu/mbar/releases).

## Install

Arch Linux:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Prebuilt packages on the [releases page](https://github.com/Vanielsosu/mbar/releases):
`mbar-0.10.1-1-x86_64.pkg.tar.zst`, `mbar_0.10.1_amd64.deb` and
`mbar-0.10.1-1.x86_64.rpm`. Manual build: `make && sudo make install PREFIX=/usr`.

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
