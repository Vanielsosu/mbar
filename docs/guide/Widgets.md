# Widgets

Widgets are referenced by type name in a bar's `left`/`center`/`right` lists:

```toml
[bar-1]
left = ["taglist"]
center = ["taskbar"]
right = ["clock", "date", "sysmon", "tray", "notifications"]
```

The same type can appear in several bars. Options live in `[widget.<type>]`
and apply to that type everywhere; a bar entry can be a custom Lua widget with
`"lua:<name>"` (see [Lua Widgets](Lua-Widgets.md)).

Common click semantics: left click does the main action, right click the
secondary one, scroll where documented.

## taglist

Reads tags from MangoWM (`get all-monitors` + live `watch all-monitors`
stream), so it always matches the compositor — no tag count to configure.

| Key | Default | Description |
|---|---|---|
| `tags` | `""` | `""` = all tags; `"1,2,5"` = only these; `"5"` = first 5 |
| `tag_width` | `26` | width of a tag box |
| `spacing` | `2` | gap between boxes |
| `radius` | `4` | rounded corner radius |
| `active_bg` / `active_fg` | `#83e0f2` / `#201b14` | active tag |
| `inactive_bg` / `inactive_fg` | `#2a2a2a` / `#d4d4d4` | inactive tag |
| `urgent_bg` / `urgent_fg` | `#e06c75` / `#201b14` | tag with urgent client |
| `occupied_fg` | `#83e0f2` | colour of the occupation dot |
| `underline` | `false` | draw a short rounded underline on the active tag |
| `underline_height` | `2` | underline thickness in pixels (1..6) |
| `underline_color` | `active_bg` | underline colour |
| `border` | `false` | draw a 1px rounded outline around the active tag |
| `border_color` | `#ffffff30` | outline colour |
| `pill_margin_x` / `pill_margin_y` | bar's `pill_margin_x` / `pill_margin_y` | inset of the tag pill from the tag's left/right edges (x) and the bar's top/bottom edges (y), 0..31 |

**Actions:** left click switches to the tag (`view`), right click toggles the
tag's visibility (`toggleview`), mouse wheel cycles to the previous/next tag
(wrapping). When a tag has clients a small dot indicates how many are visible.
The tag under the pointer is highlighted while the pointer is over it.

## taskbar

Window buttons from MangoWM's client list (updated by the live `watch
all-clients` stream).

| Key | Default | Description |
|---|---|---|
| `clients` | `monitor` | Which windows to list. `monitor` = all clients of this bar's output (minimized and other-tag windows included); `all` = same for every output; `visible` = only visible clients on every output; `visible-on-display` = only visible clients on this bar's output |
| `show` | `both` | `both`, `icon` or `text` |
| `max_width` | `220` | max button width (title is ellipsised) |
| `padding` | `6` | inner padding |
| `spacing` | `4` | gap between buttons |
| `radius` | `4` | corner radius |
| `icon_size` | `16` | icon edge in pixels, clamped to 8..64; icons are scaled to fit and centred in their box |
| `icon` | `app` | fallback icon file name (from `icons-path`) used when no application icon is found |
| `preview` | `click` | when to open the preview menu: `click` (right click) or `hover` (no click, after `preview_delay_ms`) |
| `preview_delay_ms` | `350` | hover delay before the preview opens |
| `bg` / `active_bg` | `#3a3a3aff` / `#4a4a4aff` | normal / focused button |
| `fg` / `active_fg` | `#ffffff` / `#ffffff` | text colours |
| `underline` | `false` | draw a rounded underline along the bottom of the focused window's button |
| `underline_height` | `2` | underline thickness in pixels (1..6) |
| `underline_color` | `active_fg`, else `#83e0f2` | underline colour |
| `pill_margin_x` / `pill_margin_y` | bar's `pill_margin_x` / `pill_margin_y` | inset of a window button's pill from its left/right edges (x) and the bar's top/bottom edges (y), 0..31 |

The button under the pointer is highlighted while the pointer is over it.

**Actions:** left click focuses the window (mbar first focuses the window's
monitor and switches to its tag if needed); right click opens a drop-down with
a live window preview, the window title and two actions — **Close**
(`killclient`) and **Hide** (`minimized`); middle click minimises the window
directly. With `preview = "hover"` the same menu opens when the pointer rests
on a button, and closes when it leaves the bar and the menu.

The preview is captured with `grim` (optional dependency, see
[Installation](Installation.md)). When a capture is not possible (no `grim`,
window minimised or on another tag) the preview box is omitted and a compact
menu with the app icon, title and a hint is shown instead.

Icons are resolved by `icon_lookup_app()`: first the app id and window title as
icon-theme names, then a matching `.desktop` entry (`StartupWMClass`, file name,
`Name` or `Exec`; covers apps such as Thunar and osu!), then Steam library
artwork for `steam_app_<id>` windows or titles matching an installed
`appmanifest`, and finally the `icon` fallback file (default `app`) — so even
windows without any theme/desktop icon show a recognisable button.

## clock

| Key | Default | Description |
|---|---|---|
| `format` | `%H:%M` | `strftime` format |
| `padding` | `10` | horizontal padding |
| `fg` | `#d4d4d4` | text colour |
| `monday_first` | `false` | start the week on Monday in the calendar |

**Actions:** click opens a month calendar drop-down; click again to close.
In the drop-down `<` / `>` switch months. The clock re-ticks exactly on each
wall-clock minute boundary, so it never drifts behind the system clock.

## date

| Key | Default | Description |
|---|---|---|
| `format` | `%a %d %b` | `strftime` format |
| `padding` | `10` | horizontal padding |
| `fg` | `#d4d4d4` | text colour |

**Actions:** click opens the same month calendar drop-down as the clock.

## keyboard

