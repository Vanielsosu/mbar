# Configuration

mbar reads a TOML file. Default location: `$XDG_CONFIG_HOME/mbar/config.toml`,
falling back to `~/.config/mbar/config.toml`. Override with `mbar -c PATH`.
Validate without starting with `mbar -p -c PATH`.

Unknown sections/keys are reported as warnings; `-p` exits non-zero on invalid
values.

## Diagnostics and file logging (`--log`)

`mbar --log FILE` (or `mbar --log=FILE`) appends timestamped log lines to
`FILE`:

```text
2026-12-16 02:40:23 [INFO] [startup] mbar 0.8.1 starting (log opened)
2026-12-16 02:40:23 [WARN] mbar: warning: IPC watch 'watch all-clients' unavailable, falling back to polling
2026-12-16 03:10:23 [MEM] periodic: rss=18240 kB data=9024 kB
2026-12-16 03:10:23 [INFO] [cache] icons=42 lua=310 kB
```

- Warnings (`[WARN]`) still go to stderr as before **and** to the file; `[INFO]`
  and `[MEM]` lines go to the file only. The log is opened before the config is
  parsed, so startup and configuration errors are recorded too.
- Startup writes an `[INFO] [startup] mbar <version> starting (log opened)`
  line. On shutdown a final `[MEM] shutdown: rss=<n> kB data=<n> kB` line is
  written.
- Memory reports have the form `[MEM] <source>: rss=<n> kB data=<n> kB`, read
  from `/proc/self/statm` (RSS) and `/proc/self/status` (`VmData`). They are
  written every 30 minutes (`periodic`), immediately on `SIGUSR1` (`signal`,
  e.g. `kill -USR1 "$(pidof mbar)"`) and once at shutdown (`shutdown`).
- The `periodic` and `signal` (`SIGUSR1`) memory reports are each followed by
  a cache line `[INFO] [cache] icons=<n> lua=<n> kB`: the number of cached
  icon surfaces and the size of the Lua heap. The `shutdown` report is the
  final `[MEM]` line.
- The file is rotated to `<file>.1` (replacing an older `.1`) once it reaches
  2 MiB; rotation is checked before each write and at open. The log directory
  is not created; if the file cannot be opened a message is printed to stderr
  and file logging stays disabled.
- Without `--log`, nothing is written to any log file.

## Reloading (SIGHUP)

Send `SIGHUP` to reload the configuration file and all Lua modules **in place**:

```sh
kill -HUP "$(pidof mbar)"
```

- The new config is parsed and validated first; if it is invalid, the error is
  logged (`mbar: reload: ... (keeping current config)`) and the running
  configuration stays in place.
- Reloading is **diff-based**: `config_diff` compares the old and new config and
  only subsystems whose bits changed are touched (bits: bars, general, theme,
  Lua, toast, wallpaper, notifications). Bars and Lua are always rebuilt; the
  current compositor state is re-applied afterwards.
- `[notifications]` enable/disable is handled at runtime: disabling tears the
  notification server down, enabling starts it, and while notifications stay
  enabled the notification history and server survive the reload.
- `[toast]` is reloaded through `toast_reload` (the toast subsystem keeps a
  self-contained copy of its config); `[wallpaper]` is recreated when the
  wallpaper diff bit is set. Neither needs a full restart any more.
- The compositor backend connection and tray host/observer state survive the
  reload; notification history is kept while notifications remain enabled, and
  the wallpaper process is replaced only when the wallpaper config changed.
  Services no longer hold pointers into the config arena, so swapping the arena
  is safe.
- Lua modules are re-read from disk on every reload into fresh per-widget
  environments; their watches and `exec_async` children from the old widget
  are stopped.
- `SIGUSR1` remains the on-demand memory report (see above); `SIGINT`/
  `SIGTERM` still exit cleanly.
- Bars are recreated only for outputs that currently exist; if a monitor is
  gone, its bar is not recreated by that reload.

The file has three kinds of sections:

- `[general]` — global defaults (fonts, refresh interval, autohide defaults)
- `[bar-N]` — one panel; `N` is any positive integer, with no fixed bar count
  (the same bar is instantiated on every matching output)
- `[widget.<type>]` — options for a widget type; `[lua]`, `[wallpaper]`,
  `[notifications]`, `[toast]` configure those subsystems

## [general]

| Key | Default | Description |
|---|---|---|
| `font` | `JetBrainsMono Nerd Font 12` | Pango font for text |
| `font_icon` | `Symbols Nerd Font 12` | font for icon glyphs |
| `refresh_interval_ms` | `1000` | fallback polling interval, used only while an mmsg watch stream (`all-monitors`, `all-clients`, `keyboardlayout`) is unavailable; with the streams open, state changes arrive as events |
| `autohide` | `false` | global default used by bars without their own `autohide` |
| `hide_delay_ms` | `600` | delay before an autohide bar hides |
| `theme` | `none` | colour palette: `none`, `auto`, `gtk` or `qt` |
| `icons-path` | `""` | folder with custom icon files (PNG/SVG/WebP/JPEG) used by `icon = "name"` options and Lua `M.icon()`; also accepted as `icons_path` |

