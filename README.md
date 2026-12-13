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
  optional columns), system tray with app menus
  (`com.canonical.dbusmenu` — Steam, EasyEffects, Discord, ...), notification
  centre, and custom **Lua widgets** (`lua:<name>`).
- **Autohide** per bar — when hidden the bar is fully transparent; touch the
  screen edge to reveal it. Exclusive-zone handling included.
- **Theme-aware colours** — `[general] theme = "auto"` reads the GTK or Qt
  palette (or use `@bg` / `@fg` / `@sel` / ... tokens in any colour option).
- **Wallpaper engine** — cycle a folder of images per monitor, with simple
  display-refresh-synced transitions; a single image is shown statically.
- **Notifications** — optional built-in `org.freedesktop.Notifications` server
  with configurable popup toasts (position, monitor, size, count) and a history
  drop-down. Disable it if you run dunst/mako/swaync.
- **TOML configuration**, no rebuild needed to rearrange the bar.

## Install

Arch Linux — straight from a git clone:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

or install the release package: `sudo pacman -U mbar-0.3.1-1-x86_64.pkg.tar.zst`.

Debian / Ubuntu:

```sh
sudo apt install ./mbar_0.3.1_amd64.deb
# or build from a checkout:  sudo apt build-dep . && dpkg-buildpackage -b -uc -us
```

Fedora / RHEL:

```sh
sudo dnf install ./mbar-0.3.1-1.x86_64.rpm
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
