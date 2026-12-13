# mbar

![screenshot](docs/screenshot.png)

A lightweight Wayland status bar for [MangoWM](https://github.com/mangowm/mango),
written in C. Widget-based bars, several independent bars per output, a
StatusNotifierItem tray host, a built-in notification server with popup toasts,
a wallpaper engine and custom Lua widgets — with no GUI toolkit dependency
(cairo / pango / gdk-pixbuf / dbus).

## Features

- **Multiple bars** — any number of `[bar-N]` sections, each with its own
  output/monitor, position, height, layer, colours and widget set.
- **Widgets** — tag list (reads tags from the compositor over IPC, live watch
  streams, optional tag subsets), taskbar (icon / text / both, current or all
  monitors, click to focus), clock with calendar drop-down, date, weather,
  system monitor (CPU, RAM, GPU, VRAM, temperatures; per-core drop-down with
  optional columns), system tray, notification centre, and custom
  **Lua widgets** (`lua:<name>`).
- **Autohide** per bar, with a reveal sliver and exclusive-zone handling.
- **Wallpaper engine** — cycle a folder of images per monitor, with simple
  display-refresh-synced transitions; a single image is shown statically.
- **Notifications** — optional built-in `org.freedesktop.Notifications` server
  with configurable popup toasts (position, monitor, size, count) and a history
  drop-down. Disable it if you run dunst/mako/swaync.
- **TOML configuration**, no rebuild needed to rearrange the bar.

## Install (Arch Linux)

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Or build directly:

```sh
make
sudo make install PREFIX=/usr
```

## Run

```sh
mbar -c ~/.config/mbar/config.toml
```

Start it from the MangoWM `exec-once`/autostart list. A documented example
config is installed at `/usr/share/mbar/config.toml`.

## Documentation

Full documentation lives in the **[wiki](https://github.com/Vanielsosu/mbar/wiki)**
(also as markdown in [docs/guide](docs/guide/README.md)):
Installation, Configuration, Widgets, Lua widgets, Toasts, Notifications,
Tray, Wallpaper, Troubleshooting, Development.

## Dependencies

- build: `make`, `gcc`, `pkgconf`
- runtime: `wayland`, `cairo`, `pango`, `gdk-pixbuf2`, `dbus`, `lua`
- optional: `curl` (weather widget), `librsvg` (SVG icons and wallpapers)

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