### Colour palettes (`theme`)

When `theme` is `auto` (or `gtk`/`qt`), mbar reads the desktop colour palette and
uses it for the bar and widgets, including for the built-in default colours.
GTK palettes come from `~/.config/gtk-3.0|gtk-4.0/{gtk,colors}.css` and the
active theme in `/usr/share/themes`; Qt palettes from `~/.config/kdeglobals`.

Palette tokens can be used in any colour option instead of a literal colour:

| Token | Meaning |
|---|---|
| `@bg` | window/bar background |
| `@fg` | normal foreground text |
| `@base` | view/base background (inputs, drop-downs) |
| `@sel` | selection/accent background |
| `@sel_fg` | text on the selection background |
| `@border` | borders |
| `@muted` | dimmed text |
| `@accent` | accent colour |

```toml
[general]
theme = "auto"

[bar-1]
background = "@bg"

[widget.taglist]
active_bg = "@sel"
active_fg = "@sel_fg"
```

### Icon files (`icons-path`)

Built-in and Lua widgets draw their small icons from image files. `icons-path`
names a folder that is searched first by the `icon = "name"` widget options and
by Lua `M.icon()`; files may be `.png`, `.svg`, `.webp` or `.jpg` (looked up as
`<name>.<ext>`, or the literal `name` if it contains a dot). When `icons-path`
is empty, mbar falls back to `~/.local/share/mbar/icons`,
`~/.config/mbar/icons`, `/usr/local/share/mbar/icons`, `/usr/share/mbar/icons`
and finally `icons/` next to the `mbar` binary.

Monochrome files (only opaque greys/whites, such as the bundled default set)
are tinted with the widget's foreground colour; coloured files are drawn as
they are. Both are scaled to fit the configured icon size and centred in their
box. A missing icon falls back to the widget's built-in glyph/behaviour.

The bundled default icons are `caffeine`, `keyboard`, `wifi`, `ethernet`,
`offline`, `bell`, `volume`, `mute`, `mic`, `mic_mute`, `app` (generic
application fallback for taskbar buttons), `play`, `pause` (MPRIS media
widget), `launcher` (application launcher) and `power` (power/session menu);
they are installed to `/usr/share/mbar/icons/`. Copy them into your own folder
to customise:

```sh
mkdir -p ~/.config/mbar/icons
cp /usr/share/mbar/icons/*.png ~/.config/mbar/icons/
```

```toml
[general]
icons-path = "~/.config/mbar/icons"

[widget.caffeine]
icon = "caffeine"

[widget.lua.network]
show_icon = true
icon_wifi = "wifi"
icon_ethernet = "ethernet"
icon_offline = "offline"
```

## [bar-N]

| Key | Default | Description |
|---|---|---|
| `output` | `""` | `""` or `"all"` = every monitor; otherwise a monitor name (`DP-1`, `HDMI-A-1`, ...) |
| `position` | `"top"` | `top` or `bottom` |
| `height` | `32` | bar height in pixels (8..512) |
| `layer` | `"top"` | `top`, `bottom`, `overlay` or `background` |
| `left` | `[]` | widgets in the left section |
| `center` | `[]` | widgets in the center section |
| `right` | `[]` | widgets in the right section |
| `background` | `"#201b14e6"` | background colour (#RRGGBB or #RRGGBBAA) |
| `padding` | `8` | horizontal padding of the bar |
| `spacing` | `6` | gap between widgets |
| `exclusive` | `true` | reserve space (exclusive zone) so windows do not overlap the bar |
| `autohide` | inherits `[general]` | fully hide when the pointer is away; reveals when the pointer touches the screen edge |
| `hover` | `true` | draw a highlight pill behind the hovered interactive widget |
| `hover_bg` | `"#ffffff12"` | colour of the hover pill |
| `hover_radius` | `4` | corner radius of the hover pill (0..64) |
| `hover_margin_x` | `0` | inset of the hover pill from the widget's left/right edges in pixels (0..32) |
| `hover_margin_y` | `0` | inset of the hover pill from the bar's top/bottom edges in pixels (0..32) |
| `pill_margin_x` | `0` | bar-wide default inset of active pill backgrounds (taglist/taskbar/caffeine) from the left/right edges (0..32) |
| `pill_margin_y` | `0` | bar-wide default inset of active pill backgrounds from the bar's top/bottom edges (0..32) |
| `border_top` | `false` | draw an inner edge line along the top of the bar |
| `border_bottom` | `false` | draw an inner edge line along the bottom of the bar |
| `border_color` | `"#ffffff20"` | colour of the edge lines |
| `border_width` | `1` | edge-line thickness in pixels (1..8; values outside the range are clamped) |

Widget list entries are widget type names: `taglist`, `taskbar`, `tray`,
`clock`, `date`, `weather`, `sysmon`, `caffeine`, `notifications`, `keyboard`,
or `lua:<name>`.

### Hover highlight and edge borders

With `hover = true` (the default) mbar paints a rounded pill behind the widget
under the pointer when that widget is interactive (it handles clicks, a
drop-down or scroll). `hover_bg` sets the pill colour and `hover_radius` its
corner radius; `hover = false` disables the pill. Widgets that draw their own
background still paint over the pill.

`hover_margin_x` / `hover_margin_y` (0..32, default 0) inset the hover pill
from the widget's left/right edges and from the bar's top/bottom edges, so the
pill can shrink to fit inside a taller bar or leave a gap around the widget
text. `pill_margin_x` / `pill_margin_y` (0..32, default 0) are the bar-wide
defaults for the **active pill** backgrounds drawn by the taglist, taskbar and
caffeine widgets — the rectangle of the active tag, focused window button or
active caffeine toggle is inset by the same amounts. Each of those widgets can
override the bar defaults with its own `pill_margin_x` / `pill_margin_y`
option (0..31, see [Widgets](Widgets.md)).

`border_top` / `border_bottom` add full-width inner edge lines along the top
and/or bottom of the bar, in `border_color`, `border_width` pixels thick. They
are painted above the widgets. On a bar shorter than the requested lines the
strips overlap and the bottom line is painted last.

```toml
[bar-1]
hover = true
hover_bg = "#ffffff12"
hover_radius = 4
hover_margin_x = 2
hover_margin_y = 4
pill_margin_x = 2
pill_margin_y = 3
border_bottom = true
border_color = "@border"
border_width = 1
```

### Input and autohide

Mouse-wheel scroll is delivered only to the widget under the pointer; gaps
between widgets and widgets without scroll handling ignore it. The center
section is centred in the bar while it fits between the left and right
sections; when the bar is crowded it is clamped so it never starts left of the
left section or runs past the bar's right edge (the left section wins when both
constraints cannot hold). An autohide bar stays visible while a drop-down is
open or the pointer is inside the drop-down, and hiding is re-armed once the
drop-down closes.

