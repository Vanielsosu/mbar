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
matches, and finally the `icon` fallback file (default `app`).

## clock

Shows the current time and opens a month calendar on click; click again to
close. In the calendar `<` / `>` switch months, and `monday_first` changes the
first column. The widget re-ticks exactly on each wall-clock minute boundary,
so it never drifts behind the system clock.

## date

The same widget implementation rendered with a date format and ticking at
midnight. It opens the same month calendar as the clock; see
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
comes from `[widget.keyboard] layouts` (comma-separated, e.g. `"us,ru"`) or,
when empty, is read from MangoWM's config: the last `xkb_rules_layout` /
`xkb_rules_variant` pair in `mango_config` (default
`$XDG_CONFIG_HOME/mango/config.conf`, else `~/.config/mango/config.conf`),
following `source` and `source_optional` includes (including globs). If neither
yields a list, the drop-down shows a single "Next layout" entry. Up to 16
layouts are supported; see [Widget-Options](Widget-Options.md#keyboard).

## caffeine

Idle-inhibitor toggle using the compositor's `idle-inhibit-unstable-v1`
protocol; it keeps the screen from blanking while active. Click toggles it, and
the widget is highlighted while active. If the compositor does not support
idle-inhibit the glyph is drawn muted and a warning is printed once.

## weather

Fetches JSON from a `wttr.in`-compatible endpoint in the background and hides
itself while no data is available. `curl` is required; `interval` controls
refresh and `unit` is only a display suffix. See
[Widget-Options](Widget-Options.md#weather).

## sysmon

Shows CPU, RAM, GPU, VRAM and temperature readings selected with `show`. Data
comes from `/proc/stat` (total and per-core), `/proc/meminfo`, DRM sysfs
(`gpu_busy_percent`, VRAM used/total) and `/sys/class/hwmon/*/temp*_input` (the
hottest sensor plus named hwmon readings). Click opens a drop-down with the CPU
total and a per-core list; `dd_columns` controls the columns. Labels and
colours are documented in [Widget-Options](Widget-Options.md#sysmon).

## tray

StatusNotifierItem host — see [Tray](Tray.md) for watcher/observer behaviour,
menus and troubleshooting, and [Widget-Options](Widget-Options.md#tray) for the
widget options. The item under the pointer is highlighted. Left click activates
the item (`Activate`); right click opens its context menu — a native
`ContextMenu` when the item implements it, otherwise a `com.canonical.dbusmenu`
menu (Steam, EasyEffects, Discord, …) rendered as a drop-down.

## notifications

Bell with an unread counter that opens the notification-centre drop-down. The
server, history and centre rows are documented in
[Notifications](Notifications.md); widget options are in
[Widget-Options](Widget-Options.md#notifications) and popup styling in
[Toasts](Toasts.md).
