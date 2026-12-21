# mbar

![screenshot](docs/screenshot.png)

A lightweight Wayland status bar for [MangoWM](https://github.com/mangowm/mango),
written in C. Widget-based bars, several independent bars per output, a
StatusNotifierItem tray host, a built-in notification server with popup toasts,
a wallpaper engine and custom Lua widgets — with no GUI toolkit dependency
(cairo / pango / gdk-pixbuf / dbus).

## What's new in 0.8.3

- **Panel menu and quick settings** — right-click unused bar space to open a
  menu with **Reload config**, a **Quick settings** submenu (autohide, colour
  theme, wallpaper, edit config, reload config & Lua), and your own entries
  from `[quick_menu] items` (`"Label = command"` or `"---"` for a separator).
  Commands run detached through `/bin/sh -c`.
- **Keyboard layout picker** — the keyboard widget now cycles layouts on left
  click or mouse wheel and opens a drop-down layout list on middle/right click.
  `[widget.keyboard] layouts` sets an explicit list; when empty the list is
  read from MangoWM's `xkb_rules_layout` / `xkb_rules_variant` in
  `mango_config` (auto-detected in `$XDG_CONFIG_HOME/mango/config.conf`).
- **Cursor shapes** — `wp_cursor_shape_v1` is used when the compositor offers
  it, with the existing `wl_cursor` themes as fallback.
- **Minimal example config** — the shipped [config/config.toml](config/config.toml)
  is now a short, copyable example: a top bar with tag list, taskbar, date,
  clock and tray, plus notification toasts. Every option stays documented in
  [Widget-Options](docs/guide/Widget-Options.md). Documentation and wiki pages
  were updated for the panel menu and keyboard layout picker.
- **Hardening and fixes** — state-bus unsubscribe-during-publish, deferred
  D-Bus glue teardown, tray item-id and SNI path/name validation, notification
  `image-data` checks, icon negative-cache eviction, input parsing guards in
  clock/weather/sysmon, Lua option coercion and watch/async cleanup, NetworkManager
  fields, audio module shell quoting and capture temp-file handling.
- **Tests** — C 648, core 100, bytebuf 100, Lua 213, all passing; sanitizer
  clean. New tests cover the quick-menu parser/diff, keyboard layout parsing
  and matching, and the example config.

Older release notes: [GitHub Releases](https://github.com/Vanielsosu/mbar/releases).

## Install

Arch Linux:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Prebuilt packages on the [releases page](https://github.com/Vanielsosu/mbar/releases):
`mbar-0.8.3-1-x86_64.pkg.tar.zst`, `mbar_0.8.3_amd64.deb` and
`mbar-0.8.3-1.x86_64.rpm`. Manual build: `make && sudo make install PREFIX=/usr`.

Debian / Ubuntu, Fedora, dependencies, package builds and autostart are covered
in [Installation](docs/guide/Installation.md).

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
| [Installation](docs/guide/Installation.md) | dependencies, building, packaging, autostart |
| [Configuration](docs/guide/Configuration.md) | config file, example config, `[general]`, `[bar-N]`, panel menu, colours, reload, logging |
| [Widgets](docs/guide/Widgets.md) | behaviour and interactions of every built-in widget |
| [Widgets and options](docs/guide/Widget-Options.md) | every option of the built-in and bundled Lua widgets |
| [Lua Widgets](docs/guide/Lua-Widgets.md) | module contract, `panel`/`mbar` API, drop-downs, state bus |
| [Toasts](docs/guide/Toasts.md) · [Notifications](docs/guide/Notifications.md) | popups, server, history, notification centre |
| [Tray](docs/guide/Tray.md) · [Wallpaper](docs/guide/Wallpaper.md) | SNI host, wallpaper engine |
| [Backends](docs/guide/Backends.md) · [Architecture](docs/ARCHITECTURE.md) | backend seam and internal design |
| [Troubleshooting](docs/guide/Troubleshooting.md) · [Development](docs/guide/Development.md) | common issues, tests, packaging |
| [Credits](docs/guide/Credits.md) | third-party code, dependencies and licenses |

## License

GPL-3.0-or-later. See [LICENSE](LICENSE). Bundled protocol files are MIT; the
runtime dependencies keep their own licenses (all GPL-compatible). Full audit:
[Credits](docs/guide/Credits.md).
