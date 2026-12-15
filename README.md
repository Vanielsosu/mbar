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
  hover pill behind interactive widgets (`hover`, `hover_bg`, `hover_radius`)
  and inner edge borders (`border_top`, `border_bottom`, `border_color`,
  `border_width`).
- **Event-driven updates** — tags, clients and keyboard layout arrive from the
  compositor's `watch all-monitors`, `watch all-clients` and `watch
  keyboardlayout` streams (polling is only the fallback when a stream is
  unavailable); the clock ticks on wall-clock minute boundaries.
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
  drop-down. Disable it if you run dunst/mako/swaync.
- **Lua scripting** — `lua:<name>` widgets can call shell commands
  (`panel.exec`), dispatch compositor commands and build interactive drop-down
  menus with per-item callbacks (clickable rows highlight on hover;
  `[widget.lua.<name>] hover_bg` changes the fill). Bundled examples include
  PulseAudio/PipeWire volume and microphone widgets, a NetworkManager
  status/connection picker built on `nmcli`, an MPRIS media widget
  (`mpris.lua`, `playerctl` or `gdbus`), an application launcher
  (`launcher.lua`, `rofi` by default) and a power/session menu (`power.lua`,
  with optional battery percentage).
- **Proper app icons** — taskbar/notification icons resolve through icon
  themes, `.desktop` entries and Steam library artwork (Steam games, Thunar,
  osu! and friends).
- **Custom icon files** — point `[general] icons-path` at a folder of PNG/SVG
  icons and pick them per element with `icon = "name"` (caffeine, keyboard,
  notifications, network, audio, media, launcher, power, taskbar fallback, ...).
  The bundled default set in [icons/](icons/) covers caffeine, keyboard, wifi,
  ethernet, offline, bell, volume, mute, mic, mic_mute, play, pause, launcher,
  power and a generic app fallback.
- **TOML configuration**, no rebuild needed to rearrange the bar.

## Install

Arch Linux — straight from a git clone:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

or install the release package: `sudo pacman -U mbar-0.6.0-1-x86_64.pkg.tar.zst`.

Debian / Ubuntu:

```sh
sudo apt install ./mbar_0.6.0_amd64.deb
# or build from a checkout:  sudo apt build-dep . && dpkg-buildpackage -b -uc -us
```

Fedora / RHEL:

```sh
sudo dnf install ./mbar-0.6.0-1.x86_64.rpm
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

## Documentation

Full documentation lives in the **[wiki](https://github.com/Vanielsosu/mbar/wiki)**
(also as markdown in [docs/guide](docs/guide/README.md)):
Installation, Configuration, Widgets, Lua widgets, Toasts, Notifications,
Tray, Wallpaper, Troubleshooting, Development. Internal module layout and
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
