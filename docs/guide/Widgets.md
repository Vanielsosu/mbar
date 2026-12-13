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

Reads tags from MangoWM (`get all-monitors` + live watch stream), so it always
matches the compositor — no tag count to configure.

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

**Actions:** left click switches to the tag (`view`), right click toggles the
tag's visibility (`toggleview`), mouse wheel cycles to the previous/next tag
(wrapping). When a tag has clients a small dot indicates how many are visible.

## taskbar

Window buttons from MangoWM's client list.

| Key | Default | Description |
|---|---|---|
| `clients` | `monitor` | Which windows to list. `monitor` = all clients of this bar's output (minimized and other-tag windows included); `all` = same for every output; `visible` = only visible clients on every output; `visible-on-display` = only visible clients on this bar's output |
| `show` | `both` | `both`, `icon` or `text` |
| `max_width` | `220` | max button width (title is ellipsised) |
| `padding` | `6` | inner padding |
| `spacing` | `4` | gap between buttons |
| `radius` | `4` | corner radius |
| `icon_size` | `16` | icon edge in pixels |
| `bg` / `active_bg` | `#3a3a3aff` / `#4a4a4aff` | normal / focused button |
| `fg` / `active_fg` | `#ffffff` / `#ffffff` | text colours |

**Actions:** left click focuses the window (mbar first focuses the window's
monitor and switches to its tag if needed); right click opens a drop-down with
a live window preview, the window title and two actions — **Close**
(`killclient`) and **Hide** (`minimized`); middle click minimises the window
directly. The preview is captured with `grim` (optional dependency, see
[Dependencies](Installation.md)); without `grim` the app icon is shown instead.
Icons are resolved from the app id via the icon theme.

## clock

| Key | Default | Description |
|---|---|---|
| `format` | `%H:%M` | `strftime` format |
| `padding` | `10` | horizontal padding |
| `fg` | `#d4d4d4` | text colour |
| `monday_first` | `false` | start the week on Monday in the calendar |

**Actions:** click opens a month calendar drop-down; click again to close.
In the drop-down `<` / `>` switch months.

## date

| Key | Default | Description |
|---|---|---|
| `format` | `%a %d %b` | `strftime` format |
| `padding` | `10` | horizontal padding |
| `fg` | `#d4d4d4` | text colour |

**Actions:** click opens the same month calendar drop-down as the clock.

## caffeine

Idle-inhibitor toggle — keeps the screen from blanking while a video plays,
using the compositor's `idle-inhibit-unstable-v1` protocol.

| Key | Default | Description |
|---|---|---|
| `padding` | `6` | horizontal padding |
| `radius` | `4` | corner radius |
| `icon` | `` `` (coffee glyph) | Nerd Font glyph shown when disabled |
| `show_text` | `false` | also draw `text` next to the icon |
| `text` | `caffeine` | label used when `show_text = true` |
| `icon_size` | `16` | glyph size in pixels |
| `fg` / `active_fg` | `#d4d4d4` / `#83e0f2` | disabled / active colours |
| `bg` / `active_bg` | `#2a2a2a` / `#3a3a3a` | disabled / active background |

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
| `icon_size` | `16` | icon edge in pixels |

**Actions:** left click activates the item (`Activate`); right click opens its
context menu — a native `ContextMenu` when the item implements it, otherwise a
menu loaded over `com.canonical.dbusmenu` (Steam, EasyEffects, Discord, …) and
rendered as a drop-down.

## notifications

Bell with an unread counter; opens a notification-centre drop-down. See
[Notifications](Notifications.md).

| Key | Default | Description |
|---|---|---|
| `padding` | `6` | horizontal padding |
| `icon_size` | `16` | icon edge in pixels |
