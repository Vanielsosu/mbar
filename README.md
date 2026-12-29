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
`mbar-0.10.2-1-x86_64.pkg.tar.zst`, `mbar_0.10.2_amd64.deb` and
`mbar-0.10.2-1.x86_64.rpm`. Manual build: `make && sudo make install PREFIX=/usr`.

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
