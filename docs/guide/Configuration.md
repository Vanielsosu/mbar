# Configuration

mbar reads a TOML file. Default location: `$XDG_CONFIG_HOME/mbar/config.toml`,
falling back to `~/.config/mbar/config.toml`. Override with `mbar -c PATH`;
validate without starting with `mbar -p -c PATH`. Unknown sections and unknown
keys in core sections (`[general]`, `[bar-N]`, `[pill-NAME]`, `[wallpaper]`,
`[wallpaper.<MONITOR>]`, `[notifications]`, `[toast]`, `[lua]`, `[quick_menu]`)
are reported as warnings, whereas `[widget.<type>]` sections accept arbitrary
key/value pairs without warning. `-p` exits non-zero on invalid values.

The file has four kinds of sections:

- `[general]` — global defaults (fonts, refresh interval, autohide default)
- `[bar-N]` — one panel; `N` is an integer in `1..64` (the same bar is
  instantiated on every matching output)
- `[pill-NAME]` — rounded capsule container grouping multiple child widgets
  referenced from a bar's `left`/`center`/`right` lists
- `[widget.<type>]` — options for a widget type; `[lua]`, `[wallpaper]`,
  `[notifications]`, `[toast]`, `[quick_menu]` configure those subsystems

## Example config

A minimal example lives at [config/config.toml](../../config/config.toml) and
is installed as `/usr/share/mbar/config.toml`. Copy it to
`~/.config/mbar/config.toml` and edit: it shows a top bar with tag list,
taskbar, clock and tray, plus notification popups (toasts). Every option,
default and accepted value is documented in [Widget-Options](Widget-Options.md).
Ready-to-use presets (`minimal`, `telemetry`, `dual-monitor`) are installed in
`/usr/share/mbar/presets/` (source: `config/presets/`); copy one over
`~/.config/mbar/config.toml` to start from a working configuration.

## Diagnostics and file logging (`--log`)

`mbar --log FILE` (or `mbar --log=FILE`) appends timestamped log lines to
`FILE`:

```text
2026-12-16 02:40:23 [INFO] [startup] mbar 0.10.3 starting (log opened)
2026-12-16 02:40:23 [WARN] mbar: warning: IPC watch 'watch all-clients' unavailable, falling back to polling
2026-12-16 03:10:23 [MEM] periodic: rss=18240 kB data=9024 kB
2026-12-16 03:10:23 [INFO] [cache] icons=42 lua=310 kB
```

- Warnings (`[WARN]`) still go to stderr and **also** to the file; `[INFO]` and
  `[MEM]` lines go to the file only. The log opens before config parsing, so
  startup and configuration errors are recorded too. Without `--log`, no log
  file is written.
- Startup writes `[INFO] [startup] mbar <version> starting (log opened)` and
  shutdown a final `[MEM] shutdown: rss=<n> kB data=<n> kB` line.
- Memory reports have the form `[MEM] <source>: rss=<n> kB data=<n> kB` from
  `/proc/self/statm` (RSS) and `/proc/self/status` (`VmData`). They are written
  every 30 minutes (`periodic`), immediately on `SIGUSR1` (`signal`, e.g.
  `kill -USR1 "$(pidof mbar)"`) and once at shutdown (`shutdown`).
- Each `periodic` and `signal` report is followed by a cache line
  `[INFO] [cache] icons=<n> lua=<n> kB`: cached icon surfaces and Lua heap size.
- The file rotates to `<file>.1` (replacing an older `.1`) once it reaches
  2 MiB; rotation is checked before each write and at open. The log directory is
  not created; if the file cannot be opened a message is printed to stderr and
  file logging stays disabled.

## Reloading (SIGHUP)

Send `SIGHUP` to reload the configuration file and all Lua modules **in place**:

```sh
kill -HUP "$(pidof mbar)"
```

- The new config is parsed and validated first; if invalid, the error is logged
  (`mbar: reload: ... (keeping current config)`) and the running config stays.
  Reload errors are also pushed as a local `Config reload failed` toast
  notification with the config path and error, so a failed `SIGHUP` is visible
  without opening the log.
