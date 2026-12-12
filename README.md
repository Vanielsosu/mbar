# MangoWM Panel

![screenshot](docs/screenshot.png)

A lightweight Wayland status bar for [MangoWM](https://github.com/mangowm/mango),
written in C with Lua scripting support. It talks to MangoWM over its IPC socket
and renders a layer-shell surface, so it does not need any toolkit or runtime
beyond cairo/pango.

## Features

- **Tag bar** with `index` (numbers) and `dot` (font icons) modes, per-tag
  client-count badges, and occupied/active/urgent styling
- **Left click** a tag to switch to it, **right click** to toggle its visibility
- **Taskbar** listing windows of the active monitor, focused/urgent highlighted,
  click a window to focus it
- **Per-monitor configuration** via TOML sections
- **Timer-based auto-hide**: after `hide_delay_ms` of no pointer activity the
  bar stops reserving screen space and turns transparent; moving the pointer
  into the top edge reveals it again
- **Lua modules** for extensibility
- **Tray** area (placeholder for now)

## Building

```sh
make
sudo make install
```

`PREFIX` defaults to `/usr/local`. Dependencies:

- `wayland-client` (and its headers)
- `cairo`
- `pango` + `pangocairo`
- `lua` 5.3 (`lua5.3` pkg-config is preferred, plain `lua` is used as fallback)
- `wayland-scanner` — only needed to regenerate the layer-shell protocol
  sources, which are vendored under `src/`

`make install` puts the binary in `$(PREFIX)/bin/mangowm-panel` and the default
config/modules in `$(PREFIX)/share/mangowm-panel/`.

## Configuration

Copy `config/config.toml` to `~/.config/mangowm-panel/config.toml` and edit it.

```toml
[general]
position = "top"          # top or bottom
height = 32
background = "#201b14ff"  # #RGB, #RGBA, #RRGGBB or #RRGGBBAA
foreground = "#d4d4d4ff"
exclusive = true          # reserve screen space for the bar
margin_top = 0
margin_right = 0
margin_bottom = 0
margin_left = 0
autohide = false
hide_delay_ms = 300

[font]
primary = "JetBrainsMono Nerd Font"
icon = "JetBrainsMono Nerd Font"
size = 13

[tags]
count = 9
mode = "index"            # index or dot
active_bg = "#83e0f2ff"
# occupied_bg, empty_bg, urgent_bg, active_fg, occupied_fg, empty_fg,
# urgent_fg and show_count are also available

[taskbar]
enabled = true
active_bg = "#3a3a3aff"
inactive_bg = "#2a2a2aff"
max_width = 200

[tray]
enabled = true
```

Per-monitor overrides are supported and inherit the global values:

```toml
[monitor."DP-1"]
height = 36
tag_mode = "dot"

[monitor."DP-2"]
height = 28
taskbar = false
```

### Auto-hide

When `autohide` is enabled, the bar hides itself after `hide_delay_ms` without
pointer activity. While hidden it reserves no screen space and draws a fully
transparent surface; the layer surface keeps its input region, so moving the
pointer to the top edge of the screen reveals the bar again.

## Lua modules

Place `.lua` files in `~/.local/share/mangowm-panel/modules/`. They are loaded
in alphabetical order at startup and may use:

- `panel.dispatch(func, ...)` — call a MangoWM dispatch function
- `panel.query(cmd)` — run a one-shot IPC query and get the reply
- `panel.log(msg)` — print to stderr

See `modules/example.lua` for a starting point.

## Usage

```sh
mangowm-panel -c ~/.config/mangowm-panel/config.toml \
              -m ~/.local/share/mangowm-panel/modules
```

Options: `-c/--config FILE`, `-m/--modules DIR`, `-h/--help`. The panel finds
the compositor socket through `MANGO_INSTANCE_SIGNATURE` (set by MangoWM) and
falls back to the socket in `$XDG_RUNTIME_DIR`.

## Packaging

A `PKGBUILD` is included. Build the package with:

```sh
make pkg
```

This creates the release tarball, packages it in `.package/` (a separate
directory, because `makepkg` extracts sources into `./src` and that would
collide with this project's `src/` directory) and copies the resulting
`mangowm-panel-<version>-<rel>-<arch>.pkg.tar.zst` next to the Makefile.

The package installs `/usr/bin/mangowm-panel` plus the default config and Lua
modules under `/usr/share/mangowm-panel/`.

## License

MIT — see [LICENSE](LICENSE).
