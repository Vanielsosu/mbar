# mbar

![screenshot](docs/screenshot.png)

A lightweight Wayland status bar for [MangoWM](https://github.com/mangowm/mango),
written in C. Widget-based bars, several independent bars per output, a
StatusNotifierItem tray host, a built-in notification server with popup toasts,
a wallpaper engine and custom Lua widgets — with no GUI toolkit dependency
(cairo / pango / gdk-pixbuf / dbus).

## What's new in 0.8.2

- **Vertical bars** — set `position = "left"` or `"right"` on a bar, with an
  optional `width` (8..512 px). Content, input mapping, damage, autohide and
  drop-down placement all follow the bar's orientation; `height` remains the
  bar thickness when `width` is unset.
- **Workspace previews in the tag list** — `preview = "hover"` (or `true`,
  `"1"`, `"yes"`, `"hover-open"`) shows a mini map of each tag's workspace:
  monitor outline, window rectangles and icons, tiled/floating/focused
  distinction, and a minimized strip. Click a window to focus it. Tune the
  delay, width and auto-hide delay with the new `preview*` options.
- **Taskbar and tray** — hover previews switch immediately to the window under
  the cursor, `preview-autohide-delay` controls how long they linger, and
  minimized windows can be restored from the preview or with the middle click.
  Tray menus anchor to the clicked icon, skip hidden `dbusmenu` rows and resolve
  path-form SNI addresses (Steam).
- **Notifications** — `image-data` / `icon_data` icons decode correctly
  (RGBA, stride and premultiplied alpha), a replacement notification keeps its
  id, and a short `expire_timeout` is no longer cut further by history expiry.
  Icon caches are freed on replace/remove.
- **Lua and system reliability** — watch and async children run in their own
  process group and are terminated with the widget; widgets redraw only when
  their text, icon or colours actually change; `tick_ms = 0` disables periodic
  polling. The weather widget reads `curl` over a non-blocking pipe (no temp
  files), `cpu_temp` reads sysfs directly, and Reactor/Wayland/D-Bus lifecycle
  and leak fixes cover toasts, tray watchers, wallpapers and icon caches.
- **Documentation** — the wiki no longer repeats option tables or changelog
  history: [Widget-Options](docs/guide/Widget-Options.md) is the single option
  reference, and every page links to the authoritative section for a topic.
- **Tests** — the new geometry is covered by C unit tests, including vertical
  layout/hit-testing, autohide margins, drop-down placement and preview maps.

Older release notes: [GitHub Releases](https://github.com/Vanielsosu/mbar/releases).

## Install

Arch Linux:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Prebuilt packages on the [releases page](https://github.com/Vanielsosu/mbar/releases):
`mbar-0.8.2-1-x86_64.pkg.tar.zst`, `mbar_0.8.2_amd64.deb` and
`mbar-0.8.2-1.x86_64.rpm`. Manual build: `make && sudo make install PREFIX=/usr`.

Debian / Ubuntu, Fedora, dependencies, package builds and autostart are covered
in [Installation](docs/guide/Installation.md).

## Run

```sh
mbar -c ~/.config/mbar/config.toml
```

Start it from MangoWM's `exec-once` list. A documented example config is
installed at `/usr/share/mbar/config.toml`; see
[Configuration](docs/guide/Configuration.md) for options, `--log` diagnostics
and `SIGHUP` live reload.

## Documentation

Full documentation lives in the **[wiki](https://github.com/Vanielsosu/mbar/wiki)**
(also as markdown in [docs/guide](docs/guide/README.md)). Internal module layout
and extraction notes: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

| Page | Contents |
|---|---|
| [Installation](docs/guide/Installation.md) | dependencies, building, packaging, autostart |
| [Configuration](docs/guide/Configuration.md) | config file, `[general]`, `[bar-N]`, colours, reload, logging |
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