- Reloading is **diff-based**: `config_diff` compares old and new config and
  only touches subsystems whose bits changed (bars, general, theme, Lua, toast,
  wallpaper, notifications, quick menu). Bars and Lua are always rebuilt;
  current compositor state is re-applied afterwards. The same reload is
  available from the bar's context menu as "Reload config" and, in Quick
  settings, "Reload config & Lua".
- `[notifications]` enable/disable is handled at runtime: disabling tears the
  server down, enabling starts it, and while notifications stay enabled the
  notification config (including sound options) updates in place so history and
  Do Not Disturb state survive the reload.
- `[toast]` reloads via `app_toast_sync()` / `toast_reload()` on every reload
  (not only when `[toast]` changed) so inherited `[general]` changes (`font`,
  `opacity`, `bg_opacity`) are picked up; the subsystem keeps a self-contained
  config copy.
- The compositor backend connection and tray host/observer state survive the
  reload; the in-process wallpaper subsystem (`wallpaper.c`, running on the
  shared Wayland connection) is recreated when `CONFIG_DIFF_WALLPAPER` is set
  or a wallpaper override is active. Services no longer hold pointers into the
  config arena, so swapping the arena is safe.
- Lua modules are re-read from disk into fresh per-widget environments; watches
  and `exec_async` children from the old widget are stopped. A failing module
  pushes a `Lua widget reload failed` local notification; repeated identical
  errors are deduplicated within the reload pass.
- `SIGUSR1` remains the on-demand memory report (see above); `SIGINT`/`SIGTERM`
  exit cleanly. Bars are recreated only for outputs that currently exist; a
  monitor that is gone gets no bar from that reload.

## Runtime control (`mbar --ctl`)

A running mbar instance listens on a per-session Unix domain socket so scripts,
keybindings and compositors can query or control the panel at runtime without
signals:

```sh
mbar [--ctl-socket PATH] --ctl <command> [args...]
```

- `--ctl-socket PATH` overrides the socket path on both the running daemon and
  `--ctl` client invocations (also accepted as `--ctl-socket=PATH`).
- When omitted, mbar checks `$MBAR_CTL_SOCKET`, then defaults to
  `$XDG_RUNTIME_DIR/mbar-$WAYLAND_DISPLAY.sock` (falling back to
  `/tmp/mbar-<uid>-$WAYLAND_DISPLAY.sock` when `XDG_RUNTIME_DIR` is unset).
- Every command returns a single-line reply: `ok` or `ok <detail>` on stdout
  with exit status `0`, or `err <detail>` on stderr with exit status `1`.

| Command | Description |
|---|---|
| `status` | print runtime summary (`version`, bar/output counts, DND state, active theme, Lua heap) |
| `reload` | reload the configuration file and Lua modules in place (same as `SIGHUP`) |
| `reload-lua [name]` | reload only `lua:<name>` widgets (dashes normalised to `_`), or all Lua widgets when `name` is omitted |
| `bar show\|hide\|toggle [output]` | show, hide or toggle all bars, or only bars matching `output` (e.g. `DP-1`) |
| `dnd on\|off\|toggle` | set or toggle notification Do Not Disturb (omitting the argument or passing `status` queries current state) |
| `publish <topic> [payload]` | publish a built-in or custom StateBus topic with an optional string payload to Lua subscribers |
| `quit` | shut down the running mbar instance cleanly |

```sh
mbar --ctl status
mbar --ctl bar toggle DP-1
mbar --ctl dnd toggle
mbar --ctl reload-lua audio
mbar --ctl publish my_topic "hello"
```

## [general]

