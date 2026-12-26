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

## What's new in 0.10.0

`v0.10.0` is the drop-down overhaul: grouped cards, sliders, images, keyboard
input and a much deeper set of built-in controls. Full notes live in
[SPEC §12.23](docs/SPEC.md).

### Features

- **Grouped-card drop-downs everywhere** — clock, keyboard, tray,
  notifications, sysmon and the bundled Lua audio/microphone/MPRIS widgets now
  share rounded cards, section headers, per-row hover, scrollbars and modal
  chrome. New palette tokens (`@dd_bg`, `@card_bg`, `@card_border`,
  `@dd_header`, `@dd_text`, `@dd_text_dim`, `@dd_hover`, `@dd_track`,
  `@danger`, `@danger_bg`, `@warn`) follow light and dark themes and fall
  back to derived defaults.
- **Sysmon task manager** — the sysmon drop-down gains `Overview` and
  `Task Manager` tabs. Task Manager has a live search box, CPU/RAM/Name column
  sorting, comm grouping, one-second refresh, per-row kill with a 3-second
  confirmation (left click `SIGTERM`, right click `SIGKILL`), and lazy `/proc`
  scanning only while the tab is open. The overview now supports up to 256
  CPUs with automatic 1–4 column layout and a Sensors card.
- **Audio & microphone mixer** — `lua:audio` and `lua:audio_mic` replace their
  click rows with volume sliders (0–150 %, 100 % mark, warning above 100 %),
  per-application sliders with mute toggles and output-device routing, master
  mute buttons and device cards; `pactl subscribe` remains the update source.
- **MPRIS now playing** — `lua:mpris` shows artwork (local files or remote
  HTTP(S) with an on-disk LRU art cache), title/artist, a seek slider honouring
  `CanSeek`, Prev/Play-Pause/Next/Stop buttons and a player picker, refreshing
  while the media position advances.
- **Declarative Lua drop-down schema** — the dropdown model adds `type = "card"`
  groups, `type = "slider"`, `type = "image"` (path or URL, fallback icon,
  subtitle, 32–96 px), `type = "action_row"` buttons and per-row
  `value_text`/`active`/`muted`/`danger`/`disabled`/`on_mute`/`on_change`/
  `on_commit` fields, plus shared `dropdown_opacity` /
  `dropdown_bg_opacity` controls.
- **Packaging & CI** — `libxkbcommon` is now an explicit build/runtime
  dependency everywhere (Makefile pkg-config, PKGBUILD, deb/nfpm/RPM metadata,
  guides and GitHub Actions). Debian/Ubuntu CI and release builds gained the
  missing `libxkbcommon-dev`; Arch release builds gained `libxkbcommon`.

### Fixes & housekeeping

- Sysmon overview scrolls when all cards do not fit, and the task-manager
  process table is sampled lazily and released when the tab closes.
- Notification centre, tray menu, clock calendar and keyboard picker share the
  new card geometry and hover/active styling; compact menus keep their size.
- Tests: **C 932** (new palette-token resolution checks), core 100, bytebuf
  100, **Lua 302** (nested card/slider/image/action_row dropdown validation and
  the audio/MPRIS rewrites); warning-free and ASan/UBSan clean.

Older release notes (`0.9.0` and earlier): [GitHub Releases](https://github.com/Vanielsosu/mbar/releases).

## Install

Arch Linux:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Prebuilt packages on the [releases page](https://github.com/Vanielsosu/mbar/releases):
`mbar-0.10.0-1-x86_64.pkg.tar.zst`, `mbar_0.10.0_amd64.deb` and
`mbar-0.10.0-1.x86_64.rpm`. Manual build: `make && sudo make install PREFIX=/usr`.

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