```toml
[bar-1]
output = "DP-1"
position = "top"
height = 32
left = ["taglist"]
center = ["taskbar"]
right = ["clock", "date", "sysmon", "tray", "notifications"]
exclusive = true
autohide = true

[bar-2]
output = "DP-2"
position = "bottom"
height = 24
left = ["taglist"]
right = ["clock"]
```

A bar with `output = ""` is created once per connected output. Monitor hotplug
is handled at runtime — connect a new monitor and the `""`/`"all"` bars appear
on it.

## Widget options

Every built-in widget has a `[widget.<type>]` section. See
[Widgets](Widgets.md) for the full option list.

```toml
[widget.taskbar]
show = "both"
clients = "monitor"
max_width = 220

[widget.clock]
format = "%H:%M"
monday_first = true
```

### Per-widget pill margins

`[widget.taglist]`, `[widget.taskbar]` and `[widget.caffeine]` accept
`pill_margin_x` / `pill_margin_y` (0..31, default: the bar's `pill_margin_x` /
`pill_margin_y`) to inset only that widget's active pill. The pill is the
active tag rectangle for the taglist, the focused window button for the
taskbar and the active toggle for caffeine.

```toml
[bar-1]
pill_margin_x = 2
pill_margin_y = 2

[widget.taglist]
pill_margin_x = 3
pill_margin_y = 4
```

## Lua widget options

Every key in `[widget.lua.<name>]` reaches the module as `opts.<key>`. The host
additionally reads `padding`, `fg`, `icon_size`, `spacing` and `hover_bg`
(default `#ffffff1a`, the fill of a clickable drop-down row under the pointer).
Bundled modules and their options are documented on the
[Lua Widgets](Lua-Widgets.md) page and the per-module reference pages. For
example the launcher:

```toml
[widget.lua.launcher]
launcher = "tablonch"        # used when cmd is not set
launcher_args = "--drun"     # appended to launcher
# cmd = "rofi -show drun"    # full command; wins over launcher/launcher_args
favorites = "firefox, org.gnome.Nautilus"
```

`launcher` and `launcher_args` are used when `cmd` is unset (precedence:
`cmd` > `launcher` + `launcher_args` > default `rofi -show drun`). The audio
modules also react to the mouse wheel (±5% on the default sink/source), and
`hover_bg` changes the highlight of clickable drop-down rows.

## Notification and toast icons

When the built-in notification server receives a notification, its icon
(`image-data` hint, otherwise the application icon) is drawn:

- in **toasts** at 32×32 px to the left of the text; the text column is
  indented when an icon is present. Raw `image-data` icons (avatars) are
  clipped to a circle, application icons are drawn as-is.
- in the **notification-centre drop-down** at 28×28 px in each row; raw
  `image-data` avatars are clipped to a circle. The notification body is
  wrapped to at most two lines with an ellipsis when it overflows.

## Colours

All colour options accept `#RGB`, `#RGBA`, `#RRGGBB` and `#RRGGBBAA`.