| Key | Default | Description |
|---|---|---|
| `font` | `JetBrainsMono Nerd Font 12` | Pango font for text |
| `font_icon` | `JetBrainsMono Nerd Font 12` | font for icon glyphs (the sample [config/config.toml](../../config/config.toml) sets `Symbols Nerd Font 12`) |
| `refresh_interval_ms` | `1000` | fallback polling interval, used only while a MangoWM IPC socket watch stream (`all-monitors`, `all-clients`, `keyboardlayout`) is unavailable; with the streams open, state changes arrive as events |
| `autohide` | `false` | global default used by bars without their own `autohide` |
| `hide_delay_ms` | `600` | delay before an autohide bar hides |
| `animations` | `false` | opt-in micro-animations (bar hover pill fade, drop-down/tooltip fade-in, toast fade-in/fade-out, autohide slide) with zero idle timers when settled |
| `animation_ms` | `150` | duration in milliseconds for micro-animations (`50..1000`) |
| `tooltip_delay_ms` | `400` | hover delay in milliseconds before showing bar tooltips (`0..5000`; `0` disables tooltips) |
| `theme` | `none` | colour palette: `none`, `auto`, `gtk` or `qt` |
| `icons-path` | `""` | folder with custom icon files used by `icon = "name"` options and Lua `M.icon()`; also accepted as `icons_path` |
| `opacity` | `100` | global whole-element opacity percentage (`0`..`100`, optional `%`); inherited by bars, drop-downs and toasts |
| `bg_opacity` | unset | global background opacity percentage (`0`..`100`); overrides main surface/pill background alpha when set, while keeping text and icons crisp |
| `dropdown_opacity` | inherits `opacity` | global whole-element opacity for drop-down popups (`0`..`100`) |
| `dropdown_bg_opacity` | inherits `bg_opacity` | global background opacity for drop-down popups (`0`..`100`) |

Note: `[general] bars` is silently accepted and ignored — the bar list is
derived automatically from the `[bar-N]` sections.

### Colour palettes and colours

When `theme` is `auto` (or `gtk`/`qt`), mbar reads the desktop colour palette and
uses it for the bar and widgets, including for the built-in default colours, so
an empty config follows the desktop theme. GTK palettes come from
`~/.config/gtk-3.0|gtk-4.0/{gtk,colors}.css` and the active theme in
`/usr/share/themes`; Qt palettes from `~/.config/kdeglobals`.

All colour options accept `#RGB`, `#RGBA`, `#RRGGBB`, `#RRGGBBAA` (and `0x`
forms). A palette token can be used in any colour option instead of a literal
colour:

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

Grouped drop-downs, cards, sliders and buttons use their own palette tokens.
They are derived from `@bg`/`@fg` when a theme is active, so dark and light
palettes stay readable; with `theme = "none"` they use these defaults:

| Token | Meaning | Default |
|---|---|---|
| `@dd_bg` | drop-down panel background | `#181512f2` |
| `@card_bg` | grouped-card background | `#26211cff` |
| `@card_border` | grouped-card border | `#ffffff14` |
| `@dd_header` | card/section headings and tab labels | `#a09b94` |
| `@dd_text` | normal drop-down text and slider knob | `#e6e4e0` |
| `@dd_text_dim` | dimmed text, disabled rows, slider marks | `#9a958e` |
| `@dd_hover` | hovered row background | `#ffffff1a` |
| `@dd_track` | slider track / button background | `#ffffff20` |
| `@danger` | destructive text/buttons (e.g. kill, stop) | `#e06c75` |
| `@danger_bg` | destructive button background | `#e06c752e` |
| `@warn` | volume above the slider mark; warnings | `#e5c07b` |

```toml
[general]
theme = "auto"

[bar-1]
background = "@bg"

[widget.taglist]
active_bg = "@sel"
active_fg = "@sel_fg"
```

### Transparency (`opacity` and `bg_opacity`)

Every visual element — bars, built-in and Lua widgets, drop-downs, the panel
menu and notification toasts — supports integer percentage transparency settings
from `0` (fully transparent) to `100` (fully opaque; an optional `%` suffix is
accepted):

- **`bg_opacity`** overrides the alpha channel of main surface and pill
  backgrounds (e.g. bar background, widget fills/pills, drop-down panels,
  panel menu, toast cards) while keeping text, icons and accents crisp. When
  unset, the colour's own alpha channel is preserved (such as `#201b14e6` on
  bars or `#201b14f2` on drop-downs). Setting `bg_opacity = 100` makes
  semi-transparent defaults fully opaque; explicitly transparent fills
  (`#00000000`) remain invisible.