Current keyboard layout, pushed by the compositor's `watch keyboardlayout`
mmsg stream and updated immediately when the layout changes. If that stream is
unavailable the widget falls back to polling `get keyboardlayout` every
`interval_ms`.

| Key | Default | Description |
|---|---|---|
| `format` | `short` | `short` compacts `"English (US)"` to `US` (unknown layouts to their first two letters); `full` shows the layout string unchanged |
| `padding` | `6` | horizontal padding |
| `spacing` | `4` | gap between the icon and the text |
| `radius` | `4` | rounded corner radius |
| `show_icon` | `false` | draw the keyboard icon |
| `show_text` | `true` | draw the layout label |
| `icon` | `keyboard` | icon file name from `icons-path` used when `show_icon = true` |
| `glyph` | `U+F11C` | Nerd Font glyph fallback if the icon file is missing |
| `icon_size` | `16` | icon edge in pixels, clamped to 8..64 |
| `fg` | `#ffffff` | text colour |
| `bg` | `""` (transparent) | background |
| `interval_ms` | `500` | fallback poll interval in ms (clamped to >= 100), used only while the watch stream is unavailable |

The widget only starts querying/polling once a bar actually uses it.

## caffeine

Idle-inhibitor toggle — keeps the screen from blanking while a video plays,
using the compositor's `idle-inhibit-unstable-v1` protocol.

| Key | Default | Description |
|---|---|---|
| `padding` | `6` | horizontal padding |
| `radius` | `4` | corner radius |
| `icon` | `caffeine` | icon file name from `icons-path` (tinted with `fg` / `active_fg`) |
| `glyph` | `U+F0F4` | Nerd Font glyph fallback if the icon file is missing |
| `show_text` | `false` | also draw `text` next to the icon |
| `text` | `caffeine` | label used when `show_text = true` |
| `icon_size` | `16` | icon edge in pixels |
| `fg` / `active_fg` | `#d4d4d4` / `#83e0f2` | disabled / active colours |
| `bg` / `active_bg` | `#2a2a2a` / `#3a3a3a` | disabled / active background |
| `pill_margin_x` / `pill_margin_y` | bar's `pill_margin_x` / `pill_margin_y` | inset of the active pill from the widget's left/right edges (x) and the bar's top/bottom edges (y), 0..31 |

**Actions:** click toggles the idle inhibitor; the widget highlights while
active. If the compositor does not support idle-inhibit the glyph is drawn
muted and a warning is printed once.

## weather

Fetches JSON from a `wttr.in`-compatible endpoint in the background.

| Key | Default | Description |
|---|---|---|
| `url` | `https://wttr.in/?format=j1` | JSON URL |
| `interval` | `900` | refresh interval in seconds (min. 60) |
| `unit` | `C` | `C` or `F` |
| `padding` | `10` | horizontal padding |
| `fg` | `#d4d4d4` | text colour |

The widget hides itself while no data is available; `curl` must be installed.

## sysmon

| Key | Default | Description |
|---|---|---|
| `show` | `cpu,ram,gpu,vram,temp` | comma-separated items to display |
| `dd_columns` | `0` | per-core columns in the drop-down: `0` = auto, `1`..`4` fixed |
| `padding` | `10` | horizontal padding |
| `fg` | `#d4d4d4` | text colour |
| `label_cpu` / `label_ram` / `label_gpu` / `label_vram` / `label_temp` | `C` / `M` / `G` / `V` / `T` | prefixes |

Data sources: `/proc/stat` (CPU, per-core), `/proc/meminfo` (RAM), DRM sysfs
(`gpu_busy_percent`, VRAM used/total) and `/sys/class/hwmon/*/temp*_input`
(temperatures; the hottest sensor plus named hwmon readings).

**Actions:** click opens a drop-down with the CPU total and a per-core load
list; with many threads the list is split into columns automatically.

## tray

StatusNotifierItem host — see [Tray](Tray.md).

| Key | Default | Description |
|---|---|---|
| `padding` | `6` | horizontal padding |
| `spacing` | `8` | gap between icons |
| `icon_size` | `16` | preferred icon edge in pixels (at least 16); icons are scaled, premultiplied and centred in their slot |
| `preview` | `click` | when to open the preview menu: `click` (right click) or `hover` (no click, after `preview_delay_ms`) |
| `preview_delay_ms` | `350` | hover delay before the preview opens |

The tray item under the pointer is highlighted while the pointer is over it.

**Actions:** left click activates the item (`Activate`); right click opens its
context menu — a native `ContextMenu` when the item implements it, otherwise a
menu loaded over `com.canonical.dbusmenu` (Steam, EasyEffects, Discord, …) and
rendered as a drop-down.

## notifications

Bell icon with an unread counter; opens a notification-centre drop-down. See
[Notifications](Notifications.md).

Each drop-down row shows the notification icon (28×28 px; raw `image-data`
avatars are clipped to a circle, application icons are drawn as-is), the app
name and age, the summary, and a body preview wrapped to at most two lines with
an ellipsis. A coloured stripe on the left marks the urgency.

| Key | Default | Description |
|---|---|---|
| `padding` | `6` | horizontal padding |
| `icon_size` | `16` | icon edge in pixels |
| `icon` | `[notifications] icon` or `bell` | icon file name from `icons-path` |
| `fg` | `#ffffff` | bell colour while there are unread notifications |
| `muted_fg` | `#a0a0a0` | bell colour when everything is read |
| `badge_fg` | `#e06c75` | unread counter colour |
| `spacing` | `3` | gap between the bell and the counter |
| `preview` | `click` | when to open the preview menu: `click` (right click) or `hover` (no click, after `preview_delay_ms`) |
| `preview_delay_ms` | `350` | hover delay before the preview opens |
