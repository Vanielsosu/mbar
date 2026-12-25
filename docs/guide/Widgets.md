# Widgets

Widgets are referenced by type name in a bar's `left`/`center`/`right` lists:

```toml
[bar-1]
left = ["taglist"]
center = ["taskbar"]
right = ["clock", "date", "sysmon", "tray", "notifications"]
```

The same type can appear in several bars; a bar entry can also be a custom Lua
widget, `"lua:<name>"` (see [Lua Widgets](Lua-Widgets.md)). Every option, its
default and accepted values live in **[Widget-Options](Widget-Options.md)** —
this page only describes what each widget does.

Common click semantics: left click does the main action, right click the
secondary one, scroll where documented.

## taglist

Reads tags from MangoWM (`get all-monitors` plus the live `watch all-monitors`
stream), so it always matches the compositor; there is no tag count to
configure. `tags` optionally narrows the displayed set (`"1,2,5"` or the first
`"5"`).

**Actions:** left click switches to the tag (`view`), right click toggles its
visibility (`toggleview`), and the wheel cycles to the previous/next tag
(wrapping). A dot counts the tag's visible clients, and the tag under the
pointer is highlighted. Optional `underline`/`border` decorate the active tag.

With `preview` enabled, resting on a tag opens a workspace geometry minimap
with window rectangles and app icons. Moving to another tag switches the
preview, and clicking a window inside it switches to that tag and focuses the
window. Preview timing and width are described in
[Widget-Options](Widget-Options.md#taglist).

## taskbar

Window buttons built from MangoWM's client list (live `watch all-clients`
stream). `clients` chooses between this output's clients (including minimised
and other-tag windows), all outputs, or visible-only variants.

**Actions:** left click focuses the window (switching monitor/tag first when
needed); a hovered button is highlighted. Right click opens a preview menu with
a live window snapshot, the title and **Close** (`killclient`) and
**Hide**/**Restore** (`minimized` / `restore_minimized`); middle click toggles
minimise/restore. With `preview = "hover"` the menu opens after the configured
delay, closes after `preview-autohide-delay` once the pointer leaves the button
and menu, and switches immediately when the pointer moves to another taskbar
button. Clicking the preview closes it.

The snapshot uses `grim` (see [Installation](Installation.md)); without it, or
when the window is minimised or on another tag, the preview box is omitted and
a compact menu with the app icon, title and a hint is shown. Icons resolve via
`icon_lookup_app()`: icon-theme names from the app id and title, then a matching
`.desktop` entry (`StartupWMClass`, file name, `Name`, `Exec`), then Steam
library artwork for `steam_app_<id>` windows or installed `appmanifest`
matches, and finally the `icon` fallback file. See
[Widget-Options](Widget-Options.md#taskbar).

## tray

StatusNotifierItem host — see [Tray](Tray.md) for watcher/observer behaviour,
menus and troubleshooting, and [Widget-Options](Widget-Options.md#tray) for the
widget options. The item under the pointer is highlighted.
`com.canonical.dbusmenu` takes priority over native `ContextMenu`: when an item
exposes a dbusmenu (Steam, EasyEffects, Discord, …), both left and right clicks
open its menu as a bar drop-down; otherwise left click calls `Activate` and
right click calls `ContextMenu` (when supported).

## clock

Shows the current time and opens a month calendar on click; click again to
close. In the calendar `<` / `>` switch months, and `monday_first` changes the
first column. The widget re-ticks on each wall-clock minute boundary by default
(or every second when `format` contains `%S`, `%T` or `%X`), so it never drifts
behind the system clock. See [Widget-Options](Widget-Options.md#clock).

## date

The same widget implementation rendered with a date format, ticking at midnight
by default — or every second when `format` contains `%S`, `%T` or `%X`. It opens
the same month calendar as the clock; see
[Widget-Options](Widget-Options.md#date) for its options.

## keyboard

Shows the current keyboard layout. The compositor pushes it on `watch
keyboardlayout`, so changes appear immediately; if that stream is unavailable
the widget polls `get keyboardlayout` at `interval_ms` and only starts once a
bar uses it. `format = "short"` compacts `"English (US)"` to `US` (unknown
layouts to their first two letters), `full` shows the layout string unchanged.

Left click or scrolling up cycles to the next layout (`switch_keyboard_layout`,
handled natively by MangoWM); scrolling down targets the previous layout using
MangoWM's 1-based index (`switch_keyboard_layout,<1..N>`). Middle or right click
opens a drop-down listing the known layouts with the active one marked; click a
row to select it directly (`switch_keyboard_layout,<1..N>`). The layout list
comes from `[widget.keyboard] layouts` or, when empty, is read from MangoWM's
config (`mango_config`, following `source` and `source_optional` includes and
globs). If neither yields a list, the drop-down shows a single "Next layout"
entry. Up to 16 layouts are supported; see
[Widget-Options](Widget-Options.md#keyboard).

## caffeine

Idle-inhibitor toggle using the compositor's `idle-inhibit-unstable-v1`
protocol; it keeps the screen from blanking while active, and its active state
survives config reloads. Click toggles it, and the widget is highlighted while
active. If the compositor does not support idle-inhibit the glyph is drawn muted
and a warning is printed once. See [Widget-Options](Widget-Options.md#caffeine).

## weather

Fetches JSON from a `wttr.in`-compatible endpoint in the background (shared
across bars/monitors using the same URL and unit) and hides itself while no data
is available. `curl` is required; `interval` controls refresh. When `unit`
starts with `F` or `f`, the widget reads `temp_F` from the JSON response;
otherwise it reads `temp_C` (falling back to the other field if absent) and
appends the unit string. Left click triggers an immediate refresh. See
[Widget-Options](Widget-Options.md#weather).

## sysmon

Shows CPU, RAM, GPU, VRAM and temperature readings selected with `show`
(sampled once per second and shared across bars/monitors). Data comes from
`/proc/stat` (total and per-core), `/proc/meminfo`, DRM sysfs
(`gpu_busy_percent`, VRAM used/total) and `/sys/class/hwmon/*/temp*_input` (the
hottest sensor plus named hwmon readings). Click opens a drop-down showing total
CPU %, per-core load bars (`dd_columns`), RAM %, GPU %, VRAM used/total GiB, max
temperature and up to 4 named `hwmon` sensor rows. Labels and colours are
documented in [Widget-Options](Widget-Options.md#sysmon).

## notifications

Bell with an unread counter that opens the notification-centre drop-down. The
server, history and centre rows are documented in
[Notifications](Notifications.md); widget options are in
[Widget-Options](Widget-Options.md#notifications) and popup styling in
[Toasts](Toasts.md).