- **`opacity`** fades the entire element — background, borders, text and icons
  together (default `100`).

Inheritance cascade (first set wins):

- **Bar**: `[bar-N] opacity` / `bg_opacity` → `[general] opacity` / `bg_opacity`
- **Widget**: `[widget.<type>]` (or `[widget.lua.<name>]`) `opacity` (default
  `100`; bar `opacity` applies on top), `bg_opacity` → `[general] bg_opacity`
  (not `[bar-N] bg_opacity`, so setting `[bar-1] bg_opacity = 0` gives a
  floating-island bar with visible widget pills)
- **Drop-downs**: `[widget.<type>] dropdown_opacity` / `dropdown_bg_opacity` →
  `[bar-N] dropdown_opacity` / `dropdown_bg_opacity` → `[general]
  dropdown_opacity` / `dropdown_bg_opacity` → `[general] opacity` / `bg_opacity`
- **Panel menu**: `[quick_menu] opacity` / `bg_opacity` → bar/general
  `dropdown_*` → `[general] opacity` / `bg_opacity`
- **Toasts**: `[toast] opacity` / `bg_opacity` → `[general] opacity` / `bg_opacity`

```toml
[general]
bg_opacity = 80                 # 80% translucent backgrounds everywhere

[bar-1]
bg_opacity = 0                  # invisible bar strip (floating pills)
dropdown_bg_opacity = 90        # 90% translucent drop-downs

[widget.clock]
bg = "#201b14"
bg_opacity = 75
opacity = 95

[toast]
bg_opacity = 85
```

### Icon files (`icons-path`)

Built-in and Lua widgets draw their small icons from image files. `icons-path`
names a folder searched first by `icon = "name"` options and Lua `M.icon()`;
files may be `.png`, `.svg`, `.webp` or `.jpg` (looked up as `<name>.<ext>`, or
the literal `name` if it contains a dot). When empty, mbar falls back to
`$XDG_DATA_HOME/mbar/icons` (or `~/.local/share/mbar/icons`),
`~/.config/mbar/icons`, `/usr/local/share/mbar/icons`,
`/usr/share/mbar/icons` and finally `icons/` next to the binary.

Monochrome files (only opaque greys/whites, such as the bundled set) are tinted
with the widget's foreground colour; coloured files are drawn as they are. Both
are scaled to fit the configured icon size and centred. A missing icon falls
back to the widget's built-in glyph/behaviour. Bundled defaults (23 PNGs,
installed to `/usr/share/mbar/icons/`): `app`, `bell`, `caffeine`, `ethernet`,
`keyboard`, `launcher`, `layout`, `layout-deck`, `layout-dwindle`,
`layout-fair`, `layout-grid`, `layout-monocle`, `layout-scroller`,
`layout-tile`, `mic`, `mic_mute`, `mute`, `offline`, `pause`, `play`, `power`,
`volume`, `wifi`. Copy them into your own folder to customise:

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
| `position` | `"top"` | `top`, `bottom`, `left` or `right` (`left`/`right` render a vertical bar along that screen edge) |
| `height` | `32` | bar thickness in pixels (8..512); on `left`/`right` bars it is the thickness unless `width` is set, and the bar's length is the monitor height |
| `width` | `0` | optional thickness override in pixels (8..512) for `left`/`right` bars; `0` uses `height` |
| `rotate` | `true` | `left`/`right` bars only: rotate content 90° clockwise (`true`) or stack widgets upright in full-width rows (`false`) |
| `layer` | `"top"` | `top`, `bottom`, `overlay` or `background` |
| `left` | `[]` | widgets in the left section |
| `center` | `[]` | widgets in the center section |
| `right` | `[]` | widgets in the right section |
| `background` | `"#201b14e6"` | background colour |
| `padding` | `8` | horizontal padding of the bar in pixels (0..64) |
| `spacing` | `6` | gap between widgets in pixels (0..64) |
| `exclusive` | `true` | reserve space (exclusive zone) so windows do not overlap the bar; when floating margins are set, the reserved zone is `thickness + outer_margin` (`margin_y` for top/bottom, `margin_x` for left/right) |
| `round` | `0` | panel corner radius in pixels (0..64; alias `radius`) |
| `margin` | `0` | shorthand setting both `margin_x` and `margin_y` in pixels (0..256) when they are not set explicitly |
| `margin_x` | `0` | horizontal outer panel margin in pixels (0..256) |
| `margin_y` | `0` | vertical outer panel margin in pixels (0..256) |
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
| `border` | `false` | draw a 4-sided panel border following `round`/`radius` |
| `border_color` | `"#ffffff20"` | colour of the edge lines and 4-sided panel border |
| `border_width` | `1` | edge-line/border thickness in pixels (1..8; values outside the range are clamped) |
| `opacity` | inherits `[general]` | whole-bar opacity percentage (`0`..`100`) |
| `bg_opacity` | inherits `[general]` | bar background opacity percentage (`0`..`100`); `0` makes the bar strip invisible while keeping widget pills visible |
| `dropdown_opacity` | inherits `[general]` | whole-element opacity (`0`..`100`) for drop-downs opened from this bar |
| `dropdown_bg_opacity` | inherits `[general]` | background opacity (`0`..`100`) for drop-downs opened from this bar |

