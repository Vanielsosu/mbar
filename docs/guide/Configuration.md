# Configuration

mbar reads a TOML file. Default location: `$XDG_CONFIG_HOME/mbar/config.toml`,
falling back to `~/.config/mbar/config.toml`. Override with `mbar -c PATH`.
Validate without starting with `mbar -p -c PATH`.

Unknown sections/keys are reported as warnings; `-p` exits non-zero on invalid
values.

The file has three kinds of sections:

- `[general]` — global defaults (fonts, refresh interval, autohide defaults)
- `[bar-N]` — one panel; `N` is 1..8 (the same bar is instantiated on every
  matching output)
- `[widget.<type>]` — options for a widget type; `[lua]`, `[wallpaper]`,
  `[notifications]`, `[toast]` configure those subsystems

## [general]

| Key | Default | Description |
|---|---|---|
| `font` | `JetBrainsMono Nerd Font 12` | Pango font for text |
| `font_icon` | `Symbols Nerd Font 12` | font for icon glyphs |
| `refresh_interval_ms` | `1000` | fallback polling interval (mbar also consumes live watch streams) |
| `autohide` | `false` | global default used by bars without their own `autohide` |
| `hide_delay_ms` | `600` | delay before an autohide bar hides |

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
| `autohide` | inherits `[general]` | hide when the pointer is away; reveal at the screen edge |

Widget list entries are widget type names: `taglist`, `taskbar`, `tray`,
`clock`, `date`, `weather`, `sysmon`, `notifications`, or `lua:<name>`.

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

## Colours

All colour options accept `#RGB`, `#RGBA`, `#RRGGBB` and `#RRGGBBAA`.
