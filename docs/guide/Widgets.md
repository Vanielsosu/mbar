# Widgets

Widgets are referenced by type name in a bar's `left`/`center`/`right` lists:

```toml
[bar-1]
left = ["taglist"]
center = ["taskbar"]
right = ["clock", "sysmon", "tray", "notifications"]
```

The same type can appear in several bars; a bar entry can also be a
[`pill-NAME`](#pill-name-containers) container or a custom Lua widget,
`"lua:<name>"` (see [Lua Widgets](Lua-Widgets.md)). Every option, its default
and accepted values live in **[Widget-Options](Widget-Options.md)** — this page
only describes what each widget does.

Common click semantics: left click does the main action, right click the
secondary one, scroll where documented.

All built-in drop-downs (clock, keyboard, tray, notifications, sysmon, the
taskbar's quick menu) and the bundled Lua mixers/player use the same grouped-card layout:
a modal popup with rounded cards, small section headings, hovered rows, scroll
bars when content overflows and a title bar. Its colours are controlled by the
`@dd_*`, `@card_*`, `@danger*` and `@warn` palette tokens documented in
[Configuration](Configuration.md#colour-palettes-and-colours). Sliders support
click-to-set, drag, and `on_commit` actions once released; search boxes and
sliders keep the popup open and receive keys while active.

### Drop-down keyboard navigation

All interactive drop-downs share consistent keyboard navigation once opened:

- `Up`/`Down`, `j`/`k`, `Tab`/`Shift+Tab` — move focus through rows, controls
  and buttons.
- `Enter`/`Space` — activate the focused item (select a layout or menu entry,
  toggle mute on a slider, arm/confirm kill in sysmon Task Manager).
- `Left`/`Right` — adjust focused sliders, cycle `action_row` buttons, switch
  tabs (sysmon Overview / Task Manager) or step months in the clock calendar.
- `m` — toggle mute on a focused slider; `/` — focus the search box in sysmon
  Task Manager.
- `Esc` — close the drop-down (or clear/unfocus the Task Manager search box
  first when active).

Click- or keyboard-opened drop-downs stay open when the pointer leaves and
close only on `Esc`, clicking outside, or selecting an action. Hover previews
(`taglist` workspace minimaps and `taskbar` `preview = "hover"` popups) are the
exception: they open without requesting keyboard interactivity so hovering the
bar never steals keyboard focus from the active window, and they close after
`preview-autohide-delay` once the pointer leaves (set it to `0` to disable
auto-close).

### Bar hover tooltips

Resting the pointer over a bar widget for `[general] tooltip_delay_ms`
(default `400` ms; `0` disables tooltips) shows a lightweight non-interactive
tooltip above/beside the bar. Built-in tooltips are provided by `tray`,
`taskbar`, `sysmon`, `clock`, `weather`, `keyboard`, `caffeine` and
`notifications`, and are automatically delegated through `pill-NAME`
containers. Custom Lua widgets can provide tooltips via `M.tooltip(opts)` (see
[Lua Widgets](Lua-Widgets.md#module-contract)). Tooltips stay suppressed while
any drop-down or pointer drag is active.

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
needed); a hovered button is highlighted. Dragging a button past 6 px reorders
it within that taskbar widget for the current session (showing grab/grabbing
cursors and a 2 px insertion bar); releasing before 6 px performs a normal left
click. Right click opens a preview menu with a live window snapshot, the title
and **Close** (`killclient`) and **Hide**/**Restore** (`minimized` /
`restore_minimized`); middle click toggles minimise/restore. With
`preview = "hover"` the menu opens after the configured delay, closes after
`preview-autohide-delay` once the pointer leaves the button and menu (`0`
disables auto-close), and switches immediately when the pointer moves to
another taskbar button. Clicking the preview closes it.

Snapshots prefer native Wayland capture via `ext-image-copy-capture-v1`
(foreign-toplevel handle from `ext-foreign-toplevel-list-v1`, falling back to
output capture cropped to visible window bounds) and fall back to `grim` (see
[Installation](Installation.md)) when native capture is unavailable. A
stale-while-revalidate LRU thumbnail cache (up to 16 entries / 8 MiB, refreshed
after 2 s or when a window resizes) shows cached frames immediately while
fetching updates asynchronously. Without any available capture source, or when a
window is minimised or on another tag with no native handle, the preview box is
omitted and a compact menu with the app icon, title and a hint is shown. Icons
resolve via `icon_lookup_app()`: icon-theme names from the app id and title,
then a matching `.desktop` entry (`StartupWMClass`, file name, `Name`, `Exec`),
then Steam library artwork for `steam_app_<id>` windows or installed
`appmanifest` matches, and finally the `icon` fallback file. See
[Widget-Options](Widget-Options.md#taskbar).

## tray

StatusNotifierItem host — see [Tray](Tray.md) for watcher/observer behaviour,
collapsible mode, drag-to-reorder, menus and troubleshooting, and
[Widget-Options](Widget-Options.md#tray) for the widget options. The item under
the pointer is highlighted. Dragging an icon past 6 px reorders it within that
tray widget for the current session without disturbing hidden/unpinned items;
in collapsible mode, a toggle button folds unpinned icons while keeping `pinned`
entries visible. `com.canonical.dbusmenu` takes priority over native
`ContextMenu`: when an item exposes a dbusmenu (Steam, EasyEffects, Discord,
…), both left and right clicks open its menu as a bar drop-down; otherwise left
click calls `Activate` and right click calls `ContextMenu` (when supported).
The menu uses grouped cards: a header card with the item title, a menu-items
card with hovered rows, separators, dimmed disabled entries and `▸` submenu
arrows, and an `‹ Back` header when inside a submenu. Empty menus show
`No items`.

## clock

Unified date/time widget (replaces the removed `date` widget in `v0.9.0`). Shows
the current date/time (`format` defaults to `"%a %d %b %H:%M"`) and, when
`calendar = true` (default), opens a month calendar on left click; click again
to close. In the calendar `<` / `>` switch months (resetting to the current
month when closed), `monday_first` changes the first column, and `alt_format`
(default `"%H:%M:%S"`) renders a secondary footer line below the grid. The
calendar is a single rounded card: month header with hoverable `‹`/`›` buttons,
a separator, weekday row and day grid with today highlighted in the accent
colour; the optional footer is a second card below it. Popup height is 308 px
with the footer and 268 px without it (previously 262 / 236 px). Tick
scheduling parses `strftime` specifiers while ignoring escaped `%%`: second
specifiers tick every second, minute/hour specifiers tick on each wall-clock
minute boundary, and date-only formats tick at midnight so it never drifts
behind the system clock. See [Widget-Options](Widget-Options.md#clock).

## pill-NAME containers

Define a `[pill-NAME]` section to group multiple widgets (built-in or
`lua:<name>`, non-nested) inside a single rounded capsule, then place
`"pill-NAME"` in any bar's `left`, `center` or `right` list:

```toml
[bar-1]
bg_opacity = 0
right = ["pill-right"]

[pill-right]
widgets = ["clock", "tray"]
background = "#202020"
round = 12
padding = 8
spacing = 6
```

Children retain their own options, hover pills, drop-down anchoring, ticks,
StateBus updates and drag-to-reorder behaviour. Full key table and validation
rules live in [Configuration](Configuration.md#pill-name).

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
entry. Up to 16 layouts are supported. The picker is a single grouped card
titled **Keyboard layout**: the active layout is marked with an accent `●`,
rows highlight on hover, and selecting one closes the popup; see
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
(sampled once per second and shared across bars/monitors). On the bar, `style`
switches between `"text"` (numeric labels, default), `"bars"` (inline vertical
bar meters) and `"sparkline"` (rolling history sparklines). Data comes from
`/proc/stat` (total and per-core), `/proc/meminfo`, DRM sysfs
(`gpu_busy_percent`, VRAM used/total, frequency) and
`/sys/class/hwmon/*/temp*_input` (the hottest sensor plus named hwmon
readings).

Left click opens a grouped-card drop-down with two tabs:

- **Overview** (default) — CPU card (total %, rolling CPU usage sparkline,
  average frequency, CPU package temperature, and per-core bars in 1–4
  columns), Memory card (used/total GiB, percent, and rolling memory usage
  sparkline), one card per detected AMD/Intel GPU (core utilisation or clock,
  frequency, temperature and VRAM when available), and a Sensors card listing
  the remaining non-duplicate hwmon readings. The overview scrolls with the wheel when its
  cards do not fit. `dd_columns` selects 1–4 CPU-core columns; `0` (default)
  picks automatically: up to 8 CPUs uses 1 column, up to 32 uses 2, up to 64
  uses 3, and more uses 4 (up to 256 CPUs).
- **Task Manager** — a live process table from `/proc` with a search box, comm
  grouping and CPU/RAM/Name sorting. Search filters the process `comm`
  case-insensitively (UTF-8; `Esc` clears it while focused, `Backspace`
  deletes, `Ctrl+Backspace`/`Ctrl+U` clear); the box starts focused when the
  tab opens and focus ends when you click elsewhere. The **Group: ON/OFF**
  control merges processes with the same `comm` and sums their CPU/RAM (default
  ON; grouped rows show `comm (count)`). Click **Name**, **RAM** or **CPU %** to
  sort; clicking the active column reverses the order (default CPU descending;
  CPU colour turns warning at 30 % and danger at 80 %). Rows scroll with the
  wheel and each has a **Kill** button: the first left click arms it as
  **Confirm?** for 3 seconds, a second left click sends `SIGTERM`, and a right
  click on an armed row sends `SIGKILL`. With grouping ON the signal goes to
  every PID in the group; with grouping OFF it targets the single PID. Changing
  the search, grouping or sort, switching tab, closing, rebuilding the view or
  letting the confirmation expire disarms it; clicking a different **Kill**
  button re-arms it for that row. `/proc` is scanned and the process table is
  kept only while the Task Manager tab is open on the screen; switching back
  to Overview, closing the drop-down or destroying the widget frees it, and
  opening the tab samples immediately before the one-second refresh tick.

Parsing and refresh happen only while a bar uses the widget; labels and colours
are documented in [Widget-Options](Widget-Options.md#sysmon).

## notifications

Bell with an unread counter that opens the notification-centre drop-down. Right
click the bell (or click the **DND** button in the drop-down header) to toggle
Do Not Disturb, muting alert sounds and dimming the bell/badge while keeping
history and toasts. The centre is laid out as a header card (**Notifications**
title, **DND** toggle and **Clear all** button) above a history card; an empty
centre shows `No notifications`. The server, sounds, history and centre rows
are documented in [Notifications](Notifications.md); widget options are in
[Widget-Options](Widget-Options.md#notifications) and popup styling in
[Toasts](Toasts.md).