Widget list entries are widget type names: `taglist`, `taskbar`, `tray`,
`clock`, `keyboard`, `caffeine`, `weather`, `sysmon`, `notifications`, a
container pill `pill-<NAME>`, or `lua:<name>`. Widget options and defaults are
in [Widget-Options](Widget-Options.md); behaviour is in [Widgets](Widgets.md).

A bar with `output = ""` is created once per connected output. Monitor hotplug
is handled at runtime — connect a new monitor and the `""`/`"all"` bars appear
on it.

Vertical bars (`position = "left"` or `"right"`) span the output height. By
default (`rotate = true`) the content is rotated 90° clockwise: the `left`
section starts at the top, the `right` section ends at the bottom, and text
reads top-to-bottom. Pointer input and drop-downs follow the rotation; popups
open beside the bar and are clamped to its length.

With `rotate = false` the bar is **upright**: widgets are not rotated and stack
in full-width rows from top to bottom, text stays horizontal, and each widget
takes a `height`-pixel-tall row across the bar's thickness (`width` when set,
else `height`). Taglist and taskbar items become rows, and the tray wraps its
icons into a grid. `border_top` / `border_bottom` then draw horizontal lines
across the top and bottom ends of the screen edge.

### Hover highlight, pills and edge borders

With `hover = true` (the default) mbar paints a rounded pill behind the widget
under the pointer when that widget is interactive (it handles clicks, a
drop-down or scroll). `hover_bg` sets the pill colour and `hover_radius` its
corner radius; `hover = false` disables it. Widgets that draw their own
background still paint over the pill. `hover_margin_x` / `hover_margin_y` inset
the hover pill from the widget's left/right edges and the bar's top/bottom
edges, so it can shrink inside a taller bar or leave a gap around the text.

`pill_margin_x` / `pill_margin_y` are the bar-wide defaults for **active pill**
backgrounds drawn by taglist, taskbar and caffeine: the active tag rectangle,
focused window button or active caffeine toggle is inset by those amounts.
Taglist, taskbar and caffeine can override the bar defaults with per-widget
`pill_margin_x` / `pill_margin_y` (see [Widget-Options](Widget-Options.md)).

`border_top` / `border_bottom` add full-width inner edge lines along the top
and/or bottom of the bar, and `border = true` adds a 4-sided panel border
following `round`/`radius`. Both use `border_color` and `border_width` pixels
thickness and are painted above the widgets. On a bar shorter than the
requested top/bottom lines the strips overlap and the bottom line is painted
last.

