# MangoWM Panel

![screenshot](docs/screenshot.png)

A lightweight Wayland status bar for [MangoWM](https://github.com/mangowm/mango),
written in C. It talks to MangoWM over its IPC socket and renders layer-shell
surfaces, so it needs no toolkit or runtime beyond cairo/pango/gdk-pixbuf/dbus.

## Features

- **Widget-based layout** — every bar is a list of widgets in three sections:
  `left`, `center`, `right`
- **Multiple bars** — any number of `[bar-N]` sections, each with its own output,
  position, height, layer, colours and widget set (`output = ""` / `"all"` means
  every monitor)
- **Tag list** — reads tag count, active/urgent state and client counts from the
  compositor (`get all-monitors` plus live watch streams), so no `count` setting
  is needed. Left click switches a tag (`view,<mask>`), right click toggles its
  visibility (`toggleview,<mask>`), mouse wheel cycles to the previous/next tag.
  `index` and `dot` display modes, optional client-count badges, and an optional
  subset of tags (`tags = "1,2,5"`) when only a few are wanted.
- **Taskbar** — windows of the current monitor (or every monitor with
  `clients = "all"`); icon + text, icons only or text only; click a button to
  focus the window (focuses the monitor first when the window lives on another
  output); focused/urgent highlighting; automatic `application-x-executable`
  fallback icon.
- **Clock** — configurable `strftime` format; click opens a month calendar
  drop-down.
- **Date** — `strftime` format; click opens the same month calendar as the clock.
- **Weather** — temperature + conditions from `wttr.in` (or any compatible JSON
  endpoint) fetched in the background, refreshed at an interval.
- **SYSmon** — CPU load, RAM usage, GPU load, VRAM usage and temperature
  (hwmon/amdgpu/k10temp). Click opens a drop-down with per-core CPU load, laid
  out in multiple columns for CPUs with many threads (`dd_columns`, automatic
  by default).
- **System tray** — StatusNotifierItem host (implements
  `org.kde.StatusNotifierWatcher`, or observes an existing watcher); left click
  activates the item, right click opens its menu.
- **Notifications** — implements `org.freedesktop.Notifications` itself
  (optional — disable it if you use dunst/mako/swaync): new notifications are
  shown as transient popups in the top-right corner (left click dismisses,
  right click hides the popup only), and the bell widget keeps the history in a
  drop-down; click an entry to dismiss it, "Clear all" empties it.
- **Wallpaper engine** — cycles a folder of images on full-screen background
  layer surfaces, animated (fade/slide/wipe) in sync with the compositor's frame
  callbacks, per-monitor configuration. A folder with a single image is shown
  statically with no animation.
- **Auto-hide** — per bar; hides after `hide_delay_ms` without pointer activity,
  releases its exclusive zone and reveals again when the pointer reaches the
  bar edge.
- **Instant updates** — the panel subscribes to mango's `watch all-monitors` /
  `watch all-clients` IPC streams and only redraws when state actually changes,
  which keeps CPU use low and makes tags/taskbar react immediately.

## Building

```sh
make
sudo make install
```

`PREFIX` defaults to `/usr/local`. Dependencies (Arch package names in brackets):

- `wayland-client` (wayland)
- `cairo` (cairo)
- `pango` + `pangocairo` (pango)
- `gdk-pixbuf-2.0` (gdk-pixbuf2) — wallpaper and icon decoding
- `dbus-1` (dbus) — system tray and notifications
- `lua5.3` (lua) — custom Lua widgets (`lua:<name>` bar entries)
- `wayland-scanner` — only needed to regenerate the layer-shell protocol sources,
  which are vendored under `src/`

Optional runtime dependencies: `curl` (weather widget), `librsvg` (SVG icons and
wallpapers through gdk-pixbuf).

`make install` puts the binary in `$(PREFIX)/bin/mangowm-panel`, the example
config in `$(PREFIX)/share/mangowm-panel/config.toml` and the bundled widget
modules in `$(PREFIX)/share/mangowm-panel/modules/`.

## Running

```sh
mangowm-panel -c ~/.config/mangowm-panel/config.toml
```

Options: `-c/--config FILE` (default `$XDG_CONFIG_HOME/mangowm-panel/config.toml`),
`-p/--print-config` (validate the config and exit), `-v/--version`, `-h/--help`.
The panel finds the compositor socket through `MANGO_INSTANCE_SIGNATURE` (set by
MangoWM) and falls back to the socket in `$XDG_RUNTIME_DIR`.

## Configuration

Copy `config/config.toml` to `~/.config/mangowm-panel/config.toml` and edit it.

```toml
[general]
font = "JetBrainsMono Nerd Font 12"
font_icon = "Symbols Nerd Font 12"
refresh_interval_ms = 1000
autohide = false            # default for bars without their own setting
hide_delay_ms = 600

[bar-1]
output = ""                 # "" or "all" = every monitor, or e.g. "DP-1"
position = "top"            # top | bottom
height = 32
layer = "top"               # background | bottom | top | overlay
left = ["taglist"]
center = ["taskbar"]
right = ["clock", "date", "sysmon", "tray", "notifications"]
background = "#201b14e6"    # #RGB, #RGBA, #RRGGBB or #RRGGBBAA
padding = 8
spacing = 6
exclusive = true

[bar-2]                     # second bar, its own widgets/monitor
output = "DP-2"
position = "bottom"
height = 24
left = ["taglist"]
right = ["date"]
```

Widget options live in `[widget.<name>]` sections; each bar's widget instances
share them:

```toml
[widget.taglist]
mode = "index"              # index | dot
tags = ""                   # "" = all tags; "1,2,5" = only these; "5" = first 5
show_count = true
tag_width = 26
spacing = 2
radius = 4
active_bg = "#83e0f2ff"
active_fg = "#201b14ff"
occupied_bg = "#3a3a3aff"
empty_bg = "#2a2a2aff"
urgent_bg = "#ad401fff"

[widget.taskbar]
clients = "monitor"         # monitor | all = show windows of every output
show = "both"               # both | icon | text
icon_size = 16
max_width = 220
padding = 6
spacing = 4
radius = 4
bg = "#3a3a3aff"
active_bg = "#4a4a4aff"

[widget.clock]
format = "%H:%M"
padding = 10

[widget.date]
format = "%a %d %b"
padding = 10

[widget.weather]
url = "https://wttr.in/?format=j1"
interval_sec = 900
padding = 10

[widget.sysmon]
show = "cpu,ram,gpu,vram,temp"
dd_columns = 0              # 0 = automatic, 1..4 = fixed per-core columns
padding = 10
label_cpu = "C"
label_ram = "M"
label_gpu = "G"
label_vram = "V"
label_temp = "T"

[widget.notifications]
max_items = 10
icon = "bell"
padding = 6

[widget.tray]
icon_size = 16
spacing = 4
```

### Wallpaper

```toml
[wallpaper]
enabled = true
folder = "~/Pictures/Wallpapers"
interval_sec = 300          # 0 = never cycle
effect = "fade"             # fade | slide-left | slide-up | wipe | none
animation_ms = 800
order = "shuffle"           # shuffle | sequential
mode = "fill"               # fill | fit | stretch

[wallpaper.DP-2]            # per-monitor override
enabled = false
```

Background surfaces are placed on the `background` layer below all windows. A
folder with a single image is displayed statically (no timer, no animation).
Animations are advanced by compositor frame callbacks, so they run at the
display's refresh rate.

### Notifications and tray

New notifications appear as transient popups (top-right, overlay layer) for the
requested timeout and stay in the notification-center history afterwards;
left-clicking a popup dismisses the notification, right-clicking only hides the
popup. `[notifications] enabled = false` disables the built-in notification server and
shows a muted bell and no unread count — use this when another daemon
(dunst, mako, swaync, ...) owns `org.freedesktop.Notifications`. The system tray
needs a session bus; when another StatusNotifierWatcher is already running the
panel switches to observer mode and still lists the items.

### Auto-hide

When `autohide` is enabled (globally or per bar), the bar hides after
`hide_delay_ms` without pointer activity. While hidden it reserves no screen
space and draws a fully transparent surface; moving the pointer to the bar's
screen edge reveals it again.

### Custom widgets (Lua)

Add `lua:<name>` to a bar section and write `~/.config/mbar/widgets/<name>.lua`
(no recompilation). The module returns a table; `text(opts)` is required,
everything else is optional:

```lua
local M = {}
function M.text(opts) return "hello" end
function M.tick_ms() return 1000 end        -- refresh interval, 100..60000
function M.click(button, x, y, opts) end    -- return true when changed
function M.scroll(delta, opts) end
function M.dropdown(opts)                   -- nil or {width, height, lines={...}}
end
return M
```

`[widget.lua.<name>]` keys reach the module as `opts.<key>`; `panel.dispatch`,
`panel.query`, `panel.log` and `panel.now` give IPC access and logging.
Bundled examples in `modules/`: `hello.lua` (minimal), `cpu_temp.lua`
(hwmon temperature), `clock_extra.lua` (date/time), `pomodoro.lua` (25/5
timer). See `docs/SPEC.md` §14 for the full contract.

## Packaging

A `PKGBUILD` is included. Build the Arch package with:

```sh
make pkg
```

This creates the release tarball (`make dist`), copies the tarball and PKGBUILD
into `.package/` (a separate directory, because `makepkg` extracts sources into
`./src` and that would collide with this project's `src/` directory), runs
`makepkg -f` there and copies the resulting
`mangowm-panel-<version>-<rel>-<arch>.pkg.tar.zst` back next to the Makefile.

The package installs `/usr/bin/mangowm-panel` and the example config under
`/usr/share/mangowm-panel/`.

## License

MIT — see [LICENSE](LICENSE).
