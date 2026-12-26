# Default widgets and options

This page is the option reference for every widget that ships with mbar — the
built-in widgets (`taglist`, `taskbar`, `tray`, `clock`, `keyboard`,
`caffeine`, `weather`, `sysmon`, `notifications`) and the bundled Lua widgets
(`audio`, `audio_mic`, `clock_extra`, `cpu_temp`, `hello`, `launcher`, `layout`,
`mpris`, `network`, `pomodoro`, `power`, `quickmenu`). Each entry lists the
option, its default and the accepted values; behaviour and interactions live on
the [Widgets](Widgets.md) and per-module pages. Container pills (`[pill-NAME]`)
are documented in [Configuration](Configuration.md#pill-name).

A widget is enabled by adding its name to a bar's `left`, `center` or `right`
list; the same widget type can appear in several bars. Built-in widgets read
their options from `[widget.<type>]`, bundled and custom Lua widgets from
`[widget.lua.<name>]`. Options apply to that widget type in every bar, and a
missing section or key keeps the default shown here. Unknown keys inside
`[widget.<type>]` and `[widget.lua.<name>]` sections do not emit warnings
(arbitrary key/value pairs are passed through to widgets and Lua modules);
unknown top-level sections and unknown keys in core sections emit warnings, and
`mbar -p` exits non-zero on invalid values.

Colours and palette tokens are described under
[Colour palettes](Configuration.md#colour-palettes-and-colours).

## Widgets enabled by default

When the first bar has no widgets at all (including the implicit bar created
when the configuration has no `[bar-N]` section), mbar builds this layout:

| Side | Widgets |
|---|---|
| `left` | `taglist` |
| `center` | `taskbar` |
| `right` | `clock`, `sysmon`, `tray` |

The shipped minimal example config (`/usr/share/mbar/config.toml`) enables
`taglist` on the left, `taskbar` in the center, and `clock`, `tray` on the
right. As soon as a bar lists any widget in `left`, `center` or `right`,
the whole default layout is replaced — other sides are not filled in
automatically. An empty side is valid.

## Built-in widgets

Every built-in widget (and every Lua widget) accepts these shared transparency
options in its `[widget.<type>]` / `[widget.lua.<name>]` section (integer
percentages `0`..`100`; see
[Transparency](Configuration.md#transparency-opacity-and-bg_opacity)):

| Key | Type | Default | Notes |
|---|---|---|---|
| `opacity` | int | `100` | whole-widget opacity (`0`..`100`, fades text, icons and background together) |
| `bg_opacity` | int | inherits `[general] bg_opacity` | background/pill opacity (`0`..`100`); overrides non-zero alpha of widget fills |
| `dropdown_opacity` | int | inherits bar/general `dropdown_opacity` | whole-element opacity (`0`..`100`) for this widget's drop-down |
| `dropdown_bg_opacity` | int | inherits bar/general `dropdown_bg_opacity` | background opacity (`0`..`100`) for this widget's drop-down |

Other options such as `padding` and `fg` are listed per widget below because
they are read individually by each widget; there is no shared `[widget]`
section.

### taglist

| Key | Type | Default | Notes |
|---|---|---|---|
| `tags` | string | `""` | `""` = all tags; digits only (`"5"`) = first 5 tags; comma/space separated list (`"1,2,5"`) = only those tags (out-of-range entries ignored) |
| `tag_width` | int | `26` | width of one tag box in px |
| `spacing` | int | `2` | gap between tag boxes in px |
| `radius` | int | `4` | corner radius of the tag pill |
| `active_bg` | colour | `#83e0f2` | active tag fill |
| `inactive_bg` | colour | `#2a2a2a` | inactive tag fill |
| `urgent_bg` | colour | `#e06c75` | urgent tag fill |
| `active_fg` | colour | `#201b14` | active tag text |
| `inactive_fg` | colour | `#d4d4d4` | inactive tag text |
| `urgent_fg` | colour | `#201b14` | urgent tag text |
| `occupied_fg` | colour | `#83e0f2` | colour of the occupied-status dot |
| `underline` | bool | `false` | rounded underline on the active tag |
| `underline_height` | int | `2` | underline thickness in px (clamped 1..6) |
| `underline_color` | colour | `active_bg` | underline colour; defaults to the configured `active_bg` |
| `border` | bool | `false` | 1px rounded outline around the active tag |
| `border_color` | colour | `#ffffff30` | outline colour |
| `pill_margin_x` | int | bar's `pill_margin_x` | 0..31 px; inset of the active tag pill from its left/right edges |
| `pill_margin_y` | int | bar's `pill_margin_y` | 0..31 px; inset of the active tag pill from its top/bottom edges |
| `preview` | string | `false` | `true`, `1`, `yes`, `hover` or `hover-open` enables the hover preview; any other value disables it |
| `preview_delay_ms` | int | `350` | hover delay before the preview opens in ms (clamped >= 0) |
| `preview-autohide-delay` | int | `300` | delay before the preview closes after the pointer leaves in ms (clamped >= 0); aliases `preview_autohide_delay` and `preview_autohide_delay_ms` |
| `preview_width` | int | `240` | preview width in px (clamped 140..640); height follows the monitor aspect ratio |

The tag count comes from the compositor; there is no `count` option. The hover
preview is a workspace geometry minimap with window rectangles and app icons;
moving the pointer to another tag switches it, and clicking a window inside it
switches to that tag and focuses the window.

### taskbar

| Key | Type | Default | Notes |
|---|---|---|---|
| `show` | string | `"both"` | `both`, `icon` (also `icons`) or `text`; any other value is treated as `both` |
| `clients` | string | `"monitor"` | `monitor`, `all`, `visible`, `visible-on-display` (alias `visible_on_display`); case-insensitive, unknown values fall back to `monitor` |
| `max_width` | int | `220` | maximum button width in px (titles are ellipsised) |
| `padding` | int | `6` | inner horizontal padding of a button in px |
| `spacing` | int | `4` | gap between buttons in px |
| `radius` | int | `4` | button corner radius |
| `icon_size` | int | `16` | icon edge in px (clamped 8..64) |
| `icon` | string | `"app"` | fallback icon file name from `icons-path` |
| `preview` | string | `"click"` | `click` (right click opens the preview menu) or `hover` (alias `hover-open`; opens after `preview_delay_ms` without a click); other values act as `click` |
| `preview_delay_ms` | int | `350` | hover delay in ms (clamped >= 0); only used with `preview = "hover"` |
| `preview-autohide-delay` | int | `300` | delay before the preview closes after the pointer leaves in ms (clamped >= 0); aliases `preview_autohide_delay` and `preview_autohide_delay_ms` |
| `bg` | colour | `#3a3a3aff` | normal button fill |
| `active_bg` | colour | `#4a4a4aff` | focused window's button fill |
| `fg` | colour | `#ffffff` | normal button text |
| `active_fg` | colour | `#ffffff` | focused window's button text |
| `underline` | bool | `false` | rounded underline on the focused window's button |
| `underline_height` | int | `2` | underline thickness in px (clamped 1..6) |
| `underline_color` | colour | explicit `active_fg` if set, otherwise `#83e0f2` | underline colour |
| `pill_margin_x` | int | bar's `pill_margin_x` | 0..31 px; inset of a button pill from its left/right edges |
| `pill_margin_y` | int | bar's `pill_margin_y` | 0..31 px; inset of a button pill from its top/bottom edges |

### tray

StatusNotifierItem host — see [Tray](Tray.md). `[widget.tray]` accepts:

| Key | Type | Default | Notes |
|---|---|---|---|
| `padding` | int | `6` | horizontal padding, px |
| `spacing` | int | `8` | gap between icons, px |
| `radius` | int | `4` | background corner radius, px |
| `bg` | colour | `""` | optional background fill behind the tray |
| `icon_size` | int | `16` | preferred icon edge in px; values below 16 are raised to 16, icons are scaled and centred |
| `collapsible` | bool | `false` | show a toggle button to fold/unfold unpinned tray icons inline |
| `collapsed` | bool | `true` (when `collapsible = true`) | initial folded state when `collapsible = true` (always `false` when `collapsible = false`) |
| `collapse_icon` | string | `""` | icon name for the collapse toggle while expanded; falls back to `▸` (horizontal/rotated) or `▾` (upright) |
| `expand_icon` | string | `""` | icon name for the expand toggle while collapsed; falls back to `◂` (horizontal/rotated) or `▴` (upright) |
| `toggle_position` | string | `"start"` | `"start"` or `"end"` (case-insensitive) placement of the toggle button |
| `pinned` | string | `""` | comma-separated list of case-insensitive substrings kept visible while collapsed (matched against item title, or numeric ID when title is empty) |
| `hide_empty` | bool | `true` | hide the toggle button when there are no tray items |

Also accepts the shared transparency options (`opacity`, `bg_opacity`,
`dropdown_opacity`, `dropdown_bg_opacity`). There are no tray preview options.

### clock

Unified clock and date widget (`date` was removed in `v0.9.0`).

| Key | Type | Default | Notes |
|---|---|---|---|
| `format` | string | `%a %d %b %H:%M` | `strftime` format (`%%`-aware: `%S`/`%T`/`%X`/`%r`/`%c`/`%s` tick every second; `%M`/`%R`/`%H`/`%I`/`%k`/`%l`/`%p`/`%P`/`%z`/`%Z` tick every minute; other formats tick at midnight) |
| `alt_format` | string | `%H:%M:%S` | secondary `strftime` line shown in its own card below the calendar grid; empty hides the footer and shrinks popup height from 308 px to 268 px |
| `calendar` | bool | `true` | left click (`BTN_LEFT` only) toggles the drop-down month calendar; displayed month resets to today on close |
| `padding` | int | `10` | horizontal padding, px |
| `radius` | int | `4` | background corner radius, px |
| `monday_first` | bool | `false` | first calendar week column is Monday |
| `fg` | colour | `#d4d4d4` | text colour |
| `bg` | colour | `""` | optional background fill |

### keyboard

| Key | Type | Default | Notes |
|---|---|---|---|
| `format` | string | `short` | `full` = layout string unchanged; any other value (including `short`) = compact form (`English (US)` → `US`) |
| `padding` | int | `6` | horizontal padding, px |
| `spacing` | int | `4` | gap between icon and text, px |
| `radius` | int | `4` | background corner radius |
| `show_icon` | bool | `false` | draw the icon (icon file, else glyph) |
| `show_text` | bool | `true` | draw the layout label |
| `icon` | string | `keyboard` | icon file name from `icons-path` |
| `glyph` | string | `U+F11C` | Nerd Font fallback glyph when the icon file is missing |
| `unknown` | string | `--` | text shown when the layout is unknown / not reported |
| `icon_size` | int | `16` | icon edge in px (clamped 8..64) |
| `fg` | colour | `#ffffff` | icon and text colour |
| `bg` | colour | `""` | background fill; empty or fully transparent = no background |
| `interval_ms` | int | `500` | fallback poll interval in ms (clamped >= 100); only used while the `watch keyboardlayout` stream is unavailable |
| `layouts` | string | `""` | comma-separated layout list for click/scroll cycling and the drop-down (e.g. `"us,ru"` or `"English (US),Russian"`); empty = read the last `xkb_rules_layout` / `xkb_rules_variant` pair from MangoWM's config (up to 16 entries) |
| `mango_config` | string | `$XDG_CONFIG_HOME/mango/config.conf` (else `~/.config/mango/config.conf`) | MangoWM config path to read `xkb_rules_layout` from (follows `source` / `source_optional` includes and globs); `~` expands to `$HOME` |

### caffeine

| Key | Type | Default | Notes |
|---|---|---|---|
| `icon` | string | `caffeine` | icon file name from `icons-path`, tinted with `fg` / `active_fg` |
| `glyph` | string | `U+F0F4` | Nerd Font fallback glyph when the icon file is missing |
| `text` | string | `caffeine` | label drawn when `show_text = true` |
| `show_text` | bool | `false` | draw `text` instead of the icon/glyph (they are never drawn side by side) |
| `padding` | int | `6` | horizontal padding, px |
| `spacing` | int | `4` | accepted for consistency; currently unused (icon/glyph and text are mutually exclusive) |
| `radius` | int | `4` | pill corner radius |
| `icon_size` | int | `16` | icon edge in px (clamped 8..64) |
| `fg` | colour | `#ffffff` | inactive icon/glyph/text colour; when idle-inhibit is unsupported the colour is `#6a6a6a` |
| `active_fg` | colour | `#1d1d1d` | active icon/glyph/text colour |
| `bg` | colour | `#00000000` | inactive fill; fully transparent = no pill |
| `active_bg` | colour | `#83e0f2` | active fill |
| `pill_margin_x` | int | bar's `pill_margin_x` | 0..31 px; inset of the active pill from its left/right edges |
| `pill_margin_y` | int | bar's `pill_margin_y` | 0..31 px; inset of the active pill from its top/bottom edges |

### weather

| Key | Type | Default | Notes |
|---|---|---|---|
| `url` | string | `https://wttr.in/?format=j1` | `wttr.in`-compatible JSON URL, fetched with `curl` |
| `interval` | int | `900` | refresh interval in seconds (clamped >= 60) |
| `unit` | string | `C` | selects `temp_F` from the `wttr.in` JSON when starting with `F`/`f` and `temp_C` otherwise (falling back to the other field if absent), and appends the unit string |
| `padding` | int | `10` | horizontal padding, px |
| `radius` | int | `4` | background corner radius, px |
| `fg` | colour | `#d4d4d4` | text colour |
| `bg` | colour | `""` | optional background fill |

The widget hides itself while no data is available and needs `curl`.

### sysmon

| Key | Type | Default | Notes |
|---|---|---|---|
| `show` | string | `cpu,ram,gpu,vram,temp` | items to display; each token is substring-matched against `cpu`, `ram`, `gpu`, `vram`, `temp` and drawn in that fixed order (a token containing `vram` also contains `ram`) |
| `dd_columns` | int | `0` | Overview CPU-core columns: `0` = auto (1 column for ≤ 8 CPUs, 2 for 9–32, 3 for 33–64, 4 for 65–256; `MAX_CPU = 256`), or `1`..`4` fixed (clamped) |
| `padding` | int | `10` | horizontal padding, px |
| `radius` | int | `4` | background corner radius, px |
| `fg` | colour | `#d4d4d4` | text colour |
| `bg` | colour | `""` | optional background fill |
| `label_cpu` | string | `C` | prefix before the CPU percentage |
| `label_ram` | string | `M` | prefix before the RAM percentage |
| `label_gpu` | string | `G` | prefix before the GPU percentage |
| `label_vram` | string | `V` | prefix before the VRAM usage |
| `label_temp` | string | `T` | prefix before the temperature |

The drop-down opens on the **Overview** tab. **Task Manager** is built in and
has no extra options: it defaults to comm grouping ON and CPU-descending sort,
refreshes once a second while open, samples `/proc` and keeps the process table
only while that tab is visible, and disarms a pending **Confirm?** kill after
3 seconds (see [Widgets](Widgets.md#sysmon) for the controls).

### notifications

Bell icon with an unread counter — see [Notifications](Notifications.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `padding` | int | `6` | horizontal padding, px |
| `radius` | int | `4` | background corner radius, px |
| `icon_size` | int | `16` | icon edge in px (clamped `8..64` at load; values below `16` are raised to `16` at measure/draw time) |
| `spacing` | int | `3` | gap between the bell and the counter, px |
| `icon` | string | `[notifications] icon`, else `bell` | icon file name from `icons-path`; empty value falls back |
| `fg` | colour | `#ffffff` | bell colour while there are unread notifications |
| `bg` | colour | `""` | optional background fill |
| `muted_fg` | colour | `#a0a0a0` | bell colour when everything is read |
| `badge_fg` | colour | `#e06c75` | unread counter colour |

There are no notifications preview options; left-clicking the bell opens the
notification centre, right-clicking the bell toggles Do Not Disturb (also
available via the header **DND** button), and while DND is active the bell and
unread badge render in muted colours (`muted_fg`). Sound alert options live in
`[notifications]` — see [Notifications](Notifications.md) and
[Configuration](Configuration.md#notifications).

## Bundled Lua widgets

Every key in `[widget.lua.<name>]` reaches the module as `opts.<key>`. In
addition to the module-specific options below, the host reads these shared
options for every Lua widget:

| Key | Type | Default | Notes |
|---|---|---|---|
| `padding` | int | `10` | horizontal padding, px |
| `fg` | colour | `#d4d4d4` | text colour |
| `bg` | colour | `""` | optional static background pill fill (overridden when `M.text()` returns a `{ bg = ... }` table) |
| `icon_size` | int | `16` | icon edge in px (clamped 8..64) |
| `spacing` | int | `4` | gap between icon and text, px (clamped >= 0) |
| `bg_radius` | int | `4` | corner radius of the background pill (0..32) |
| `bg_margin_x` | int | `0` | horizontal inset of the background pill (0..32) |
| `bg_margin_y` | int | `0` | vertical inset of the background pill (0..32) |
| `hover_bg` | colour | `#ffffff1a` | fill of a clickable drop-down row under the pointer |
| `opacity` | int | `100` | whole-widget opacity (`0`..`100`) |
| `bg_opacity` | int | inherits `[general] bg_opacity` | background pill opacity (`0`..`100`) |
| `dropdown_opacity` | int | inherits bar/general `dropdown_opacity` | whole drop-down opacity (`0`..`100`) |
| `dropdown_bg_opacity` | int | inherits bar/general `dropdown_bg_opacity` | drop-down background opacity (`0`..`100`) |

A module may ignore some of the shared options (noted below); the full module
contract, `M.icon()`, dynamic `M.text()` tables and drop-down rows are on
[Lua Widgets](Lua-Widgets.md), and each module has its own page.

### audio

`lua:audio` — default output sink volume, mute and sink picker (`pactl`). See
[Lua audio](Lua-audio.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `show_icon` | bool | `false` | draw the volume/mute icon before the text |
| `icon` | string | `volume` | unmuted icon name; while muted, `icon_mute` is used if set, else `icon` if it was set, else `mute` |
| `icon_mute` | string | `mute` | muted icon name (fallback order: `icon_mute` → `icon` → `mute`) |
| `label` | string | `no pactl` | text when `pactl` is unavailable or reports no volume |
| `step` | int | `5` | percentage step for mouse-wheel volume changes; drop-down sliders are continuous 0–150 % |

The bar keeps scroll-to-adjust and click-to-mute; the drop-down is a
**Master** card with a 0–150 % slider (mark at 100 %, `@warn` above it, value
text, mute button), an **Output Devices** card and an **Applications** card
with one slider per playing stream plus per-stream mute and, when several
output devices exist, a `⇄` button that expands the device list for routing.
Uses the shared options `padding`, `fg`, `icon_size`, `spacing` and `hover_bg`.

### audio_mic

`lua:audio_mic` — default input source volume, mute and source picker
(`pactl`). See [Lua audio_mic](Lua-audio_mic.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `show_icon` | bool | `false` | draw the microphone/mute icon before the text |
| `icon` | string | `mic` | unmuted icon name; while muted, `icon_mute` is used if set, else `icon` if it was set, else `mic_mute` |
| `icon_mute` | string | `mic_mute` | muted icon name (fallback order: `icon_mute` → `icon` → `mic_mute`) |
| `label` | string | `no pactl` | text when `pactl` is unavailable or reports no volume |
| `step` | int | `5` | percentage step for mouse-wheel volume changes; drop-down sliders are continuous 0–150 % |

The bar keeps scroll-to-adjust and click-to-mute; the drop-down is a
**Master** card with a 0–150 % slider (mark at 100 %, `@warn` above it, value
text, mute button), an **Input Devices** card and a **Recording** card with
one slider per recording stream plus per-stream mute and, when several input
devices exist, a `⇄` button that expands the device list for routing. Uses the
shared options `padding`, `fg`, `icon_size`, `spacing` and `hover_bg`.

### clock_extra

`lua:clock_extra` — date and time with seconds; left click toggles 12 h/24 h.
See [Lua clock_extra](Lua-clock_extra.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `format` | string | `%a %d %b %H:%M:%S` (24 h) / `%a %d %b %I:%M:%S %p` (12 h) | custom `os.date`/`strftime` format; overrides the 12 h/24 h toggle |

Uses `padding` and `fg`; accepts `icon_size`, `spacing`, `show_icon` and
`hover_bg` but has no visible effect on this text-only widget.

### cpu_temp

`lua:cpu_temp` — hottest hwmon `temp*_input` sensor, no external tools. See
[Lua cpu_temp](Lua-cpu_temp.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `label` | string | `T` | prefix before the temperature |
| `path` | string | (auto) | explicit sysfs file to read instead of scanning hwmon |

Uses `padding` and `fg`; `icon_size`, `spacing`, `show_icon` and `hover_bg`
are unused.

### hello

`lua:hello` — minimal example that cycles greetings on left click. See
[Lua hello](Lua-hello.md).

The module reads no options of its own. Uses `padding` and `fg`; `icon_size`,
`spacing` and `hover_bg` have no effect (the drop-down uses informational
lines only).

### launcher

`lua:launcher` — application launcher with favorites. See
[Lua launcher](Lua-launcher.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `label` | string | `apps` | bar text |
| `max_chars` | int | `16` | truncate the bar text (UTF-8 safe) |
| `show_icon` | bool | `false` | draw the launcher icon |
| `icon` | string | `launcher` | icon file name from `icons-path` |
| `cmd` | string | — | full "All applications" command; highest precedence |
| `launcher` | string | — | launcher program used when `cmd` is unset |
| `launcher_args` | string | `""` | arguments appended to `launcher` |
| `favorites` | string | `""` | comma-separated favorites; entries with a space or `/` run as raw commands, bare names use `gtk-launch` |
| `title` | string | `Launcher` | drop-down title |

Command precedence: `cmd` > `launcher` (+ `launcher_args`) > default
`rofi -show drun`. Uses the shared options `padding`, `fg`, `icon_size`,
`spacing` and `hover_bg`.

### layout

`lua:layout` — per-tag MangoWM layout switcher. See
[Lua layout](Lua-layout.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `layouts` | string | `tile,scroller,monocle,grid,deck,dwindle,fair` | comma-separated layout names for click/scroll cycling and the drop-down; must match `get layouts` |
| `monitor` | string | focused monitor | monitor name whose active tag is shown |
| `show_icon` | bool | `false` | show the current layout's icon before the name |
| `icon` | string | per-layout | pin a fixed icon name when `show_icon = true` |
| `icon_only` | bool | `false` | show only the per-layout icon (drawn even without `show_icon = true`) |

Uses the shared options `padding`, `fg`, `icon_size`, `spacing` and
`hover_bg`; it reads no `label` option.

### mpris

`lua:mpris` — MPRIS media player widget (`playerctl`, with a `gdbus`
fallback). See [Lua mpris](Lua-mpris.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `show_icon` | bool | `false` | draw the play/pause icon |
| `icon` | string | — | single icon override for both states |
| `icon_play` | string | `play` | icon while Playing (precedence: `icon_play` → `icon` → `play`) |
| `icon_pause` | string | `pause` | icon while Paused (precedence: `icon_pause` → `icon` → `pause`) |
| `player` | string | auto | preferred player name or bus name; when set, overrides drop-down selection on the next refresh while that player is Playing/Paused, otherwise the first Playing (then Paused) player is shown |
| `label` | string | `Nothing playing` | text when nothing is playing |
| `max_chars` | int | `28` | maximum text length; a cut title gets a trailing `…` |

When a track is Playing or Paused, the bar label is flanked by inline `‹`
(previous) and `›` (next) controls; between them it shows `Title — Artist`
(or title, artist or player name if fields are missing). The grouped-card
drop-down is 320 px wide and has a **Now Playing** card (artwork or fallback
icon, title, artist), a **Playback** card (seek slider disabled unless
`CanSeek`, with elapsed/total time; **Prev**, **Play**/**Pause**, **Next** and
danger-styled **Stop** buttons) and a **Players** card listing every player
with the active one marked. While open on a Playing player the seek position
refreshes once a second; dragging the slider pauses position updates until
release. Uses the shared options `padding`, `fg`, `icon_size`, `spacing` and
`hover_bg`.

### network

`lua:network` — NetworkManager status and connection picker (`nmcli`). See
[Lua network](Lua-network.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `label` | string | `no nmcli` | text when `nmcli` is unavailable or returns nothing |
| `max_chars` | int | `24` | truncate the bar text (UTF-8 safe) |
| `show_icon` | bool | `false` | draw a state icon |
| `icon_wifi` | string | `wifi` | wifi icon (beats `icon`) |
| `icon_ethernet` | string | `ethernet` | wired icon (beats `icon`) |
| `icon_offline` | string | `offline` | offline icon (beats `icon`) |
| `icon` | string | — | single icon override for all states |
| `max_profiles` | int | `6` | maximum inactive saved connections in the drop-down |
| `max_wifi` | int | `8` | maximum nearby wifi networks in the drop-down |

Uses the shared options `padding`, `fg`, `icon_size`, `spacing` and
`hover_bg`.

### pomodoro

`lua:pomodoro` — pure-Lua 25/5 pomodoro timer, left click starts/pauses. See
[Lua pomodoro](Lua-pomodoro.md).

The module reads no options of its own. Uses `padding` and `fg`; `label`,
`icon`, `show_icon`, `icon_size`, `spacing` and `hover_bg` have no effect.

### power

`lua:power` — power/session menu, optionally showing battery percentage. See
[Lua power](Lua-power.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `show_battery` | bool | `false` | show the battery percentage when readable |
| `label` | string | `power` | bar text; with `show_battery = true` and a readable battery, the text becomes `label` + space + `<n>%` when `label` is set, otherwise just `<n>%` |
| `max_chars` | int | `16` | truncate the bar text (UTF-8 safe) |
| `show_icon` | bool | `false` | draw the power icon |
| `icon` | string | `power` | icon file name from `icons-path` |
| `title` | string | `Session` | drop-down title |
| `cmd_lock` | string | `loginctl lock-session` | Lock command |
| `cmd_logout` | string | `loginctl terminate-session "$XDG_SESSION_ID"` | Log out command |
| `cmd_suspend` | string | `systemctl suspend` | Suspend command |
| `cmd_reboot` | string | `systemctl reboot` | Reboot command |
| `cmd_shutdown` | string | `systemctl poweroff` | Shutdown command |

Uses the shared options `padding`, `fg`, `icon_size`, `spacing` and
`hover_bg`.

### quickmenu

`lua:quickmenu` — drop-down-only keybinding cheatsheet. See
[Lua quickmenu](Lua-quickmenu.md).

| Key | Type | Default | Notes |
|---|---|---|---|
| `label` | string | `menu` | bar text |

Uses `padding` and `fg`; there is no icon, click or scroll handler, and
`icon_size`, `spacing`, `show_icon` and `hover_bg` are accepted but unused.

## Example

```toml
[bar-1]
left = ["taglist"]
center = ["taskbar"]
right = ["clock", "sysmon", "tray", "notifications"]

[widget.taglist]
tag_width = 26
spacing = 2
active_bg = "#83e0f2"

[widget.taskbar]
clients = "monitor"
show = "both"
preview = "click"

[widget.clock]
format = "%a %d %b %H:%M"
alt_format = "%H:%M:%S"
calendar = true
monday_first = false

[widget.lua.cpu_temp]
label = "CPU"

[widget.lua.audio]
show_icon = true
```