With `margin` (or `margin_x` / `margin_y`) and `round`, bars float away from
the screen edge with rounded corners; `exclusive = true` reserves
`thickness + outer_margin`, and drop-down popups offset to stay aligned with the
floating panel.

### Input and autohide

Mouse-wheel scroll is delivered only to the widget under the pointer; gaps
between widgets and widgets without scroll handling ignore it. The center
section is centred while it fits between the left and right sections; when the
bar is crowded it is clamped so it never starts left of the left section or runs
past the bar's right edge (the left section wins when both constraints cannot
hold). An autohide bar stays visible while a drop-down is open, while the
pointer is inside the drop-down, or during an active drag-to-reorder grab, and
hiding is re-armed once the drop-down closes or the grab ends.

```toml
[bar-1]
output = "DP-1"
position = "top"
height = 32
left = ["taglist"]
center = ["taskbar"]
right = ["clock", "sysmon", "tray", "notifications"]
exclusive = true
autohide = true
# round = 12
# margin_x = 8
# margin_y = 6
# border = true

[bar-2]
output = "DP-2"
position = "bottom"
height = 24
left = ["taglist"]
right = ["clock"]
```

## [pill-NAME]

Group multiple widgets inside a single rounded capsule and reference
`"pill-NAME"` in any bar's `left`, `center` or `right` list. Child widgets keep
their own `[widget.<type>]` options, drop-down anchoring, hover highlights,
ticks, StateBus updates and drag-to-reorder behaviour.

| Key | Default | Description |
|---|---|---|
| `widgets` | (required) | non-empty list of child widget names (`taglist`, `taskbar`, `tray`, `clock`, `weather`, `sysmon`, `notifications`, `caffeine`, `keyboard`, or `lua:<name>`) |
| `background` | `""` | capsule fill colour (alias `bg`; empty = transparent) |
| `bg_opacity` | inherits `[general]` | background opacity percentage (`0`..`100`) |
| `opacity` | `100` | whole-capsule opacity percentage (`0`..`100`) |
| `round` | `0` | corner radius in pixels (0..64; alias `radius`) |
| `padding` | `8` | inner padding inside the capsule in pixels (0..64) |
| `spacing` | `6` | gap between child widgets in pixels (0..64) |
| `margin` | `0` | shorthand setting both `margin_x` and `margin_y` in pixels (0..64) when they are not set explicitly |
| `margin_x` | `0` | horizontal outer margin in pixels (0..64) |
| `margin_y` | `0` | vertical outer margin in pixels (0..64) |
| `border_color` | `"#ffffff20"` | 4-sided capsule border colour |
| `border_width` | `0` | border thickness in pixels (`0..8`; `0` disables the border, skipped when `bg_opacity = 0`) |

Validation rules:

- Section names must start with `pill-`, be 6..63 bytes long, and use only
  ASCII letters, digits, `-` or `_` after `pill-`.
- `widgets` must be non-empty; empty entries, nested `pill-*` entries, empty
  `lua:` names and unknown built-in names are rejected by config load / `-p`.
- Referencing an undefined `pill-NAME` in a bar's `left`/`center`/`right` fails
  validation. Any change to a `[pill-NAME]` section triggers `CONFIG_DIFF_BARS`
  on `SIGHUP` reload.
- When all child widgets measure `0` (for example an empty tray or hidden
  weather), the pill collapses and draws nothing.

```toml
[bar-1]
bg_opacity = 0
left = ["pill-1"]
right = ["pill-2"]

[pill-1]
widgets = ["taglist", "taskbar"]
background = "#202020"
round = 12
padding = 8
spacing = 6
margin_x = 4
margin_y = 3
border_color = "#ffffff20"
border_width = 1

[pill-2]
widgets = ["clock", "tray"]
background = "#202020"
round = 12
padding = 8
spacing = 6
```

## [lua]

Configures custom Lua widget discovery and live reloading (see
[Lua Widgets](Lua-Widgets.md)).

