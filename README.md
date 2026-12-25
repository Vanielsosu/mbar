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

## What's new in 0.9.0

`v0.9.0` combines the post-`v0.8.4` performance waves with seven new feature
areas and a `[wallpaper.<MONITOR>]` validation fix. Full notes live in
[SPEC §12.21–§12.22](docs/SPEC.md).

### Features

- **Drag-to-reorder (taskbar & tray)** — drag window buttons in `taskbar` or
  icons in `tray` past a 6 px threshold to reorder them per widget for the
  current session, with grab/grabbing cursor shapes and a 2 px insertion bar.
- **Inline collapsible tray** — `[widget.tray]` adds `collapsible`,
  `collapsed`, `collapse_icon`, `expand_icon`, `toggle_position`, `pinned`
  (comma-separated substring list) and `hide_empty` so unpinned icons fold
  behind a toggle button.
- **Pill containers (`[pill-NAME]`)** — group multiple widgets (including
  `lua:<name>`) inside a rounded capsule with optional background fill,
  4-sided border, margins, padding, spacing and opacity controls.
- **Floating & rounded bars** — `[bar-N]` adds `round` (alias `radius`),
  `margin`, `margin_x`, `margin_y` and `border` (4-sided border following panel
  rounding); `exclusive` accounts for the outer edge margin and drop-downs
  offset cleanly from margined bars.
- **Native window previews** — `ext-image-copy-capture-v1` (toplevel handle
  via `ext-foreign-toplevel-list-v1` → output-crop → `grim` fallback) with a
  stale-while-revalidate LRU thumbnail cache (`16` entries / `8 MiB`).
- **Unified `clock` widget** — the separate `date` widget is removed; `clock`
  now defaults to `format = "%a %d %b %H:%M"` with `alt_format = "%H:%M:%S"`,
  `calendar = true`, `%%`-aware tick scheduling, `BTN_LEFT`-only toggling and
  month reset on close.
- **Notification sound alerts & DND** — `[notifications]` adds `sound`,
  `sound_low`, `sound_normal`, `sound_critical`, `sound_volume`,
  `sound_cooldown_ms`, `respect_sound_hints` and `sound_cmd`, with five bundled
  WAV presets (`sounds/`), detached `pw-play` → `paplay` → `aplay` playback,
  freedesktop sound hints and `"sound"` capability, Do Not Disturb toggle
  (right-click bell or header button, preserved across reloads) and in-place
  `SIGHUP` hot-reload.

### Performance waves & fixes

- **Direct MangoWM IPC** — compositor queries, actions and watches use
  MangoWM's `AF_UNIX` socket directly; `mmsg` is no longer spawned.
- **Async capture and tray** — non-blocking Reactor-driven capture (native
  Wayland or `grim` raw PPM pipe, no temp files, bounded timeouts) and async
  D-Bus tray metadata/icon probes.
- **Caching and memory** — positive/negative icon LRU caches, single-buffered
  SHM for static wallpapers, generation-tagged `Rgba` colour cache, shared
  sysmon/weather state and a table-driven config parser.
- **Lua performance** — shared `_util`/`_pactl` helpers, deduplicated
  `panel.watch` children, `panel.monitors()` / `panel.active_layout()` hooks
  and async network/MPRIS/audio refreshes.
- **Validation fix** — `[wallpaper.<MONITOR>]` overrides now validate
  explicitly set `effect`, `animation_ms`, `order` and `mode` keys during
  config load and `mbar -p`.
- **Tests** — C 932, core 100, bytebuf 100, Lua 290 (warning-free and
  ASan/UBSan clean).

Older release notes (`0.8.4` and earlier): [GitHub Releases](https://github.com/Vanielsosu/mbar/releases).

## Install

Arch Linux:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Prebuilt packages on the [releases page](https://github.com/Vanielsosu/mbar/releases):
`mbar-0.9.0-1-x86_64.pkg.tar.zst`, `mbar_0.9.0_amd64.deb` and
`mbar-0.9.0-1.x86_64.rpm`. Manual build: `make && sudo make install PREFIX=/usr`.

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
