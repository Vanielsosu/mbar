# Installation

## Dependencies

**Build**

- `make`, `gcc`, `pkgconf`
- development headers for: `wayland`, `cairo`, `pango`, `gdk-pixbuf2`, `dbus`, `lua`

On Arch Linux these come with the packages listed under runtime dependencies
plus `pkgconf`/`gcc`/`make` from `base-devel`.

**Runtime**

- `wayland`, `cairo`, `pango`, `gdk-pixbuf2`, `dbus`, `lua`
- optional: `curl` for the weather widget, `librsvg` for SVG icons and wallpapers
- a MangoWM session (mbar speaks MangoWM's IPC protocol)

## Arch Linux (makepkg)

```sh
git clone https://github.com/Vanielsosu/mbar.git
cd mbar
makepkg -si
```

The package installs:

- `/usr/bin/mbar`
- `/usr/share/mbar/config.toml` (documented example config)
- `/usr/share/mbar/modules/*.lua` (bundled Lua widget examples)
- `/usr/share/licenses/mbar/LICENSE`

## Manual build

```sh
make
sudo make install PREFIX=/usr
```

`make install` accepts `PREFIX` (default `/usr/local`) and `DESTDIR`.
`make uninstall` removes the installed files again.

## Pre-built release

Every release on the
[releases page](https://github.com/Vanielsosu/mbar/releases) ships a source
tarball and an Arch package (`.pkg.tar.zst`). Install the package with:

```sh
sudo pacman -U mbar-0.3.0-1-x86_64.pkg.tar.zst
```

## Configuration

```sh
mkdir -p ~/.config/mbar
cp /usr/share/mbar/config.toml ~/.config/mbar/config.toml
$EDITOR ~/.config/mbar/config.toml
```

Run it manually first:

```sh
mbar -c ~/.config/mbar/config.toml
```

Command line: `-c PATH` config file, `-p` validate config and exit, `-v`
version, `-h` help.

## Autostart in MangoWM

Add mbar to MangoWM's startup list (`exec-once` in the MangoWM TOML config, or
whatever your config uses):

```toml
[global]
# ...
[exec]
exec-once = ["mbar -c ~/.config/mbar/config.toml"]
```

Restart the compositor (or run the command once) and the bar appears on the
configured outputs. Use `mbar -p -c ...` in a terminal first if the bar does not
show up: config errors are printed there.