| Key | Default | Description |
|---|---|---|
| `dir` | `$XDG_CONFIG_HOME/mbar/widgets` (else `~/.config/mbar/widgets`) | folder searched first for custom `lua:<name>` modules (`<modname>.lua` or `<modname>/init.lua`) |
| `hot_reload` | `true` | automatically hot-reload edited Lua modules via `inotify` (150 ms debounce; reloads only affected `lua:<name>` widgets, or all Lua widgets when a shared `_*.lua` helper changes) |

## [notifications]

Configures the built-in `org.freedesktop.Notifications` server, history ring
and notification sound alerts. Full behaviour, preset search paths, freedesktop
hints and Do Not Disturb are documented in [Notifications](Notifications.md).

| Key | Default | Description |
|---|---|---|
| `enabled` | `true` | own `org.freedesktop.Notifications` |
| `history` | `100` | ring buffer size (`1..128`) |
| `max_items` | `10` | rows shown in the drop-down (`1..32`) |
| `icon` | `"bell"` | default bell icon name |
| `sound` | `"none"` | default alert sound: `"none"`, preset (`default`, `pop`, `chime`, `bell`, `alert`) or file path (`/…`, `~/…`, `./…`, `../…`) |
| `sound_low` | `""` | urgency 0 override (`""` inherits `sound`) |
| `sound_normal` | `""` | urgency 1 override (`""` inherits `sound`) |
| `sound_critical` | `""` | urgency 2 override (`""` inherits `sound`) |
| `sound_volume` | `100` | playback volume (`0..100`; `0` skips playback unless `sound_cmd` is set) |
| `sound_cooldown_ms` | `250` | minimum gap between played sounds in ms (`0..10000`) |
| `respect_sound_hints` | `true` | honour `suppress-sound` and `sound-file` hints |
| `sound_cmd` | `""` | optional custom player command (whitespace-split `execvp`, up to 32 tokens, `%s` replaced with path or appended) |

## Panel menu (`[quick_menu]`)

Right-click unused bar space (no widget under the pointer) to open the panel
menu. It always offers:

- **Reload config** — reload the config file and Lua modules (same as `SIGHUP`).
- **Quick settings** — a submenu with **Autohide** (toggle live; turning it off
  re-applies the exclusive zone), **Theme** (cycles `none` → `auto` → `gtk` →
  `qt`), **Wallpaper** (toggle the wallpaper engine), **Edit config** (opens the
  config file in `$VISUAL`/`$EDITOR`; terminal editors are launched in foot,
  kitty, alacritty, wezterm, gnome-terminal or xterm, otherwise `xdg-open` is
  used), **Reload config & Lua**, and **‹ Back** returns to the main menu.
- Your own entries from `[quick_menu] items`, each `"Label = command"` (split on
  the first `=`) or `"---"` for a separator. Divider bars are inserted before
  the first command; leading, trailing and consecutive separators collapse.

Commands run detached through `/bin/sh -c` with stdin/stdout/stderr on
`/dev/null`; invalid entries (no `=`, empty label or command) are skipped.
Changes to `items` are picked up by `SIGHUP`/reload (`CONFIG_DIFF_QUICK_MENU`).

| Key | Default | Description |
|---|---|---|
| `items` | `[]` | list of `"Label = command"` strings; `"---"` adds a separator |
| `opacity` | inherits bar/general `dropdown_opacity` | whole-menu opacity percentage (`0`..`100`) |
| `bg_opacity` | inherits bar/general `dropdown_bg_opacity` | menu background opacity percentage (`0`..`100`) |

```toml
[quick_menu]
items = [
    "Terminal = foot",
    "Files = thunar",
    "---",
    "Screenshot = grim",
]
```

## Widget options

Built-in widgets read `[widget.<type>]`; Lua widgets read
`[widget.lua.<name>]`. Every option, default and accepted value is listed in
[Widget-Options](Widget-Options.md); interactions live in
[Widgets](Widgets.md), [Lua Widgets](Lua-Widgets.md),
[Bundled Lua Widgets](Bundled-Lua-Widgets.md), and
[Custom IPC (Lua)](Custom-IPC-Lua.md).
