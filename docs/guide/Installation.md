# Installation

## Dependencies

**Build**

- `make`, `gcc`, `pkgconf`, `wayland-scanner` (usually pulled in by the Wayland
  development package: `wayland` on Arch, `libwayland-dev`/`libwayland-bin` on
  Debian/Ubuntu, `wayland-devel` on Fedora)
- development headers for: `wayland`, `cairo`, `pango`, `gdk-pixbuf2`, `xkbcommon`, `dbus`, `lua`

**Runtime**

- `wayland` (client and cursor libraries), `cairo`, `pango`, `gdk-pixbuf2`,
  `xkbcommon`, `dbus`, `lua`
- optional: `curl` for the weather widget, `librsvg` for SVG icons,
  `webp-pixbuf-loader` for WebP media/taskbar thumbnails, `grim` as a
  taskbar window-preview fallback (native `ext-image-copy-capture-v1` is used
  when supported), `pw-play` (PipeWire) / `paplay` (PulseAudio) / `aplay`
  (alsa-utils) for notification sound alerts, `pactl` (PulseAudio/PipeWire) for
  the bundled Lua audio widgets, `nmcli` for the NetworkManager Lua module,
  `playerctl` (or `gdbus`) for the MPRIS media module, `rofi` and `gtk-launch`
  for the launcher module, `loginctl` and `systemctl` for the power module
- a Wayland compositor with `wlr-layer-shell`: MangoWM gets native
  taglist/taskbar/layout/keyboard state over its IPC socket, while Sway,
  Hyprland, Niri and River work in generic mode using the bundled `lua:ipc_*`
  widgets; mbar also starts cleanly when no MangoWM IPC socket is present

See [Credits](Credits.md) for the licenses of mbar and of everything it uses.

## Arch Linux

From a git clone:

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

Or install the release package (`.pkg.tar.zst` from the releases page):

```sh
sudo pacman -U mbar-0.10.3-1-x86_64.pkg.tar.zst
```

The package installs `/usr/bin/mbar`, `/usr/share/mbar/config.toml`,
`/usr/share/mbar/modules/*.lua`, `/usr/share/mbar/icons/*.png` (default icon
set), `/usr/share/mbar/sounds/*.wav` (notification sound presets) and the
license. Starter configs are installed in `/usr/share/mbar/presets/`
(`minimal.toml`, `telemetry.toml`, `dual-monitor.toml`).

## Debian / Ubuntu

Install the release package:

```sh
sudo apt install ./mbar_0.10.3_amd64.deb
```

Or build from a checkout (the `debian/` directory is standard Debian
packaging):

```sh
sudo apt build-dep .
dpkg-buildpackage -b -uc -us
sudo apt install ../mbar_0.10.3_amd64.deb
```

## Fedora / RHEL / openSUSE

```sh
sudo dnf install ./mbar-0.10.3-1.x86_64.rpm
```

Or build from a checkout:

```sh
sudo dnf builddep rpm/mbar.spec
make rpm          # produces mbar-0.10.3-1.x86_64.rpm
```

## Manual build (any distribution)

```sh
make
sudo make install PREFIX=/usr
```

`make install` accepts `PREFIX` (default `/usr/local`) and `DESTDIR` and also
installs the default icon set to `/usr/share/mbar/icons/` and the built-in
notification WAV presets to `/usr/share/mbar/sounds/`, plus starter config
presets to `/usr/share/mbar/presets/`; `make uninstall` removes the files
again.

## Building packages

Maintainer package build targets (`make dist`, `make pkg`, `make deb`,
`make rpm`, `make packages`, and `nfpm`) are documented in
[Development](Development.md#packaging).

## Configuration

```sh
mkdir -p ~/.config/mbar
cp /usr/share/mbar/config.toml ~/.config/mbar/config.toml
$EDITOR ~/.config/mbar/config.toml
```

Alternatively start from a ready-to-use preset in `/usr/share/mbar/presets/`
(`minimal.toml`, `telemetry.toml` or `dual-monitor.toml`), copy it to
`~/.config/mbar/config.toml`, and edit from there.

Run it manually first:

```sh
mbar -c ~/.config/mbar/config.toml
```

### Command-line options

| Flag | Description |
|---|---|
| `-c PATH` | configuration file path (default: `$XDG_CONFIG_HOME/mbar/config.toml`, falling back to `~/.config/mbar/config.toml`) |
| `-p` | validate the configuration and exit (`0` if valid, non-zero on errors) |
| `--log FILE`, `--log=FILE` | append timestamped warnings, memory reports and cache stats to `FILE` (see [Configuration](Configuration.md#diagnostics-and-file-logging---log)) |
| `-v`, `--version` | print version and exit |
| `-h`, `--help` | print usage help and exit |

## Autostart in MangoWM

Add mbar to MangoWM's startup list (`exec-once` in the MangoWM TOML config):

```toml
[exec]
exec-once = ["mbar -c ~/.config/mbar/config.toml"]
```

Restart the compositor (or run the command once) and the bar appears on the
configured outputs. Use `mbar -p -c ...` in a terminal first if the bar does not
show up: config errors are printed there.
