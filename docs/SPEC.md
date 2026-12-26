# mbar 0.2 redesign specification

Implementation contract for the widget/bar rewrite. Read this fully before coding.
Repository root: current directory. Build: `make` (current 0.10.0 deps — see
§12.20–§12.23: wayland-client wayland-cursor cairo pangocairo gdk-pixbuf-2.0
xkbcommon dbus-1 lua5.3/lua; optional runtime `curl` for weather and remote
artwork, `grim` fallback for previews, and `pw-play`/`paplay`/`aplay` for
notification sounds). C11, `-Wall -Wextra` must stay warning-free. (This
document started as the 0.2 redesign plan; §11–§12.23 record how the shipped
implementation evolved beyond it.)

## 1. Goals

1. Fix taglist bugs: scroll must not crash; clicking a tag must deterministically activate that tag
   on the taglist's own monitor; the number of tags is read from the compositor via IPC, never from
   config.
2. Taglist, taskbar and tray become widgets behind one widget interface.
3. Configurable number of bars (`bars = N`, `[bar-1] ... [bar-N]`, each with its own widget list and
   its own output). Per-monitor config sections are removed. A bar with `output = "all"` (or absent)
   is instantiated once per monitor.
4. Reusable drop-down menu library (layer-shell overlay surface owned by the panel).
5. Taskbar buttons focus the window on click (works across monitors and hidden tags).
6. New widgets: clock (drop-down = month calendar), date, weather (open-meteo via curl), sysmon
   (CPU/GPU/RAM/VRAM load + temperatures; drop-down = expanded stats incl. per-core load; every
   aspect configurable).

## 2. File layout

```
src/main.c            wiring: config load, wayland, bars per [bar-N], IPC refresh loop,
                      dbus pumping (notifications + tray), wallpaper, SIGINT/SIGTERM
src/config.c/.h       TOML-subset parser, [general] [bar-N] [widget.X] [wallpaper]
                      [wallpaper.MONITOR] [notifications], defaults + validation
src/widget.h          Widget struct + ops (init/measure/draw/click/scroll/tick/
                      dropdown_draw/dropdown_click/destroy)
src/widget.c          registry: widget_create(name, bar, conf), widget_free, option helpers
src/bar.c/.h          Bar: one layer-shell surface per (bar config, output); owns widget list;
                      layout left/center/right; routes pointer input; drop-down popup surface;
                      draws via render.c
src/wayland.c/.h      multi-output layer-surface wrapper (bars, drop-downs, wallpaper);
                      double-buffered shm, wl_surface frame callbacks, pointer/keyboard routing
src/render.c/.h       cairo/pango/gdk-pixbuf helpers (text, colors, images) shared by widgets
src/ipc.c/.h          one-shot IPC queries + dispatch (reconnect per query)
src/icon.c/.h         XDG icon-theme lookup with decode cache (used by taskbar + tray)
src/notify.c/.h       org.freedesktop.Notifications service + history ring
src/tray.c/.h         org.kde.StatusNotifierWatcher host/observer (StatusNotifierItem)
src/wallpaper.c/.h    per-monitor background surfaces + frame-synced transitions
src/widgets/          taglist.c taskbar.c tray.c clock.c date.c weather.c sysmon.c
                      notifications.c  (+ widget_int.h: bar_state/draw helpers)
```

The drop-down library is implemented as part of `bar.c` + `wayland.c` (popup layer
surface owned by the bar, `dd_*` callbacks) rather than a separate `src/dropdown.c`.
Lua scripting was dropped in 0.2: all extension points are now widgets and config.

`bar.c` replaces the old per-monitor framing in wayland.c/main.c. One `Wayland` surface per bar
instance. Bars register their own surface create/destroy; `wayland.c` exposes:

```c
struct Wayland *wayland_create(struct wl_display *dpy, struct wl_registry *reg, const char *output_name,
                               int layer, int anchor_edge /* top|bottom */, int width, int height,
                               int exclusive_zone, WaylandCallbacks *cb, void *user);
void wayland_destroy(struct Wayland *wl);
struct wl_buffer *wayland_acquire_buffer(struct Wayland *wl, uint32_t w, uint32_t h, void **data,
                                         size_t *stride);
void wayland_commit(struct Wayland *wl, struct wl_buffer *buf);
void wayland_set_exclusive_zone(struct Wayland *wl, int32_t zone);
bool wayland_pointer_inside(struct Wayland *wl);
```

Callbacks: `draw(cairo_t *cr, int w, int h)`, `click(uint32_t button, int x, int y)`,
`scroll(int axis, int delta)` (axis 0=vertical,1=horizontal; delta sign as in wl_pointer.axis),
`resize(int w, int h)`, `enter/leave`. Existing hidden-bar (transparent buffer) behaviour kept.

## 3. Config schema (TOML)

```toml
[general]
font = "JetBrainsMono Nerd Font 13"
refresh_interval_ms = 500        # IPC refresh
autohide = false
hide_delay_ms = 800

bars = 2                          # optional; defaults to number of [bar-N] sections

[bar-1]
output = "DP-1"                   # monitor name, or "all"/absent = every monitor
position = "top"                  # top|bottom|left|right
height = 32
layer = "top"                     # background|bottom|top|overlay
left = ["taglist"]
center = ["taskbar"]
right = ["clock", "date", "weather", "sysmon", "tray"]
background = "#201b14ff"
padding = 8                       # outer horizontal padding
spacing = 6                       # gap between widgets
exclusive = true
autohide = false                  # per-bar override of [general]

[bar-2]
output = "DP-2"
position = "bottom"
height = 28
center = ["tray"]
right = ["clock"]
background = "#1a1a1aff"

[widget.taglist]
mode = "index"                    # index|name|dot
# colors: active_fg active_bg occupied_empty_bg ... (reuse current names)
[widget.taskbar]
max_width = 200
[widget.clock]
format = "%H:%M"
calendar_first_weekday = 1        # 0=Sunday
[widget.date]
format = "%a %d %b"
[widget.weather]
lat = 55.75
lon = 37.62
units = "metric"                  # metric|imperial
interval_sec = 900
location_label = ""
[widget.sysmon]
interval_ms = 1000
show_cpu = true
show_gpu = true
show_ram = true
show_vram = true
show_temps = true
cpu_temp_sensor = ""              # hwmon name, e.g. "k10temp"; empty = autodetect
gpu_temp_sensor = ""              # e.g. "amdgpu"
```

Rules: unknown keys are warnings, not errors. `[widget.X]` sections apply to every widget of that
type (per-widget keys not required). Old keys (`tag_count`, `[monitor.*]`, `tags.*`) must be accepted
as deprecated aliases silently ignored, or warned. `-p` (check config) must validate the new schema
and exit non-zero on errors; `-c FILE` selects config; default `~/.config/mango/panel.toml` or the
installed `/usr/share/mbar/config.toml` fallback (keep existing lookup logic).

## 4. Widget interface

```c
struct Bar;
struct Widget {
    char name[32];
    struct Bar *bar;
    const struct WidgetOps *ops;
    void *data;
    int x;            /* computed by bar layout */
    int width;
    int width_min;
    bool align_center; /* centre section widget */
};

struct WidgetOps {
    void (*init)(struct Widget *w);            /* create data from [widget.NAME] */
    int  (*measure)(struct Widget *w, int h);  /* intrinsic width */
    void (*draw)(struct Widget *w, cairo_t *cr, int x, int y, int h);
    bool (*click)(struct Widget *w, uint32_t button, int x, int y);  /* true = handled */
    void (*scroll)(struct Widget *w, int axis, int delta);
    void (*tick)(struct Widget *w, long now_ms);  /* periodic refresh / timers */
    void (*dropdown_draw)(struct Widget *w, cairo_t *cr, int w, int h);
    void (*dropdown_click)(struct Widget *w, uint32_t button, int x, int y);
    void (*destroy)(struct Widget *w);
};
```

Widget list in `[bar-N].left/center/right`. Missing/unregistered names are logged and skipped.
Bar layout: left widgets packed from `padding`, centre widgets centred as a group, right widgets
packed from the right - padding. Widths: taglist/taskbar dynamic width from measure, others from
their content; `min_width` optional config key per widget.

Input routing: bar click finds widget by x (h left → right, overlapping centre last); scroll with
delta>0 (up) routed to widget under pointer. Pointer position tracked from wl_pointer motion (bar
already receives motion on enter).

## 5. Drop-down library

`src/dropdown.c/.h`: a panel-owned layer-shell surface on the same output, layer "overlay",
anchored to the bar edge, horizontally aligned under the owning widget, with margin x computed from
bar x + widget x. API:

```c
struct Dropdown *dropdown_create(struct wl_display *dpy, struct wl_registry *reg,
                                 const char *output_name, int edge /* top|bottom */,
                                 int anchor_x, int anchor_w, int content_w, int content_h,
                                 void (*draw)(void *user, cairo_t *cr, int w, int h),
                                 bool (*click)(void *user, uint32_t button, int x, int y),
                                 void *user);
void dropdown_destroy(struct Dropdown *dd);
bool dropdown_is_open(const struct Dropdown *dd);
```

Behaviour: clicking the owning widget toggles it (one drop-down open at a time per panel). Keyboard
input not required. Background/border colours from `[dropdown]` config section (defaults: bg
#1e1e1eff, border #444444ff, padding 8, radius 0). Clock drop-down draws a month calendar for the
current month plus previous/next month arrows (click arrows changes displayed month; click on a day
does nothing consequential). Sysmon drop-down: per-core CPU load bars, CPU/GPU/RAM/VRAM details,
temperatures; auto-sized to content. Widgets that do not provide `dropdown_draw` never open one.

## 6. Data sources (no external dependencies except optional curl)

- IPC socket path: `$XDG_RUNTIME_DIR/mango-<PID>.sock` of the running compositor. Existing code
  discovers it (via `MANGO_INSTANCE_SIGNATURE`/scanning `/proc`); keep that logic. One-shot queries:
  `get tags <monitor>`, `get all-monitors`, `get all-clients`. Reconnect per query (mango closes the
  connection after each reply).
- Dispatch helper: `panel_dispatch(const char *func_fmt, ...)` → `dispatch <func>` on the same
  reconnect logic. Verified dispatch functions: `view,<mask>`, `toggleview,<mask>`, `focusid,<client-id>`,
  `focusmon,<name>`, `reload_config`. `focusid` only works for a client that is visible on the
  monitor's active tag; to focus a taskbar client:
  1. if `client->monitor` != current focused monitor → `focusmon,<client->monitor>`
  2. if client's first tag is not in that monitor's `active_tags` → `view,<1 << (tag-1)>`
  3. `focusid,<client->id>`
  Cache monitor state from the last refresh to skip steps 1/2 when unnecessary.
- Taglist: after each IPC refresh, call `get tags <bar output>`; render exactly the returned tags in
  `index` order; tag count = length of that array (`tag_num` from monitor reply also acceptable).
  Click: same monitor dance as above (focusmon if needed) then `view,<1<<(index-1)>`; middle click
  `toggleview`; scroll up/down → focus previous/next tag index on that monitor (wrap around), using
  `view` (not toggles). No config tag count anywhere.
- CPU: `/proc/stat` per-core deltas. RAM/VRAM: `/proc/meminfo` MemTotal/MemAvailable;
  `/sys/class/drm/card*/device/mem_info_vram_{used,total}`. GPU load:
  `/sys/class/drm/card*/device/gpu_busy_percent`. Temperatures: scan `/sys/class/hwmon/hwmon*/name`
  for configured/known names (`k10temp`, `zenpower`, `coretemp`, `amdgpu`), read `temp1_input`
  (millidegrees). Missing files → show `--`, never crash.
- Weather: `curl -fsS --max-time 10 'https://api.open-meteo.com/v1/forecast?latitude=..&longitude=..&current=temperature_2m,weather_code&daily=temperature_2m_max,temperature_2m_min&timezone=auto'`
  run from a `tick` timer (interval_sec), parsed with a tiny string scan (no JSON lib). Show
  `<temp>°` in the bar; drop-down shows condition text (weather_code mapping), min/max, location
  label. Failed fetch keeps last value; first fetch shows `--`.

## 7. Task breakdown (implement in this order, commit after each)

**T1 — config + widget/bar framework.** New config schema (all keys above, defaults, validation,
`-p`), `widget.h/widget.c` registry, `bar.c` layout/render/input routing, `main.c` wiring for N
bars across outputs, wayland.c generalized for multiple surfaces. Port existing taglist/taskbar/tray
drawing into `src/widgets/*` against the new interface (bugs still allowed here). Existing single-bar
layout and appearance must remain achievable with an equivalent config. Acceptance: builds clean;
`mango -p`-style `mbar -p -c config/config.toml` exits 0; with 2 bars configured and
different widget sets, both bars appear on the right monitors (verify with grim on the host).

**T2 — taglist correctness.** Read tags from IPC per refresh, scroll handling, deterministic click
(focusmon/view dance), no config tag count. Acceptance: clicking each tag activates exactly that tag
on that bar's monitor; scroll up/down cycles tags without crash (test 20 fast scrolls); works on
non-focused monitor.

**T3 — dropdown library + clock/date widgets.** Implement dropdown.c/.h and use it for clock (month
calendar) and date (nothing or same calendar). Acceptance: click clock toggles calendar aligned under
the clock; click elsewhere/Esc closes; no crash on repeated open/close; month navigation works.

**T4 — sysmon widget.** Bar shows configurable CPU/GPU/RAM/VRAM load + temps; drop-down shows
per-core load bars and details; configurable interval and toggles. Acceptance: values track
`top`/`sensors` within a few %, drop-down renders all cores, no crash when sensors missing.

**T5 — weather widget.** curl fetch, bar temp, drop-down details, interval config, graceful failure.
Acceptance: with network it shows current temperature within one interval; without network shows `--`.

**T6 — taskbar click-to-focus + tray placeholder.** Click focuses the window (same monitor, other
monitor, hidden tag cases); hover/active styling preserved; tray stays a placeholder widget.

## 8. Verification (host, by Lead — worker keeps these file names stable)

`make` warning-free; `./mbar -p -c config/config.toml`; run live:
`WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/run/user/1000 ./mbar -c config/config.toml`,
then `mmsg get all-layers` must list one layer surface per bar; `grim -g "0,0 2560x64"` screenshot
must show the bars; dispatch tests for tag clicks and taskbar focus; no leaked processes.

Do not change the package layout: `make`, `make install DESTDIR=... PREFIX=/usr`, `make dist`,
`make pkg` must keep working (PKGBUILD deps may gain nothing beyond existing). Update
`config/config.toml` to the new schema and `README.md` config reference. Keep `docs/screenshot.png`
replaceable.

## 9. Additional requirements (round 2)

Dependencies may grow by exactly: `gdk-pixbuf-2.0` (image/icon decoding, PNG/JPEG/SVG via librsvg
loaders) and `dbus-1` (session bus). They are present on this host; add them to Makefile, PKGBUILD
depends and README.

### T7 — wallpaper engine (`src/wallpaper.c/.h`)

Full-screen background layer surfaces, one per monitor, layer "background", below windows.
Config:

```toml
[wallpaper]
enabled = true
folder = "~/Pictures/wallpapers"
interval_sec = 300          # 0 = never cycle (still shows one image)
effect = "fade"             # fade|slide-left|slide-up|wipe|none
animation_ms = 800
order = "shuffle"           # shuffle|sequential
# optional per-monitor override table; monitor name keys:
[wallpaper.DP-1]
folder = "~/Pictures/wallpapers/4k"
effect = "slide-left"
[wallpaper.DP-2]
enabled = false
```

Behaviour: scan folder for .png/.jpg/.jpeg/.webp; decode with gdk-pixbuf, scale/center-crop to the
monitor (keep aspect, crop overflow; `mode = fill|fit|stretch` config, default fill). If only one
image in the folder → draw it statically, no animation, no timers. Transition animations must be
driven by `wl_surface_frame` callbacks (frame clock of the monitor: animate one step per presented
frame, duration from animation_ms, so it is synchronized to the display refresh rate) — not by
wall-clock timers. Do not block the main loop while decoding (decode next image before the
transition starts; one image can be decoded synchronously in the polling loop if < 100 ms, otherwise
use a worker thread).
Per-monitor: each monitor gets its own surface, its own folder/config and its own cycle timer,
started at creation; monitor hotplug handled by the existing IPC refresh (create/destroy wallpaper
surfaces as monitors appear/disappear). Wallpaper surfaces must not receive input.

### T8 — system tray (StatusNotifierItem host) — check + implement

The current tray widget draws nothing because no SNI host exists. Implement a real tray:
- own `org.kde.StatusNotifierHost-<pid>` on the session bus and register with
  `org.kde.StatusNotifierWatcher` (watch for `StatusNotifierItemRegistered`/`Unregistered` signals);
- for each registered item read properties `Id`, `Title`, `IconName`, `IconPixmap`, `ToolTip` via
  D-Bus; resolve icon by name from the icon theme (`/usr/share/icons/<theme>/...`,
  `~/.local/share/icons/...`, hicolor fallback; PNG or SVG via gdk-pixbuf);
- render icons left-to-right in the tray widget (16-20 px, configurable size);
- left click: activate item (call `Activate(x,y)` or `SecondaryActivate`; ContextMenu not required
  for v1 — log a debug message); render tooltip on hover if cheap, skip if not;
- fall back to a transparent/empty widget when the bus or watcher is unavailable, never block the
  main loop: pump the dbus connection non-blocking in the main poll loop (`dbus_connection_read_write_dispatch`
  with 0 timeout each iteration; on failure reconnect). Tray icons must update live (poll item
  properties on a 1 s timeout).

### T9 — notification library + notification center widget

`src/notify.c/.h`: implement a minimal `org.freedesktop.Notifications` D-Bus service:
- own the bus name `org.freedesktop.Notifications` ONLY when `[notifications] enabled = true`
  (default true). If the name is already owned by another daemon (dunst/mako/swaync), log a warning
  and disable the service — the panel must still work, and the user's other daemon stays in charge.
- implement methods `Notify`, `CloseNotification`, `GetCapabilities`, `GetServerInformation`,
  `GetServerName`; signals `NotificationClosed`, `ActionInvoked`;
- store notifications in a history ring (max 100, configurable `[notifications] history = 100`);
  parse `body-markup`/`body` (strip HTML tags into plain text), app name, summary, body, urgency,
  expiry timeout (`expire_timeout` ms; server default when -1);
- toast popups are NOT required in v1 (no popup rendering) — notification center widget only.
`src/widgets/notification_center.c`: a widget (typically in a right section, config name
"notifications") showing a small bell icon/badge with unread count; click opens a drop-down listing
notifications (app, summary, time, body preview; newest first; click = dismiss one, middle/right =
clear all; config `max_items = 10`). Config section `[widget.notifications] icon = "bell"` (or any
icon name). If `[notifications] enabled = false`, the widget shows a muted bell (no unread count) and the drop-down
explains it is disabled.

### T10 — taskbar icons

`[widget.taskbar]` uses (implemented form):
```toml
show = "both"               # both | icon | text
icon_size = 16
# optional: max_width, padding, spacing, radius, bg, active_bg, fg, active_fg
```
(An earlier draft used `show_icons`/`show_text` booleans and an `icon_theme` key; the
string form replaced them — one switch is simpler and keeps the config readable.)
Resolve the icon for a client: prefer `app_id` → icon name by looking up the .desktop file
(`/usr/share/applications`, `~/.local/share/applications`) whose `StartupWMClass`/basename matches,
read its `Icon=` key; fall back to app_id itself, then to a generic "application-x-executable" icon.
Search the usual icon dirs incl. `~/.local/share/icons`, `/usr/share/icons/hicolor`, current theme
and any theme under `/usr/share/icons` (prefer scalable dirs then largest png). Decode with
gdk-pixbuf, cache decoded icon surfaces per app_id in a hash map (max 128 entries, LRU-ish; reload
on theme change is not required). Button layout: icon, then text if show_text, spacing 4 px. If both
are off the button is icon-less like today (colored rectangle remains clickable).

## 10. Updated file layout additions

```
src/wallpaper.c/.h            wallpaper surfaces + animations (+ src/stb? no — use gdk-pixbuf)
src/notify.c/.h               org.freedesktop.Notifications service + history
src/tray.c/.h                 StatusNotifierItem host (dbus), icon resolution helper
src/icon.c/.h                 shared: icon theme lookup + gdk-pixbuf decode cache
src/widgets/notification_center.c
src/widgets/clock.c date.c weather.c sysmon.c   (from T3-T5)
```

Update `config/config.toml`, README, PKGBUILD (depends += gdk-pixbuf2, dbus, and makedepends stays
gcc/make; librsvg is an optional runtime dep of gdk-pixbuf for SVG icons — list it as optdepends).

## 11. Implementation notes and deviations (0.2.0)

Status: all features T1–T10 are implemented and verified live against MangoWM 0.19.14
(2560x1440 + 1920x1080 outputs, mango IPC via `mmsg`), except where noted below.

Deviations from the plan:

- **No separate `src/dropdown.c`** — the drop-down library lives in `bar.c` (popup layer
  surface + `dd_*` callbacks) and `wayland.c` (surface creation/positioning). Widgets
  implement `dropdown_draw`/`dropdown_click` ops; the bar owns open/close and positioning
  (2 px gap to the bar edge).
- **No Lua** — `src/lua.c/.h` and the `modules/` directory are gone. Widget + TOML config
  replace scripting.
- **Icons are name-based** — `icon.c` resolves an icon by name (app_id, then window title,
  then `application-x-executable`) by scanning `~/.local/share/icons`, `~/.icons`,
  `/usr/local/share/icons`, `/usr/share/icons` (hicolor/Adwaita/breeze/Papirus, categories
  apps/applications/actions/status/devices/mimetypes/places) and `/usr/share/pixmaps`.
  Full `.desktop` `StartupWMClass`→`Icon=` resolution is not implemented (most app_ids
  already match icon names); icons are cached by name+size (256 entries).
- **Weather** uses `curl -sf --max-time 8` against `[widget.weather] url`
  (default `https://wttr.in/?format=j1`) every `interval_sec` (min 60). It is a child
  process polled with `waitpid(WNOHANG)`; the widget simply stays hidden when data is
  unavailable.
- **Notifications** claim `org.freedesktop.Notifications` only when `[notifications]
  enabled = true` and the name is free; otherwise the widget shows a disabled bell. No
  timeout popups: notifications are collected in history (max 128) and shown in the
  drop-down. The dbus connections are private (`dbus_bus_get_private`) and pumped on every
  main-loop iteration with `read_write_dispatch(...,0)` — libdbus can otherwise read a
  message without dispatching it, making clients wait for their reply.
- **Tray** owns `org.kde.StatusNotifierWatcher` when free (host mode) or falls back to
  observer mode against an existing watcher; icons are read from `IconName` via
  gdk-pixbuf, empty widget when no session bus is available.
- **Wallpaper** decodes with gdk-pixbuf, fills/fits/stretch per config, uses
  compositor frame callbacks (`wl_surface.frame`) for frame-paced transitions and only
  cycles when the folder holds more than one image.
- **Dependencies** for 0.2: `wayland-client`, `cairo`, `pango`(`cairo`), `gdk-pixbuf-2.0`,
  `dbus-1`; `lua53` is no longer needed. `curl` is an optional runtime dependency for the
  weather widget; `librsvg` (gdk-pixbuf SVG loader) is an optional dep for SVG icons.

## 12. Follow-up changes (0.2.1)

Implemented on top of 0.2.0:

- **Instant state updates** — instead of polling `get all-monitors` /
  `get all-clients` every `refresh_interval_ms`, the panel opens mango's watch
  streams (`watch all-monitors`, `watch all-clients`) via the new non-blocking
  `IpcWatch` API in `src/ipc.c` (bracket-counting JSON framer, EAGAIN-safe
  drain). Only changed state marks bars dirty (`bar_apply_state`, memcmp-style),
  so tag lists and the taskbar react immediately and idle CPU stays low.
  Polling remains as a fallback when a watch stream cannot be opened and is
  retried every 2 s.
- **No-op configure guard** — `layer_configure` ignores repeated configures with
  an unchanged size; mango re-sends a configure for every commit, which used to
  feed an endless configure/commit loop.
- **Taglist** — new `[widget.taglist] tags` option: `""` (all), `"1,2,5"`
  (subset, rendered/clicked/wheeled in that order), or a bare number `"5"`
  (first five tags). Fixed urgent-flag off-by-one (`tags[].index` is 1-based),
  occupancy now only counts clients of the bar's monitor, right click sends
  `toggleview`, wheel cycles the displayed subset.
- **Taskbar** — new `[widget.taskbar] clients = "monitor" | "all"`; with `"all"`
  windows of every output are shown and clicking one first dispatches
  `focusmon,<monitor>` so the compositor focuses the right output.
- **SYSmon** — new `[widget.sysmon] dd_columns` (0 = automatic: 1 column for
  <=16 threads, 2 for <=32, 3 above; explicit 1..4). The drop-down draws
  per-core rows in columns, so 32 threads no longer produce a 700 px popup.
- **Date** — clicking the date opens the same drop-down calendar as the clock
  (local copy of the calendar rendering in `src/widgets/date.c`).
- **Notification popups** — `Notification` gained transient popup state
  (`popup`, `popup_until`) separate from history: `notify_tick` no longer
  removes expired notifications from history, it only hides their popup (and
  emits `NotificationClosed(1)` once). New APIs `notify_popup_list()` and
  `notify_popup_hide()`. `src/toast.c` renders up to 4 popups on overlay layer
  surfaces anchored top-right (urgency accent stripe, app/summary/body); left
  click dismisses the notification, right click hides the popup but keeps the
  history entry. Popups appear on the compositor's default output.
- **Wallpaper folder paths** — `~` / `$HOME` are expanded for `[wallpaper]
  folder` and per-monitor overrides.
- **`make pkg`** — dist tarball + `makepkg` run isolated in `.package/`; version
  bumped to 0.2.1.

### 12.4 Tray fix (host mode)

`tray.c` no longer performs blocking D-Bus property reads from inside the
connection filter (while a message is being dispatched), which used to time
out and leave every item with an empty title and no icon. `add_item()` and
the `NewIcon`/`NewTitle`/`NewStatus` handlers now only mark the item
`meta_pending`; `tray_dispatch()` fetches the metadata (Id/Title/IconName/
IconPixmap) outside the dispatch context and retries dead peers with a 3 s
backoff. Verified on a private bus: host mode (panel owns the watcher) and
observer mode (another watcher) both report the fake item with
`title='Fake Item'` and a 16x16 icon.

### 12.5 Verification fixes (0.2.2)

Live testing on the running compositor exposed and fixed:

- **Toast output**: transient popups were created with a `NULL` wl_output and
  never got a configure event. They now follow the monitor of the focused
  client (fallback: first monitor) via `toast_set_output()`; changing monitor
  recreates the surfaces. The missing `slot->configured = true` in the
  configure callback (which kept every toast invisible) is fixed too.
- **Autohide**: bars armed their hide timer only on the first pointer-leave,
  so a bar that was never entered stayed visible forever. The timer is now
  armed on the first configure; hidden bars keep a 3px visible sliver so the
  pointer can reveal them again.
- **Tray metadata**: see 12.4 — host mode now shows titles and icons.

Verified live: tag subset clicks (5 boxes -> tags 1/3/5/7/9), taskbar
`clients = "all"` shows windows from both outputs and clicking one focuses it
and switches monitor, sysmon drop-down with 2 columns for 32 threads, date
calendar drop-down, toast popup appear/expire, tray firefox icon, wallpaper
cycling with `~` expansion, per-bar autohide. Idle CPU: ~3.5% of one core
with the default config (2 bars + 2 wallpapers), ~0.2% with the single sysmon
bar, 2-4 ms SIGTERM shutdown.

## 13. Configurable toast popups (0.3)

New `[toast]` config section controls the transient notification popups
rendered by `src/toast.c`:

- `enabled` (bool, default `true`) — show popups at all. Notifications are
  still delivered and kept in the bell drop-down history when disabled.
- `position` (string, default `"top-right"`) — one of `top-left`,
  `top-center`, `top-right`, `bottom-left`, `bottom-center`, `bottom-right`.
- `monitor` (string, default `""`) — pin popups to one monitor, e.g. `"DP-1"`.
  Empty = follow the focused window's monitor (fallback: first monitor, then
  the compositor default output). An explicit name wins over focus tracking.
- `margin` (int, 0..128, default `8`) — distance from the anchored screen
  edge, in px.
- `width` (int, 160..800, default `360`) — popup surface width, in px.
- `max_visible` (int, 1..8, default `4`) — maximum popups shown at once.

Placement semantics: popups stack newest-first away from the anchored edge
(the newest sits closest to it), each `margin + n * (height + gap)` px from
the edge; `*-center` positions center the popup horizontally (no horizontal
margin), `*-left`/`*-right` apply the margin on that side. `width` applies to
the popup surface itself; the text layout adapts to it.

## 14. Custom Lua widgets (0.4)

`src/lua_widget.c/.h` add user-defined widgets written in Lua. A bar section
may contain `lua:<name>` entries; the panel loads the module file from the
[lua] dir through `require()` (so modules can require each other) and renders
the string returned by `M.text(opts)`. No recompilation is needed to add or
edit a widget.

### Config

```toml
[lua]
dir = "~/.config/mbar/widgets"   # default: XDG config home + mbar/widgets
                                 # (or HOME/.config/mbar/widgets)

[widget.lua.cpu_temp]            # options for the "lua:cpu_temp" widget
padding = 10                     # any key reaches the module as opts.<key>
fg = "#d4d4d4"
```

Note: TOML section names cannot contain a colon, so the bar name
`lua:cpu_temp` maps to the options type `lua.cpu_temp`.

### Module contract

```lua
local M = {}
function M.init(opts) end                -- optional; once per widget
function M.text(opts) return "..." end   -- REQUIRED; bar text
function M.tick_ms() return 1000 end     -- optional; default 1000, clamped 100..60000
function M.click(button, x, y, opts) end -- optional; return true when changed
function M.scroll(delta, opts) end       -- optional; delta only (axis ignored)
function M.dropdown(opts) end            -- optional; nil or
                                         -- {width, height, lines = {...}}
return M
```

The `panel` table is available to every module:

| function | result |
| --- | --- |
| `panel.dispatch(cmd)` | bool — dispatch a mango IPC command (`"view,2"`) |
| `panel.query(cmd)` | string or nil — one-shot IPC query, raw JSON reply |
| `panel.log(msg)` | log to stderr (`lua: <msg>`) |
| `panel.now()` | integer milliseconds since boot |

### Error handling

A module that fails to load, or whose `text()` errors or returns a non-string,
is logged to stderr (`[lua] widget '<name>': ...`); the widget then shows
empty text and stops calling into the broken module instead of crashing the
panel. `init`/`click`/`scroll` errors are logged the same way. `tick_ms` is
evaluated once at widget creation and clamped to 100..60000 ms.

### Example modules

`modules/hello.lua` (minimal text + click), `modules/cpu_temp.lua` (hwmon
temperature with dropdown), `modules/clock_extra.lua` (date/time, 12/24h
toggle), `modules/pomodoro.lua` (25/5 timer). They are installed to
`$(PREFIX)/share/mbar/modules/` by `make install`.

## 15. 0.3.1 — tray menus, hidden autohide, GTK/Qt palette

### 15.1 Tray dbusmenu client

SNI items do not always expose `Activate`/`ContextMenu` (Steam and many
AppIndicator applications only expose the `Menu` property and
`SecondaryActivate`). `src/tray.c` now introspects the item object
(`org.freedesktop.DBus.Introspectable`) after metadata resolution and records
`has_activate`, `has_context_menu`, `has_dbusmenu` and the `Menu` object path
(`Menu` is a D-Bus OBJECT_PATH variant, not STRING — both are accepted).

`src/dbusmenu.c` is a small `com.canonical.dbusmenu` client:
`dbm_fetch(conn, service, menu_path, parent_id, rows, max)` calls `AboutToShow`
then `GetLayout` (the `(iias)` signature needs an explicit empty string array
argument: `(0, -1, [])`), parses `(u(ia{sv}av))` and maps rows to
`DbmRow { id, label, separator, enabled, submenu }` (strips `_` mnemonics,
un-escapes `&&`); `dbm_click()` sends the `clicked` event. `src/widgets/tray.c`
draws the menu as a drop-down (header with app title and `< Back`, one row per
item, `>` for submenus, separators), navigates into submenus and closes after a
click. `src/tray.h` exposes `tray_item_menu_kind()`, `tray_menu_fetch()` and
`tray_menu_activate()` for the widget.

Watcher re-claim: `src/tray.c` subscribes to `NameOwnerChanged` for
`org.kde.StatusNotifierWatcher`; when the foreign watcher disappears, the next
`tray_dispatch()` (blocking calls are never done inside the D-Bus filter)
requests the name and registers `/StatusNotifierWatcher`, so the bar becomes the
host without a restart. When a foreign watcher appears, it falls back to
observer mode.

### 15.2 Fully hidden autohide bars

A hidden bar now clears its surface to fully transparent and skips drawing
(`bar_draw_content()` returns early while `bar->hidden`), instead of drawing a
thin background line. The layer surface is moved off-screen except for a 3 px
transparent input sliver (`set_margin(0, -(height - 3))` for top bars), so
moving the pointer to the screen edge reveals the bar, and moving it away hides
the bar again after `hide_delay_ms`.

### 15.3 GTK/Qt palette

`src/theme.c` loads a palette at startup (`theme_load()` called from
`src/main.c`) and remaps colours handed to `parse_color()` (`theme_color()`),
so the bar follows the desktop theme without editing every colour key.

- GTK: `~/.config/gtk-{3,4}.0/{gtk,colors}.css` and the active theme directory
  `/usr/share/themes/<gtk-theme-name>/gtk-{3,4}.0/...`, parsing
  `@define-color name value;` (hex, `rgb()`, `rgba()`; Breeze-style names such as
  `theme_bg_color_breeze` are matched by prefix).
- Qt: `~/.config/kdeglobals` `[Colors:Window|Selection|View|Button]`
  `BackgroundNormal`/`ForegroundNormal` (`#rgb`, `#rrggbb`, `r,g,b`).
- Tokens `@bg @fg @base @sel @sel_fg @border @muted @accent` can be used in any
  colour option. When a palette is active, mbar's built-in default colours
  (`#201b14e6`, `#ffffff`, `#83e0f2`, `#4a4a3aff`, greys, ...) are mapped onto
  the palette so the default config still follows the theme.
- `[general] theme = "none" | "auto" | "gtk" | "qt"` (default `none`).

## 16. 0.4.0 — tray liveness, caffeine, Lua exec/interactive drop-downs, taskbar preview menu

### 16.1 Tray: prune items whose application exited

`src/tray.c` now verifies item services periodically instead of trusting the
watcher's list forever. `Tray` gained `next_liveness_at`; every
`TRAY_LIVENESS_INTERVAL_MS` (1000 ms) `tray_dispatch()` calls
`sweep_dead_items()`, which for each tracked item calls `bus_name_has_no_owner()`
— a raw `org.freedesktop.DBus.GetNameOwner` with a 100 ms timeout. Only a
definitive `NAME_HAS_NO_OWNER` (or an empty owner string) removes the item,
through the existing `remove_item_at()` path (icon destroyed, array compacted,
`tray_changed()` → every tray widget redraws); timeouts and other errors keep
the item. Both unique (`:1.x`) and well-known SNI service names are covered.
This fixes tray icons that stayed visible after closing Steam, EasyEffects etc.,
and it also prevents clicks on dead items.

### 16.2 Taskbar drop-down menu (window preview, Close, Hide)

`src/widgets/taskbar.c` implements `dropdown_size/draw/click`:

- right-click a window button → `dd_client_id` is set and the bar's drop-down
  opens (right-clicking the same button again closes it; another button switches
  the target); middle-click minimises the window via
  `ipc_dispatch(..., "minimized client,<id>")`; left-click keeps the
  focus/tag-switch behaviour.
- 320×300 drop-down: rounded dark background, live preview of the window
  (300×170, aspect preserved, cached per target), window title, and two buttons:
  **Close** (`killclient client,<id>`) and **Hide** (`minimized client,<id>`).
- Previews use `src/capture.c` (`capture_region`): a `grim` subprocess captures
  the client's global layout rectangle (coordinates come from the new `x`, `y`,
  `width`, `height` fields parsed by `src/ipc.c` for `IpcClient`). Without
  `grim` the drop-down falls back to the application icon/placeholder.

### 16.3 Caffeine widget

`src/widgets/caffeine.c/.h` — a new built-in widget that toggles the
compositor's idle inhibitor (`zwp_idle_inhibit_manager_v1`). `src/wayland.c`
binds the manager and exposes `wayland_surface_set_idle_inhibit(surface, on)`
and `wayland_has_idle_inhibit(wl)`; the widget creates/destroys an inhibitor on
the bar's layer surface, highlights while active, and prints a one-time warning
when the compositor lacks the protocol. Options: `padding`, `spacing`,
`radius`, `icon`, `show_text`, `text`, `icon_size`, `fg`, `active_fg`, `bg`,
`active_bg`. The protocol XML lives in `protocols/idle-inhibit-unstable-v1.xml`
(generated with `wayland-scanner`).

### 16.4 Lua: `panel.exec` and interactive drop-downs

`src/lua_widget.c` additions (backwards compatible):

- `panel.exec(cmd)` runs `/bin/sh -c cmd` through `popen()`, returns stdout with
  trailing CR/LF removed (64 KiB cap), `nil` on failure.
- `M.dropdown(opts)` may return either the old informational
  `{width, height, lines}` table or the new interactive
  `{width, title, items = {{label=..., callback=fn(opts)} | {sep=true}}}` form.
  Callbacks are anchored with `luaL_ref` (released on refresh/destroy), rows are
  26 px, title 30 px, separators 8 px; clicking an item invokes its callback,
  refreshes the drop-down and redraws the bar. The drop-down is re-fetched each
  time it opens.
- Bundled modules `modules/audio.lua` and `modules/audio_mic.lua` demonstrate
  the API: volume/mute via `pactl`, one drop-down row per output/input device
  (default marked `*`), clicking a row switches the default device.

### 16.5 Credits and license audit

`README.md` gained a Credits section and `docs/guide/Credits.md` (also in the
wiki) documents all bundled third-party protocol files — `wlr-layer-shell`
(MIT, © 2017 Drew DeVault) and `idle-inhibit` (MIT, © 2015 Samsung) — plus the
runtime dependency licenses (Wayland MIT, cairo/pango/gdk-pixbuf LGPL-2.1,
D-Bus AFL-2.1/GPL-2+, Lua MIT) and why they are compatible with
GPL-3.0-or-later. `debian/copyright` now carries the corresponding MIT
`Files:`/`License:` paragraphs.

### 12.8 Taskbar client modes (0.5.0)

The taskbar `clients` option now accepts four values. The filter is
implemented in `src/widgets/taskbar.c` (`client_matches()`), and is used by
measure, draw, hit-testing and the preview drop-down alike:

| `clients`            | Set                                                              |
|----------------------|------------------------------------------------------------------|
| `monitor` (default)  | every client on the bar's output, including minimized windows and windows on other tags |
| `all`                | like `monitor`, but for every output                              |
| `visible`            | only visible clients (not minimized, current tag), every output   |
| `visible-on-display` | only visible clients on the bar's output                          |

Left-clicking a minimized window dispatches `restore_minimized client,<id>`
before `focusid client,<id>`; clicking a window that lives on another tag
switches the monitor to that tag through `focusid`. The preview drop-down only
captures a live screenshot for windows that are actually on screen; minimized
or hidden windows show the app icon plus a hint (`minimized — click to
restore` / `hidden on another tag`).

### 12.9 Hover previews, application icons and 0.5.0 fixes

- Taskbar `preview = "click" | "hover"` and `preview_delay_ms` (default 350).
  Hover opening is driven by the generic widget hooks `hover_enter` /
  `hover_leave` / `dropdown_close` in `src/widget.h`; `bar_motion()` routes the
  pointer to the widget under it, and leaving the bar defers the menu close by
  300 ms so the pointer can travel into the menu.
- Drop-downs draw with a dedicated `PangoLayout` per popup
  (`bar_dd_layout()`), created in `dd_configure()`; widget menus no longer draw
  a bar layout through the popup cairo context.
- When no live preview can be captured (`grim` missing, window minimised or on
  another tag) the preview area is omitted: the menu is 168 px tall with the
  app icon, title, hint and the Close/Hide buttons.
- Application icons: `icon_lookup_app()` in `src/icon.c` resolves in this
  order: app id as theme icon, title as theme icon, matching `.desktop`
  entry's `Icon=` (`StartupWMClass` / file name / `Name` / `Exec`), Steam
  library artwork (`appcache/librarycache/<appid>/`, selected from
  `appmanifest_*.acf` name→appid mapping and the icon jpg/logo), then
  `application-x-executable`.
- The notification toast icon uses the same resolver, so notification icons of
  apps with their own icon names/desktop entries are found too.
- `docs/ARCHITECTURE.md` describes what is already modular (render, theme,
  icon, capture, dbusmenu, idle-inhibit, notify server, toast) and how a future
  split into `libmbar-render`, `libmbar-wayland`, `libmbar-tray` and
  `libmbar-notify` would look.

### 12.10 Keyboard layout widget, NetworkManager Lua module, tests (0.5.1)

- `keyboard` built-in widget (`src/widgets/keyboard.c`): polls the compositor's
  `get keyboardlayout` IPC query every `interval_ms` (default 500, clamped to
  >= 100), redraws only when the layout changes, and formats the result as
  `short` ("English (US)" -> `US`, "Russian" -> `Ru`, unknown -> first two
  letters upper-case) or `full`. Optional Nerd Font glyph (`U+F11C`,
  `show_icon`). No IPC traffic until a bar instantiates the widget.
- `modules/network.lua`: `nmcli`-based NetworkManager widget. Text: primary
  connected device (ethernet -> connection name, device name fallback; wifi ->
  `SSID NN%`), `offline` when nothing is up, `no nmcli` when nmcli is missing.
  Drop-down (`width = 340`): Disconnect rows for active connections (loopback
  filtered out), Connect rows for saved inactive profiles (cap `max_profiles`,
  default 6), nearby wifi rows (in-use marked `*`, cap `max_wifi`, default 8),
  Wi-Fi radio toggle, "Open network settings" (nm-connection-editor). Icons
  default to Nerd Font glyphs (`U+F1EB` wifi, `U+F0200` ethernet, `U+F00D`
  offline) and can be overridden with `icon_wifi` / `icon_ethernet` /
  `icon_offline`.
- `tests/`: `tests/test_unit.c` covers config parsing/validation (including
  `tests/fixtures/*.toml`), IPC client/monitor/tag JSON parsing, `parse_color`
  and the wall/monotonic clock helpers; `tests/lua/test_modules.lua` exercises
  every bundled Lua module offline with a stubbed `panel` and canned shell
  output. `make test` runs both and fails on the first non-zero exit.

### 12.11 Custom icon files and default icon set (0.5.2)

- Icon files: new named-icon layer in `src/icon.c` (`icon_set_path`,
  `icon_named`, `icon_named_is_mono`, `icon_draw`) backed by
  `[general] icons-path` (also accepted as `icons_path`). Search order is
  `icons-path`, `~/.local/share/mbar/icons`, `~/.config/mbar/icons`,
  `/usr/local/share/mbar/icons`, `/usr/share/mbar/icons`, then `icons/` next to
  the binary; names must not contain `/`; `.png`/`.svg`/`.webp`/`.jpg` are
  tried (a dotted name is tried literally first). Monochrome surfaces (opaque
  pixels are all grey/white) are alpha-masked with the widget foreground colour;
  coloured artwork is painted unchanged. `icon_lookup_app()` takes a final
  fallback icon name (default `app`) used when no theme/desktop/Steam artwork
  matches, so every taskbar button gets a recognisable icon.
- Built-in widgets: `caffeine`, `keyboard`, `notifications` and `taskbar` draw
  icon files through `icon_draw()` (`icon`, `icon_size`, colours; the old Nerd
  Font glyphs stay as `glyph` fallbacks). `[widget.notifications]` gained
  `icon`/`fg`/`muted_fg`/`badge_fg`/`spacing` and renders the bell plus an unread
  counter instead of the old circle.
- Lua widgets: optional `M.icon(opts)` returns an icon name; `src/lua_widget.c`
  draws it before the text at `icon_size` (default 16, clamped 8..64) with the
  widget `fg`. Bundled `audio.lua` / `audio_mic.lua` return `volume`/`mute` and
  `mic`/`mic_mute`, `network.lua` returns `wifi`/`ethernet`/`offline` when
  `show_icon = true`; `M.text` no longer embeds a glyph.
- Default icon set (`icons/`): 11 PNG files generated locally with
  Qwen-Image-2.1 — caffeine, keyboard, wifi, ethernet, offline, bell, volume,
  mute, mic, mic_mute, app — normalised to 256x256 white artwork with a 26 px
  margin, installed to `/usr/share/mbar/icons/` and included in the source
  tarball, the Arch package, the `.deb` and the `.rpm`.
- Tests: C unit tests cover `icons-path` parsing, named-icon lookup, monochrome
  detection, path-traversal rejection and tilde expansion; Lua tests check every
  module's `M.icon()` name and that each returned name has a matching file in
  `icons/`. `config/config.toml` documents `icons-path`, the widget `icon`
  options and the Lua icon options.
- Credits: `docs/guide/Credits.md` records the generated default icon set as
  original GPL-3.0-or-later artwork.

### 12.12 Taskbar/tray icon fixes, event-driven watches and 0.6.0 polish (0.6.0)

- Taskbar/tray icon sizing and centring:
  - `src/icon.c`: `icon_fit_box()` computes the aspect-preserving size and the
    centring offsets for a source image in a box; `icon_pick_pixmap_size()`
    picks the SNI pixmap variant that best fits a requested size (smallest
    candidate >= wanted, else the largest). `icon_lookup()` uses icon-theme
    directory sizes only to choose the file (exact size, then smallest larger,
    then largest smaller, then scalable) and always renders at the requested
    target size, so every returned surface is exactly `size` x `size`.
  - Taskbar `icon_size` is clamped to 8..64; the icon is drawn at the
    configured size and centred vertically in the button (text gap
    `icon_size + 6`).
  - Tray: the widget passes its `icon_size` (at least 16 px) to the tray
    backend with `tray_set_icon_size()`; `get_icon_pixmap()` scans every
    `IconPixmap` variant; `decode_icon_pixmap()` converts big-endian ARGB to
    cairo premultiplied ARGB32, scales with `render_icon_fit()` and centres
    the result in its slot. Tray item hover highlight; clicks in the gaps
    between icons are ignored.
- Bar hover pill and inner edge borders (`[bar-N]`, `src/config.c` defaults):
  `hover` (bool, default true; `hover_set` tracks an explicit value),
  `hover_bg` (default `#ffffff12`), `hover_radius` (default 4, validated
  0..64), `border_top` / `border_bottom` (bool, default false), `border_color`
  (default `#ffffff20`), `border_width` (default 1, clamped to 1..8 at parse
  time and validated 1..8). `bar_draw_content()` paints a rounded hover pill
  behind the hovered widget only when it is interactive (`click`,
  `dropdown_size` or `scroll` handler), before the widget's own draw; edge
  lines are painted last over the content. `bar_border_layout()` computes the
  top/bottom strips and is pure/testable; `bar_widget_hovered()` reports the
  hovered widget to widgets.
- Input, autohide and centring fixes:
  - Scroll (`bar_axis()`) is delivered only to the widget under the pointer
    (`widget_at()`); gaps and widgets without a scroll handler ignore it.
  - Autohide bars stay visible while a drop-down is open or the pointer is
    inside the drop-down surface (`bar_should_autohide()`,
    `bar_autohide_allowed()`, drop-down enter/leave/motion tracking). The hide
    timer is cleared on pointer motion/enter/button on the bar, and hiding is
    re-armed by `bar_dropdown_close()` when the pointer is back on the bar.
  - The centred section uses `bar_center_start()`: centred while it fits
    between the left and right sections; otherwise clamped so it never starts
    left of the left section or runs past the right bar edge (the left section
    wins when both constraints cannot hold).
- Widget decorations:
  - `[widget.taglist]`: `underline` (bool, default false),
    `underline_height` (default 2, clamped 1..6), `underline_color` (default
    `active_bg`), `border` (bool, default false, 1 px rounded outline around
    the active tag), `border_color` (default `#ffffff30`); the tag under the
    pointer is highlighted (`tl_motion`/`tl_hover_leave`).
  - `[widget.taskbar]`: `underline` (bool, default false), `underline_height`
    (default 2, clamped 1..6), `underline_color` (default `active_fg` when
    explicitly set, otherwise `#83e0f2`); drawn along the bottom of the focused
    window's button; hovered button highlight.
  - `[widget.lua.<name>]`: `hover_bg` (default `#ffffff1a`) sets the fill of
    the clickable drop-down row under the pointer (`dropdown_motion` op,
    `dd_motion`/`dd_leave` in `src/bar.c`); informational rows and separators
    are not highlighted.
- New bundled Lua modules:
  - `modules/mpris.lua`: MPRIS media widget. Text `<title> — <artist>` (or
    `label`, default `Nothing playing`; truncated to `max_chars`, default 28),
    icon `play`/`pause` when `show_icon` is set (`icon_play`/`icon_pause`/
    `icon` overrides). Left click play/pause, scroll up/down next/previous,
    right click drop-down with Play/Pause, Next, Previous, one `Switch to
    <player>` row per MPRIS bus name and Stop. Uses `playerctl` when present,
    otherwise `gdbus` (`ListNames`, `Properties.Get` for PlaybackStatus and
    Metadata, `PlayPause`/`Next`/`Previous`/`Play`/`Pause`/`Stop`); `player`
    overrides the bus name/suffix. `tick_ms` 1500.
  - `modules/launcher.lua`: launcher widget. Text `label` (default `apps`,
    truncated to 16 chars), icon `launcher` when `show_icon` is set. Left
    click runs `cmd` (default `rofi -show drun`) detached; the drop-down has
    "All applications" plus one row per `favorites` entry (comma-separated
    desktop ids; entries with a space or `/` run as commands, bare names go
    through `gtk-launch`), title `title` (default `Launcher`). `tick_ms` 1000.
  - `modules/power.lua`: power/session menu. Text `label` (default `power`) or
    `<n>%` when `show_battery` is true and `/sys/class/power_supply/BAT*/capacity`
    is readable, icon `power` when `show_icon` is set. Click opens a drop-down
    with Lock, Log out, Suspend, Reboot and Shutdown, each running `cmd_lock`
    (default `loginctl lock-session`), `cmd_logout` (default
    `loginctl terminate-session "$XDG_SESSION_ID"`), `cmd_suspend` (default
    `systemctl suspend`), `cmd_reboot` (default `systemctl reboot`),
    `cmd_shutdown` (default `systemctl poweroff`) detached; title `title`
    (default `Session`). `tick_ms` 5000.
- Event-driven mmsg watches (`src/main.c`): after one synchronous snapshot,
  mbar opens three non-blocking `IpcWatch` streams — `watch all-monitors`,
  `watch all-clients` and `watch keyboardlayout` — and adds their fds to the
  main poll loop. Monitor/client pushes update the shared state and call
  `bar_apply_state()` (marking bars dirty only on real changes); keyboard
  pushes go through `bar_apply_keyboard_layout()` /
  `keyboard_widget_apply_layout()`. While the keyboard watch is open,
  `keyboard_watch_set_active(true)` stops the keyboard widget's
  `get keyboardlayout` polling; `interval_ms` (default 500, clamped >= 100) is
  the fallback poll. If a stream is unavailable or drops, mbar falls back to
  polling `refresh_interval_ms` and retries opening the missing streams every
  2 s; `polling` stays true while any of the three streams is missing.
- Clock: `next_minute()` aligns the next tick to the wall-clock minute
  boundary (`render_wall_ms()`, +50 ms) and converts the delay to the
  monotonic clock used by the scheduler.
- Default icons: four new files — `icons/play.png`, `icons/pause.png`,
  `icons/launcher.png`, `icons/power.png` — generated locally with
  Qwen-Image-2.1, bringing the bundled set to 15 icons. They are installed to
  `/usr/share/mbar/icons/` and included in the tarball and packages;
  `docs/guide/Credits.md` lists them and the optional helper programs used by
  the new Lua modules.
- Tests: `tests/test_unit.c` grew to 150 checks (bar hover/border defaults,
  parsing and clamping, validation of `hover_radius`/`border_width`, centre
  and autohide helpers, icon fit/pixmap selection); `tests/lua/test_modules.lua`
  grew to 122 checks covering `mpris.lua`, `launcher.lua`, `power.lua` and
  icon files (every returned icon name has a matching file in `icons/`).
  `tests/fixtures/config-hover.toml` exercises the new options.
- Docs and packaging: `config/config.toml`, `README.md`,
  `docs/guide/{Configuration,Widgets,Lua-Widgets,Credits,Installation,README}.md`
  and the corresponding wiki pages document the new options, modules, icons
  and event-driven behaviour. Version bumped to 0.6.0 in `Makefile`,
  `PKGBUILD`, `src/main.c`, `src/notify.c`, `packaging/nfpm.yaml`,
  `rpm/mbar.spec`, `debian/changelog` and the release package names in the
  docs; `rpm/mbar.spec` and `debian/changelog` gained 0.6.0 entries.

### 12.13 Notification/toast polish, pill margins, --log logging and event-driven Lua updates (0.6.1)

- Event-driven Lua widgets (`src/lua_widget.c`, `src/lua_widget.h`):
  - New `panel.watch(cmd, callback)` runs `/bin/sh -c <cmd>` with stdout on a
    non-blocking pipe and invokes the Lua `callback(line)` for every complete
    line (no trailing newline; 512-byte partial-line buffer). It returns
    `true`, or `nil` with a warning when called outside a module call, when a
    widget already has 8 watches (`LUA_WATCH_MAX`), or when spawn fails. The
    main poll loop collects up to `LUA_WATCH_MAX_FDS` (16) watch pipes via
    `lua_widget_watch_fds()` and drains them with
    `lua_widget_watch_handle()` alongside the Wayland/D-Bus/IPC fds; after a
    batch of lines the owner's `M.text()` is re-run and the bar redrawn.
  - Child processes are auto-reaped (`SIGCHLD` is `SIG_IGN`). On EOF/error the
    pipe is closed and the watch stays registered, respawning lazily
    `LUA_WATCH_RESPAWN_MS` = 2000 ms later (a failed spawn retries every 2 s).
    Callback errors are logged and do not stop the watch. Watch callbacks set
    `g_current` so `panel.watch()` called from a callback binds to the same
    widget. Widgets destroy kills watchers with `SIGTERM`, closes fds and
    releases callback refs. The `tick_ms` poll is unchanged and remains the
    fallback.
  - `audio.lua` / `audio_mic.lua`: `M.init()` registers
    `panel.watch("pactl subscribe", ...)` (the callback marks state dirty);
    `M.scroll(delta)` changes the default sink/source volume by `+5%` / `-5%`
    (`pactl set-sink-volume` / `set-source-volume`). `M.text()` re-reads the
    sink/source on every host refresh. `tick_ms` 1000 stays.
  - `network.lua`: `M.init()` registers `panel.watch("nmcli monitor", ...)`;
    `tick_ms` 2000 stays.
  - `mpris.lua`: `M.init()` registers `panel.watch("playerctl -F status", ...)`;
    `tick_ms` 1500 stays. `refresh()` lists all players and selects the best
    active one: the preferred player (`opts.player` or the one chosen from the
    drop-down) wins when it is Playing, otherwise the first Playing player,
    then the first Paused; a Stopped preferred player never hides a playing
    one. With all players Stopped, the preferred/first player is kept for
    controls (`state.status = "Stopped"`). The `gdbus` fallback iterates every
    MPRIS bus name the same way. Choosing a player in the drop-down sets
    `state.player` and refreshes; the bar text/controls follow it.
- `launcher.lua`: command precedence for left click and the "All
  applications" row is `opts.cmd` > `opts.launcher` + optional
  `opts.launcher_args` > default `rofi -show drun` (`launcher_cmd()`);
  `launcher = "tablonch"` is the documented example. Favorites are unchanged
  (comma-separated; entries with a space or `/` run detached, bare names via
  `gtk-launch`).
- `hello.lua`: `M.dropdown()` now returns the two informational lines
  `hello` / `click to cycle`; left click still cycles greetings, right click
  falls through to the drop-down toggle.
- `pomodoro.lua`: the timer is timestamp-based — `advance(now)` subtracts whole
  elapsed seconds since the last anchor using `panel.now()` (or `os.time()`),
  so the countdown does not depend on how often `M.text()` is called. Left
  click toggles start/pause and re-anchors the clock; phase switches
  work/break at zero; drop-down schedules unchanged.
- Bar hover and pill margins (`src/config.c`, `src/config.h`, `src/bar.c`,
  `src/bar.h`): new `[bar-N]` keys `hover_margin_x` / `hover_margin_y` (inset
  of the hover pill from the widget's left/right edges and the bar's
  top/bottom edges) and `pill_margin_x` / `pill_margin_y` (bar-wide default
  inset of active pill backgrounds), all default 0 and validated 0..32.
  `bar_draw_content()` shrinks the hover rect by the hover margins (clamped to
  at least 1 px inside the widget). `[widget.taglist]`, `[widget.taskbar]` and
  `[widget.caffeine]` accept per-widget `pill_margin_x` / `pill_margin_y`
  (default: the bar's values, clamped 0..31) that inset the active tag pill,
  the window-button pill and the active caffeine pill respectively.
- Notification/toast icons (`src/toast.c`, `src/widgets/notifications.c`,
  `src/notify.c`): toasts own a copy of the notification icon
  (`notify_notification_icon()`), draw it at 32×32 px on the left and indent
  the text column (`x = 54`); raw `image-data` icons are clipped to a circle,
  application icons are drawn as-is. Notification-centre rows draw the icon at
  28×28 px (circle-clipped when from `image-data`), indent text to `x = 46`
  when an icon exists and wrap the body with `draw_wrapped()` to at most two
  lines with Pango ellipsis (line height 15).
- `--log FILE` / `--log=FILE` diagnostics (`src/log.c`, `src/log.h`,
  `src/main.c`): the log path is opened (append, created if missing) before the
  config is read; timestamps use `%Y-%m-%d %H:%M:%S` and tags `[WARN]`,
  `[INFO]`, `[MEM]`. `log_warn()` still writes stderr and additionally the
  file; `log_info()` / `log_mem()` write the file only. The file rotates to
  `<file>.1` (old `.1` replaced) when it reaches 2 MiB, checked before each
  write and at open; a failed rename keeps appending to the original. Startup
  logs `[INFO] [startup] mbar <version> starting (log opened)`; memory reports
  (`[MEM] <source>: rss=<n> kB data=<n> kB` from `/proc/self/statm` and
  `VmData` in `/proc/self/status`) are written every 30 minutes (`periodic`),
  on `SIGUSR1` (`signal`, handler sets a flag handled by the main loop) and at
  shutdown (`shutdown`). Each `periodic`/`signal` report is followed by
  `[INFO] [cache] icons=<n> lua=<n> kB` using new `icon_cache_count()` and
  `lua_widget_memory_kb()` (`LUA_GCCOUNT`). `config.c`, `bar.c`,
  `caffeine.c` warnings now go through `log_warn()` so they are captured.
  `docs/guide/Configuration.md` documents the flags, tags, rotation, `SIGUSR1`,
  memory/cache lines, margins, per-widget pill margins, Lua `hover_bg`, launcher
  options and notification/toast icons.
- Docs and wiki: 11 per-module wiki pages (`Lua-audio`, `Lua-audio_mic`,
  `Lua-clock_extra`, `Lua-cpu_temp`, `Lua-hello`, `Lua-launcher`, `Lua-mpris`,
  `Lua-network`, `Lua-pomodoro`, `Lua-power`, `Lua-quickmenu`) with options,
  display, interactions, drop-down, event-driven/fallback and requirements;
  `Lua-Widgets` (wiki + guide) documents `panel.watch`, event-driven modules
  and the bundled table; `Home`, `Widgets`, `Notifications`, `Toasts` and
  `Configuration` pages updated for 0.6.1; `config/config.toml` header 0.6.1
  plus launcher precedence and audio scroll/watch comments; README feature
  bullets, "What's new in 0.6.1", `--log` run note and 0.6.1 package names.
- Tests: `tests/test_unit.c` covers bar hover/pill margin parsing/validation
  and the log API (tags, `[MEM]` format, 2 MiB rotation);
  `tests/lua/test_modules.lua` adds watch registration, scroll, launcher
  precedence, hello dropdown, pomodoro timestamps and MPRIS active-player
  selection — 169 C checks and 164 Lua checks pass.
- Version 0.6.1: `Makefile` (`VERSION`), `src/main.c`, `src/notify.c`,
  `PKGBUILD` (`pkgver`, checksum left for the tarball pin),
  `packaging/nfpm.yaml`, `rpm/mbar.spec` (Version + 0.6.1-1 changelog entry),
  `debian/changelog` (new 0.6.1-1 entry) and the install package names in
  README/Installation docs.

### 12.14 Bundled layout.lua module (0.7.0)

- New `modules/layout.lua`: per-tag MangoWM layout switcher. `M.text(opts)`
  shows the full layout name of the active tag on the focused monitor (or
  `opts.monitor`), mapping the `get all-monitors` `layout` symbol (`DW`, `F`,
  ...) through `get layouts` (`dwindle`, `fair`, ...); `?` when unavailable.
- Interactions: left click cycles `opts.layouts` (default
  `tile,scroller,monocle,grid,deck,dwindle,fair`) via
  `panel.dispatch("setlayout," .. name)`; scroll up/down cycles forward/back;
  right click returns false so the bar opens the drop-down (width 180, title
  `Layout — tag N`, one row per layout, current marked `● name`, callbacks run
  `setlayout,<name>`).
- `M.init()` registers `panel.watch("mmsg watch all-monitors", ...)` so changes
  to the active tag/layout refresh immediately; `tick_ms()` 300 ms stays as
  fallback. (`panel.watch()` runs commands through `/bin/sh`, so the `mmsg`
  prefix is required; `panel.query()` prepends `mmsg` itself.) Verified against
  MangoWM 0.19.14 (`setlayout` is comma-separated; the original module used a
  space and raw button numbers `1`/`3` instead of `panel.BTN_LEFT`/
  `panel.BTN_RIGHT`, and showed symbols instead of names).
- Icon: `M.icon(opts)` returns nil unless `show_icon = true`; by default it
  follows the current layout and maps `tile/scroller/monocle/grid/deck/dwindle/
  fair` to `layout-tile.png`, `layout-scroller.png`, `layout-monocle.png`,
  `layout-grid.png`, `layout-deck.png`, `layout-dwindle.png` and
  `layout-fair.png` (unknown layouts fall back to `layout.png`); `icon = "..."`
  pins a fixed icon instead. Dropdown rows carry the same icon via the new
  optional `icon` field on Lua `items` rows (`LuaDDItem.icon`, `icon_draw` at
  16 px to the left of the label), so the right-click menu shows each layout's
  glyph.
- `icon_only = true` (default false): `M.text` returns `""` and the per-layout
  icon is shown even without `show_icon = true`; click/scroll/drop-down keep
  working (saves bar space). All icons are 256x256 RGBA white glyphs (rendered
  at `icon_size`, default 16 px): `icons/layout.png` was generated locally with
  Qwen-Image via ComfyUI and processed to the Variant-B filled-white style; the
  seven per-layout panes were drawn as crisp vector shapes in the same style
  (each ~1.5-2.4 KB, supersampled, rounded panes on the shared 26 px padding).
- Docs: `docs/guide/Lua-layout.md` + `.wiki/Lua-layout.md`; `Lua-Widgets` tables,
  `.wiki/_Sidebar.md`, `Home`/`docs/guide/README.md`, `README.md`,
  `config/config.toml` comment + `[widget.lua.layout]` example updated.
- Tests: `tests/lua/test_modules.lua` adds a `layout` scenario (monitor
  selection, symbol mapping, click/scroll dispatch, right click false,
  drop-down marker/callback, `M.init` watch, custom `layouts`, per-layout icon
  map + unknown fallback, dropdown row icons, icon_only) — 203 Lua checks pass
  (C suite later grew to 174 with the 0.7.0 config-list tests).

### 12.15 0.7.0 — dynamic Lua styling/errors, SIGHUP reload, split architecture, dynamic caps, CI and backend scope

- **Non-blocking Lua API (`panel.exec_async`)**: `panel.exec_async(cmd, cb)`
  forks `/bin/sh -c cmd`, reads stdout through a non-blocking pipe polled by the
  main loop (64 KiB cap, trailing CR/LF trimmed) and invokes `cb(stdout)` at
  EOF; `panel.exec`/`panel.watch`/`exec_async` child plumbing now lives in new
  `src/lua_children.c` with structs/constants shared via
  `src/lua_widget_internal.h`; watches/exec jobs are dynamic arrays that double
  from 4 (`lua_children_stop` kills/unrefs everything on destroy/reload), and
  `lua_widget_watch_fd_count()` lets `src/main.c` size its `pollfd` array
  dynamically (old `LUA_WATCH_MAX_FDS`, `LUA_WATCH_MAX`, `LUA_EXEC_ASYNC_MAX`
  removed).
- **Dynamic Lua text styling**: `M.text(opts)` may return a table
  `{ text = "...", fg = "#rrggbb[aa]", bg = "#rrggbb[aa]" }` (text required;
  colours validated by `parse_color`, invalid ignored). `fg` overrides text and
  icon colour; `bg` fills a rounded pill behind the widget. New host options
  `bg_radius` (4, 0..32), `bg_margin_x`/`bg_margin_y` (0, 0..32) in
  `[widget.lua.<name>]`; styles reset on each `text()` call.
- **Recoverable Lua errors**: `lw_fail()` logs `[lua] widget '<name>': <phase>:
  <error>`, marks `broken`, increments `fail_count` (cap 30) and schedules
  `retry_at` with `lw_backoff_ms`: 1 s, 2 s, 4 s, 8 s, 16 s, then 30 s. While
  broken the widget shows `!<name>` (via `snprintf(ph, sizeof(ph), "!%.56s",
  d->name)`) and ignores click/scroll. `lw_tick` waits for `retry_at` then
  `lw_retry()` unrefs the module, stops children, clears drop-down state,
  forgets `package.loaded[<name>]`, reloads the `.lua` file, runs
  init/tick/text and redraws. Initial load failure creates a broken widget
  instead of aborting; success resets `broken/fail_count/retry_at`. Error
  paths cover loading, `text`, `click`, `scroll`, `dropdown` and row callbacks.
- **Live reload (`SIGHUP`)**: `src/main.c` handles `SIGHUP` (`g_reload_requested`
  flag processed at the top of the poll loop): parses/validates a new config
  into `ConfigStore new_store`; on failure logs `mbar: reload: %s (keeping
  current config)`. On success: `destroy_bars`, `lua_widget_shutdown`,
  `config_clear_widget_lists(&g_store.cfg)`, assign `g_store`/`g_cfg`, reload
  icons/theme, `create_bars`, re-apply cached `g_keyboard_layout`, re-apply
  IPC state and refresh bars. Compositor IPC connection, tray, notification
  history/server, toasts and wallpaper keep running; `[toast]`/`[wallpaper]`
  structural changes still require a restart. **Live-test bug fixed**: the
  reload path freed the main `pollfd` array without clearing `fds`/`fds_cap`,
  so a config with enough watch fds (the real user config) reused freed memory
  and segfaulted right after the reload log line; now `fds = NULL; fds_cap = 0;`
  after `free(fds)` and the next loop grows a fresh array (verified with the
  full user config: process alive, both bars recreated, 0 warnings).
- **Architecture split**: `src/tray.c` metadata/icon/resolve block moved to new
  `src/tray_icon.c` with shared structs/prototypes in `src/tray_internal.h`;
  `tray.c` keeps SNI host/observer discovery, menu glue and item table
  (`TrayState.items` dynamic, `MAX_ITEMS` removed; `tray_item_icon_at`
  exported). `src/lua_widget.c` keeps widget/module lifecycle, styling and
  drop-down rendering; child-process/Lua-call helpers moved to
  `src/lua_children.c`. `src/lua_widget.h` exposes
  `lua_widget_watch_fd_count()`.
- **Dynamic caps**: `BarCfg.left/center/right` are now `char **` with
  `nleft/ncenter/nright` + capacities (`side_append` / dynamic
  `parse_string_array`, `config_clear_widget_lists`), removing
  `MAX_WIDGETS_PER_SIDE 16`; `Bar.widgets` is a growing `Widget **` (remove
  `MAX_BAR_WIDGETS 48`); Lua widget registry (`g_widgets`) grows via realloc
  (remove `LW_MAX_WIDGETS 32`); watch/exec arrays grow; main pollfd array grows;
  tray item array grows. Remaining fixed bounds: `LUA_DROPDOWN_MAX 32` rows,
  `TRAY_MAX_PIXMAPS 64`. `Makefile` now declares header dependencies
  (`HDR := $(wildcard src/*.h src/widgets/*.h)`, `$(OBJ): $(HDR)`,
  `$(TESTBIN): $(HDR)`) so struct layout changes cannot leave stale objects.
- **Wayland-standard backend scope**: new `docs/guide/Backends.md` + wiki page
  documenting the MangoWM IPC backend (`mmsg` streams/commands), mapping of
  `ext-workspace-v1` and `zwlr_foreign_toplevel_management_v1`, why neither is
  shipped in 0.7.0, compatibility matrix, future `BackendOps` design and steps
  to add a backend.
- **CI**: new `.github/workflows/ci.yml` (push main/PR/manual: warning-free
  build check, `make test`, `mbar -v`, `mbar -p -c config/config.toml`; second
  job builds and tests with `make SANITIZE=1` and ASan/UBSan env);
  `.github/workflows/release.yml` on `v*` tags checks VERSION == tag, builds
  dist + packages (nfpm deb/rpm, Arch package in `archlinux:base-devel`
  container), writes `SHA256SUMS` and publishes a GitHub Release with
  `--generate-notes`. `Makefile` gains `SANITIZE=1` (`-fsanitize=address,undefined
  -fno-omit-frame-pointer -fno-sanitize-recover=all` in CFLAGS, sanitizer flags
  in LIBS) and includes `.github` in the `dist` tarball.
- **Tests**: new `tests/fixtures/config-many.toml` (20/10/20 widgets on one
  bar) with 5 C checks in `tests/test_unit.c` (load, counts, left[19]/right[19],
  validate, clear) — C suite **174 passed, 0 failed**; Lua suite **203 passed,
  0 failed**. Sanitizer build/tests (`ASAN_OPTIONS=detect_leaks=0
  UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 make SANITIZE=1 test`) pass
  C 174 / Lua 203. Live host checks: 12 watches/widget, 41 widgets + 74 watches
  on one bar (fds=85, `w12`×6 + `w-changed` + clock rendered), dynamic styling
  pill, broken-module placeholder `!errtest` recovering to `recovered`, SIGHUP
  reload adding a new date widget and re-reading modified `styletest.lua`
  (`reloaded`).
- **Docs**: `Lua-Widgets` (dynamic styling, error recovery/reloading, dynamic
  watch limits, 0.7.0 changes), `Configuration` (SIGHUP reload section),
  `Backends`, `README` (features, What's new in 0.7.0, Backends link, 0.7.0
  package names), `docs/guide/README.md`/`.wiki/Home.md`/`_Sidebar.md`,
  `config/config.toml` comments/header, `docs/ARCHITECTURE.md` layout/refactor
  notes, `docs/SPEC.md` 12.15; `.wiki` synced.

### 12.16 0.8.0 — Reactor/StateBus architecture, transactional config, Lua host upgrade, static archives and CompositorBackend seam

The 0.8.0 refactor was done in five phases (commits `72356d2`, `58340d8`,
`e4fe5e1`, `65b9fb9`, `5ab633a`). The C/Lua test counts quoted in 12.15 remain
historical.

**Phase 0 — build deps, config rollback, uniform widgets**

- `Makefile` generates per-object header dependencies with `-MMD -MP` and
  includes them with `-include $(DEPS)`; the full-rebuild `HDR` variable is
  gone. `.gitignore` ignores `*.d`.
- `config_load()` is transactional: a failed parse/validation frees the
  previously accumulated dynamic bar/widget lists, and a duplicated `left=` key
  replaces the old value instead of leaking it.
- `Widget.name` widened to `WIDGET_NAME_MAX 80` (fits `"lua:"` plus a 64-byte
  module name).
- `widget_create()` is uniform: `lua:*` goes through the same factory and has
  `ops->init` called exactly once (Lua widgets use `lw_init_op()` in
  `src/lua_widget.c`).
- `bar_request_redraw()` was removed; `bar_redraw()` is the single redraw API.
- Tests grew 174 → 184 C checks (rollback/leak regressions, new fixture
  `tests/fixtures/config-invalid.toml` and others).

**Phase 1 — core: arena, Reactor, ConfigArena, thin main**

- New `src/core/arena.{h,c}`: 16-byte-aligned bump allocator in 16 KiB blocks
  (`arena_init/destroy/alloc/alloc0/realloc/strdup/strndup/printf/bytes_used`).
- New `src/core/reactor.{h,c}`: one poll loop, signalfd, a timerfd with a
  min-heap (timers sleep to the earliest deadline; no hardcoded 250 ms
  wakeups), dynamic extra pollfds (`reactor_set_extra_fds`), callbacks may add
  or remove watches while the loop runs, and `prepare`/`after`/`cancel` hooks
  for Wayland read prepare/cleanup; `reactor_now_ms()` is the monotonic clock.
- New `src/core/dbus_glue.{h,c}`: bridges libdbus watch and timeout functions
  into the Reactor for the notification and tray connections.
- New `src/core/app.{h,c}` owns `struct App` (dynamic bars array, dynamic
  monitors/clients, notification, toast, tray, wallpaper, StateBus, watcher
  streams, timers, signalfd). `src/main.c` is now a thin CLI (`-c`, `-p`, `-v`,
  `--log`); `src/version.h` holds `MBAR_VERSION`.
- Configuration is arena-backed: `ConfigArena { Arena arena; Config cfg; }`,
  `config_load(ConfigArena *, path, err, errlen)`, `config_validate()`,
  `config_diff(old, new) -> unsigned` with bits `CONFIG_DIFF_BARS`, `GENERAL`,
  `THEME`, `LUA`, `TOAST`, `WALLPAPER`, `NOTIFICATIONS`. A failed `SIGHUP`
  reload destroys the candidate arena and keeps the current config
  (`mbar: reload: %s (keeping current config)`). Removed `ConfigStore`, `g_cfg`
  aliasing, `MAX_BARS`, fixed `MAX_WIDGET_TYPES`,
  `MAX_WALLPAPER_MONITORS` and `vals[][64]` (dynamic arrays now).
- `SIGHUP` reload is diff-based: bars and Lua always rebuilt; `[notifications]`
  enable/disable handled at runtime (history preserved while notifications stay
  enabled); `[toast]` uses `toast_reload()` (self-contained config copy);
  `[wallpaper]` recreated on a `WALLPAPER` diff; services no longer hold
  `const Config *` pointers into the arena. `src/toast.{h,c}`,
  `src/notify.{h,c}` (`notify_connection()`), `src/tray.{h,c}`
  (`tray_connection()`) and `src/wallpaper.c` (cfg pointer dropped) were
  updated. SIGHUP keeps the compositor, tray, notification history and
  wallpaper process, and logs `[reload] configuration and Lua modules reloaded
  (SIGHUP)`.
- Signals arrive through `signalfd` (`SIGINT`/`SIGTERM`/`SIGUSR1`/`SIGHUP`);
  `SIGUSR1` prints the memory report; Lua watch/exec children reset the signal
  mask before `exec` (`src/lua_children.c`) so blocked signals are not
  inherited.
- Tests 184 → 195 C checks, plus `tests/core_selftest` (100 checks; links
  `arena.c` and `reactor.c`).

**Phase 2 — StateBus, pure bar components, selective redraw**

- New `src/core/statebus.{h,c}`: dynamic topic subscription registry with
  topics `STATEBUS_TOPIC_MONITORS`, `CLIENTS`, `KEYBOARD`, `TRAY`, `NOTIFY`,
  `THEME`, `CONFIG`, `ALL`; publication delivers only matching bits and
  callbacks may unsubscribe.
- `WidgetOps` gained `uint32_t topics`: taglist subscribes `MONITORS`, taskbar
  `CLIENTS`, tray `TRAY`, notifications `NOTIFY`, keyboard `KEYBOARD`; the rest
  leave it 0. Bars subscribe to
  `MONITORS|CLIENTS|KEYBOARD|TRAY|NOTIFY`.
- New `src/bar_layout.{h,c}`: pure layout engine (`BarLayoutSpec`, `LayoutBox`,
  `bar_layout_compute`, `bar_layout_hit`, `bar_layout_free`) with explicit
  left/center/right arrays, deterministic proportional center shrinking and
  headless unit tests.
- New `src/bar_autohide.{h,c}`: pure autohide state machine (`enabled`, `hidden`,
  `hide_at`; enter/motion/leave/poll/arm/cancel/should_hide/hide/show).
- New `src/bar_dropdown.c`: popup surface lifecycle, grab and deferred close
  extracted from `bar.c`; `src/bar_internal.h` holds `struct Bar` and internal
  prototypes.
- `src/bar.c` became a thin coordinator (surface, layout, render, routing) with
  selective redraw: `bar_redraw()` sets full dirty; `bar_state_changed(topics)`
  marks only subscribed widgets/topics dirty; redraw computes the damage bounds
  and commits only dirty rects via the new
  `wayland_surface_commit_damage(surface, buffer, x, y, w, h)` in
  `src/wayland.{h,c}` instead of always damaging the full bar.
- Live verification: partial damage commits `(230,0,428,34)` for a taskbar
  focus switch and `(8,0,216,34)` for a taglist change; dropdown and autohide
  verified.
- Tests 195 → 255 C checks (layout center-shrink/overflow/hit-testing,
  autohide state machine, statebus).

**Phase 3 — Lua contexts, scriptable StateBus, unified drop-down, dynamic caps**

- Lua widget contexts: globals `g_current`, `g_widgets`, `g_nwidgets` and `L`
  removed; a `LuaWidgetCtx` is bound as a closure upvalue (lightuserdata index
  1) of every `panel.*`/`mbar.*` function; a per-widget environment table
  `{ __index = _G, panel = ..., mbar = ... }` is installed as the module
  chunk's `_ENV`. Modules are loaded with `luaL_loadfile` instead of
  `require()`. Lookup searches `<dir>/<name>.lua` or `<dir>/<name>/init.lua`
  in the configured `[lua] dir`, `/usr/share/mbar/modules/`, then
  `./modules/`. `src/lua_widget_internal.h` now defines `LuaHost` (shared
  `lua_State *L`, dynamic widget registry, `StateBus *bus`, `int bus_sub`,
  `bool publishing_lua`), `LuaWidgetCtx`, dynamic `LuaSub` and `LuaDDItem`
  arrays; `lua_host()` is the accessor. `lua_widget.h` exposes
  `lua_widget_set_bus(StateBus *)` and `lua_widget_set_backend(CompositorBackend
  *)`.
- Scriptable StateBus from Lua: `mbar.subscribe(topic, fn)` calls
  `fn(topic, payload)` for built-in events (topics `monitors`, `clients`,
  `keyboard`, `tray`, `notify`, `theme`, `config`) and custom topics;
  `mbar.publish(topic, payload)` publishes custom state (e.g. workspaces from
  `hyprctl`/`swaymsg`) and can also fire built-in topic bits. C bars/widgets
  receive built-in publications through the StateBus
  (`lua_host_on_statebus`; the `publishing_lua` guard prevents loops).
  `statebus_topic_bit(name)` maps the built-in names. Per-widget subscriptions
  live in a dynamic `LuaSub` array (no `LUA_SUB_MAX`).
- Unified drop-down: `dd_lines[32][128]` and `LUA_DROPDOWN_MAX` removed; a single
  dynamic `LuaDDItem *dd_items` vector grows on demand (`dd_items_cap` doubles)
  and serves both `lines` (static text rows, `dd_interactive = false`) and
  `items` (clickable rows with Lua callback refs and separators). Row label text
  is still truncated to `LUA_DROPDOWN_LINE` (128); the `M.text` style table,
  error backoff and `!<name>` placeholder from 0.7.0 remain.
- Async output: the inline 64 KiB `char buf[65537]` in `LuaExecAsync` was
  replaced by the heap-grown `ByteBuf { char *data; size_t len, cap; }`
  (`src/core/bytebuf.{h,c}`, doubling from 64 bytes) while the accumulated
  output is still capped at `LUA_EXEC_MAX` (64 KiB). `tests/bytebuf_selftest.c`
  adds 100 checks. Watches still use the fixed `LUA_WATCH_BUF` 512 line buffer.
- Dynamic caps: monitors/clients arrays in `App` and `BarState` are dynamic
  (`ipc_parse_monitors/clients` grow `**out, *count, *cap`); widget types and
  options are dynamic in config; no fixed monitor/client/bar/widget-type caps.
  Remaining fixed limits: `LUA_DROPDOWN_LINE` 128 (row label text),
  `LUA_WATCH_BUF` 512, `LUA_EXEC_MAX` 64 KiB and tag limit `TL_MAX_TAGS` 64.
- Tests: C 255 → 260 passed; core self-test 100; bytebuf self-test 100; Lua 203
  passed; sanitizer clean. Live verification: module A subscribing to custom
  `workspaces` + built-in `monitors` and using `panel.watch`/`panel.exec_async`;
  module B publishing custom + built-in topics each tick; rendered
  `a:ws59:watch-ok:async-ok:m66  b61`.

**Phase 4 — static archives and CompositorBackend seam**

- `Makefile` splits the build into internal static archives: `libmbar_core.a`
  (`src/core/*` + `src/config.c` + `src/log.c`), `libmbar_gfx.a` (`render`,
  `theme`, `icon`, `capture`), `libmbar_wayland.a` (`wayland`,
  `platform/mango_ipc`, xdg-popup-stub, generated layer-shell/idle-inhibit
  protocols) and `libmbar_services.a` (`notify`, `toast`, `tray`, `tray_icon`,
  `dbusmenu`, `wallpaper`). UI objects (`src/main.c`, `bar*`, `widget`, `lua*`,
  `widgets/*`) link against the archives with
  `-Wl,--start-group ... -Wl,--end-group`. `.gitignore` ignores `*.a`, `make
  clean` removes the archives, and `make dist` still copies `src/` (including
  `src/platform/`).
- New `src/platform/backend.h`: `CompositorBackend` vtable
  (`CompositorBackendOps`: name, open, close, query, dispatch,
  watch_open/watch_fd/watch_drain/watch_close, parse_monitors, parse_clients,
  parse_keyboardlayout) plus inline wrappers `backend_query/dispatch/
  watch_open/watch_fd/watch_drain/watch_close/parse_monitors/parse_clients/
  parse_keyboardlayout` and `backend_name()`; all NULL-safe.
  `mango_backend_create(char *err, size_t errlen)` and
  `compositor_backend_destroy()`.
- `src/ipc.{c,h}` moved to `src/platform/mango_ipc.{c,h}` (MangoWM IPC transport
  + data model `IpcMonitor`/`IpcClient`/`IpcTag` + parse helpers);
  `src/platform/mango_ipc.c` implements the `CompositorBackend` vtable
  (`name = "mango"`), wrapping `ipc_query`/`ipc_dispatch`/`ipc_watch_*`/
  `ipc_parse_*`/`ipc_free`. `ipc_new()` now creates the object even if the
  initial connect fails (one-shot queries reconnect on demand), so a compositor
  started later is picked up.
- All call sites migrated to the backend seam: `App.backend`; bars
  (`bar_create()` takes `CompositorBackend *`, `bar_backend()` accessor);
  taglist/taskbar (`backend_dispatch()`); keyboard (uses `bar_backend()` instead
  of its own `Ipc`); Lua host (`lua_widget_set_backend()`,
  `panel.dispatch`/`panel.query`); watcher streams via `backend_watch_*`;
  parsers via `backend_parse_*`.
- Tests: C 260 → 268 passed (8 new backend NULL-safety checks); core 100;
  bytebuf 100; Lua 203; `make SANITIZE=1 test` clean; live bar with
  taglist/taskbar/keyboard/clock/date rendered (`US` layout, tags, taskbar) with
  0 warnings after a focus switch.

**Final 0.8.0 fix — scroll direction**

- Wayland pointer-axis values are positive for scrolling down, but the widget
  contract (and docs) define `delta > 0` as scroll up. `bar_axis()` now passes
  `bar_scroll_delta(value)` (negated) to `ops->scroll`; scrolling down lowers
  audio volume (the reported bug) and cycles backward in layout/mpris/taglist.
  Added 3 C checks (`test_bar_scroll_delta()`) → C 271; verified live with a
  Lua widget printing the received delta (`-15` for wheel down, `+15` for up).

**0.8.0 totals and docs**

- Total test counts: **C 271 passed, 0 failed; core_selftest PASS (100 checks);
  bytebuf_selftest PASS (100 checks); Lua 203 passed, 0 failed**;
  `make SANITIZE=1 test` clean; the normal build is warning-free.
- Docs: `docs/ARCHITECTURE.md` rewritten for the 0.8.0 layers (and copied to
  `.wiki/Architecture.md`); `Lua-Widgets` module-environment/loading and
  StateBus sections; `Backends` updated from "future BackendOps" to the
  implemented seam; `Development` layout/archives/tests; `Configuration`
  SIGHUP service behaviour; `Installation` and `README` 0.8.0 versions and
  highlights; guide/wiki pages kept in sync.

### 12.17 0.8.1 — CI portability fixes (Pango 1.52, fortify warnings, SVG loader)

Patch release so the tag-triggered release workflow runs end-to-end on Ubuntu 24.04.

- **Pango 1.52 compatibility**: `src/render.c` uses `PANGO_WRAP_NONE` only under
  `#if PANGO_VERSION_CHECK(1, 56, 0)`; older Pango (Ubuntu 24.04 ships 1.52)
  falls back to `PANGO_WRAP_WORD_CHAR`. With ellipsize + fixed width both still
  produce a single line (verified with a probe on Pango 1.59: all wrap modes
  yield `lines=1` for a long string).
- **GCC 13 / fortify warnings**: `clock.c` and `date.c` day buffer `char buf[8]`
  → `char buf[16]`; `keyboard.c` `char text[160]` → `char text[256]` in
  `kb_measure`/`kb_draw` so `"%s %s"` of glyph+display (up to 64+128) cannot
  truncate. Built warning-free on GCC 13 with `_FORTIFY_SOURCE=3` in CI.
- **SVG icon tests need a loader**: ubuntu-24.04's `gdk-pixbuf` does not load
  SVG without `librsvg2-common`; `icon_lookup("mbar-fit-svg", 20)` failed in
  both CI jobs (RESULT 270 passed, 1 failed). CI and release workflows now
  install `librsvg2-common`; the deb already suggests `librsvg2-common` and the
  rpm spec recommends `librsvg2`.
- **Commits**: `67b8945` (Pango guard + truncation fixes) and `8777ac0`
  (`librsvg2-common` + package recommends). CI run 50345138322 on `main`
  passed both jobs; the earlier 0.8.0 runs (CI 50342390543, Release
  50342408231) failed on these three issues.
- Version bumped to 0.8.1 in `Makefile`, `src/version.h`, `src/notify.c`,
  `config/config.toml`, `PKGBUILD`, `packaging/nfpm.yaml`, `rpm/mbar.spec`,
  `debian/changelog`, `README` and `docs/guide/Installation.md`; tarball
  checksum re-pinned in `PKGBUILD`; release workflow verifies the built
  tarball matches that pin and strips the packaged binary. No functional
  changes; tests unchanged: **C 271, core 100, bytebuf 100, Lua 203**,
  `make SANITIZE=1 test` clean.

### 12.18 0.8.2 — vertical bars, workspace/window previews, service and lifecycle fixes

Feature release. All WIP changes from the 0.8.2 cycle are included; tests were
extended from C 271 to **C 320**, with core 100, bytebuf 100 and Lua 203
unchanged.

- **Vertical bars**: `[bar-N] position` accepts `top | bottom | left | right`.
  Effective thickness is `bar_cfg_thickness()`: horizontal bars use `height`;
  vertical bars use `width` when it is non-zero, otherwise `height` (both are
  validated 8..512; `width` may be `0`). Vertical bars anchor to the full output
  height (`full_height`, `set_size(0)`), while horizontal bars use `height` as
  thickness. Content is drawn through a rotated cairo surface (clockwise),
  input is mapped back with
  `bar_surface_to_logical` (`ly = surface_w - 1 - sx`, `lx = sy`), damage rects
  map through `bar_logical_to_surface_rect`, autohide slivers/margins sit on the
  bar's edge, and drop-downs open beside the bar clamped to the bar length.
  Config validation rejects unknown positions and out-of-range widths; `-p`
  reports `[bar-N] width must be 8..512` / `position must be
  top|bottom|left|right`.
- **Taglist workspace previews**: `preview` on `[widget.taglist]` accepts
  `true | 1 | yes | hover | hover-open` (boolean or string); `preview_delay_ms`
  defaults to 350, `preview-autohide-delay` (aliases `preview_autohide_delay`,
  `preview_autohide_delay_ms`) defaults to 300, and `preview_width` defaults to
  240 (clamped 140..640). A hovered/clicked tag shows a mini map of its
  workspace: monitor outline, window rectangles with app icons, z-order with
  focused/tiled/floating tint, and a minimized strip. Clicking a window row
  dispatches `view,<tag>` followed by `focusid client,<id>`. The pure geometry
  helper `tag_preview_map_rect(...)` is unit-tested.
- **Taskbar and tray**: taskbar preview hover switches immediately to the
  window under the cursor; `preview-autohide-delay` (hyphen or underscore)
  defaults to 300; the Close button restores minimized clients (label
  `Restore`), and middle click toggles minimized via `restore_minimized`. Tray
  drop-downs open anchored to the clicked icon (`bar_dropdown_open_at`), skip
  hidden dbusmenu rows, and resolve path-form SNI item addresses such as
  `org/ayatana/NotificationItem/steam`.
- **Notifications and toasts**: `image-data` / `icon_data` hints are decoded as
  RGBA with stride/channel handling and premultiplied alpha; a replacement
  notification keeps its id; popup expiry uses `popup_until` instead of the
  history `expire_at`, so short client timeouts are not cut further; icon cache
  entries are freed on replace/remove. The server checks that
  `dbus_bus_request_name` actually acquired `org.freedesktop.Notifications`.
- **Lua host**: `panel.watch` and `panel.exec_async` children run in their own
  process group (`lw_spawn_pipe(..., new_pgroup)`, `pipe2(O_CLOEXEC)`) and are
  killed as a group on teardown; watch output line handling is fixed; a widget
  redraws only when `refresh_text` changes text, icon or colours; `tick_ms <= 0`
  disables the periodic tick; drop-down sizes are computed when height is
  omitted; subscriptions unref on destroy.
- **Services and platform**: Reactor tick timer is only armed as a 4 Hz fallback
  when D-Bus glue is missing; failed reactor hooks cancel cleanly; wallpaper
  monitors are indexed correctly; theme alpha and Qt view/button precedence are
  fixed; weather reads `curl` stdout over a non-blocking pipe (no temp files),
  kills the child on abort and uses a 65 KiB buffer; `modules/cpu_temp.lua`
  scans `/sys/class/hwmon/hwmon0..15/temp1..8_input` directly; the `date`
  widget shares `clock_create_kind` in `src/widgets/clock.c` (`date.c` removed),
  ticks at midnight and supports `monday_first`; icon/surface/state-bus leaks
  and fd lifecycle issues were fixed across bar, dropdown, tray, toast and
  notification code. `bar_blit_damage` and dropdown blits only clear dirty
  regions on a successful commit.
- **Tests**: 49 new C checks (C 271 → 320) cover vertical config validation and
  diffing, `bar_surface_to_logical`, logical→surface damage mapping, autohide
  margins, dropdown placement, vertical layout/hit-testing, tag preview map
  geometry and preview config options. `make test` passes C 320, core 100,
  bytebuf 100, Lua 203; `make SANITIZE=1 test` is clean.
- **Docs**: wiki and guide de-duplicated — `Widget-Options.md` is the sole option
  reference (all built-in and bundled Lua tables, vertical/preview options);
  `Widgets.md` describes behaviour/interactions only; `Configuration.md` covers
  sections, colours, reload and logging; Lua module pages keep behaviour and a
  quick start and link to `Widget-Options` instead of repeating option tables or
  examples; `Lua-Widgets.md` drops changelog/history and bundled-widget tables;
  `Troubleshooting.md` links to the owning page; `Home.md`/`docs/guide/README.md`
  is a concise landing with one documentation index; the root `README.md` was
  reduced to features, 0.8.2 highlights, install and docs links (older release
  notes link to GitHub Releases). All guide pages plus `Architecture.md` are
  mirrored to the wiki; `Installation`, `Development`, `Credits` and the root
  README carry 0.8.2 references.
- **Version/package metadata**: `Makefile`, `src/version.h`,
  `src/notify.c` (`GetServerInformation` now uses `MBAR_VERSION` instead of a
  hard-coded string), `config/config.toml`, `PKGBUILD` (including the
  reproducible tarball checksum), `packaging/nfpm.yaml`, `rpm/mbar.spec`
  (version + changelog), `debian/changelog`, `README`, `Installation` and
  `Development` updated to 0.8.2. Release artifacts: source tarball, `.deb`,
  `.rpm`, Arch package and `SHA256SUMS`, built by the tag-triggered workflow on
  `v0.8.2`.

### 12.19 0.8.3 — panel menu, keyboard layout picker, cursor shapes and minimal example config

Feature and hardening release. All WIP changes from the 0.8.3 cycle are
included; tests were extended to **C 648**, core 100, bytebuf 100 and
**Lua 213**, all passing.

- **Panel menu and `[quick_menu]`**: right-clicking unused bar space opens a
  drop-down panel menu rendered through the existing drop-down engine
  (`panel-menu` widget): "Reload config", "Quick settings" (submenu: Back,
  Autohide ON/OFF, Theme `none|auto|gtk|qt` cycle, Wallpaper ON/OFF, Edit
  config, Reload config & Lua) and user commands from `[quick_menu] items`.
  Quick settings toggle runtime state live: disabling autohide shows the bar
  and re-applies the exclusive zone, theme/wallpaper changes go through the
  `BarPanelOps` callbacks (`theme`, `set_theme`, `wallpaper_enabled`,
  `set_wallpaper_enabled`, `config_path`, `reload`), "Edit config" launches
  `$VISUAL`/`$EDITOR` (terminal editors in foot/kitty/alacritty/wezterm/
  gnome-terminal/xterm, else `xdg-open`) and "Reload config & Lua" triggers the
  standard reload. `quick_menu_parse_item` trims `"Label = command"` on the
  first `=` or recognizes `"---"`; invalid entries are skipped, leading/
  trailing/consecutive separators collapse, and a divider is inserted before
  the first command. Commands are spawned detached (`setsid`, `/bin/sh -c`,
  stdio on `/dev/null`). `[quick_menu]` only accepts `items`; changes are
  tracked by `CONFIG_DIFF_QUICK_MENU`. `src/config.h` documents the section.
- **Keyboard layout picker**: `[widget.keyboard]` gains `layouts` (CSV override,
  e.g. `"us,ru"` or full names) and `mango_config` (path override with `~`
  expansion). When `layouts` is empty the list is read from MangoWM's config:
  last `xkb_rules_layout` / `xkb_rules_variant` pair in
  `$XDG_CONFIG_HOME/mango/config.conf` or `~/.config/mango/config.conf`
  (`kb_parse_mango_config`), parsed into entries by `kb_parse_layout_list`
  (up to `KEYBOARD_MAX_LAYOUTS` = 16, trimmed CSV, variants appended to labels).
  Left click or mouse wheel cycles layouts using `switch_keyboard_layout,<i>`
  (falling back to `switch_keyboard_layout` when fewer than 2 layouts exist);
  middle/right click opens a layout drop-down (active entry marked, click
  selects; without a list it shows the info row and "Next layout" fallback).
  Layout matching prefers exact base match over substring (`Russian` no longer
  matches `us`) and matches variant entries before plain base labels.
- **Cursor shapes**: new `protocols/cursor-shape-v1.xml` plus generated
  `src/cursor-shape-v1-protocol.c/.h` (MIT, bundled like the other protocol
  files; Makefile links `-lwayland-cursor`). `wayland.c` binds
  `wp_cursor_shape_manager_v1`, creates a per-pointer
  `wp_cursor_shape_device_v1` and sets `WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT`
  (the default arrow; `wayland.c:254-261`), with the old `wl_cursor` theme
  fallback when the compositor does not advertise cursor-shape. Global removal
  destroys the manager/device and the idle-inhibit manager
  (`registry_global_remove`, `wayland.c:203-225`); teardown destroys both.
- **Minimal example config**: `config/config.toml` is now a short copyable
  example with date, clock, taglist, tray, taskbar and notifications/toasts
  only (`[bar-1]` top with `left=["taglist"]`, `center=["taskbar"]`,
  `right=["date","clock","tray"]`; `[notifications] enabled=true`;
  `[toast] enabled=true`), with a commented `[quick_menu]` sample and optional
  widget hints. `tests/test_unit.c` (`test_preview_config_opts`) now validates
  this example config (one top bar, expected widget lists, notifications and
  toasts enabled) instead of expecting preview options in the default file.
  `Configuration.md` gains an "Example config" section, a "Panel menu
  (`[quick_menu]`)" section and quick-menu note in the reload section;
  `Widgets.md` documents keyboard picker interactions; `Widget-Options.md`
  adds `layouts` and `mango_config`; `Installation.md` mentions wayland-cursor
  and 0.8.3 packages; `README.md`, `docs/guide/README.md`, `Development.md`
  and the `.wiki` mirrors were updated.
- **Hardening and fixes**: StateBus unsubscribe-during-publish safety; deferred
  D-Bus glue destroy; tray item-id tracking and SNI path/name validation;
  notification `image-data` validation; icon negative-cache eviction; input
  parsing guards in clock, weather and sysmon; Lua option coercion and
  watch/async child cleanup; NetworkManager `nmcli` field fix; shell quoting in
  the audio modules; capture temp-file handling.
- **Tests**: `tests/test_unit.c` adds quick-menu parser/config/diff tests,
  keyboard layout parsing/matching tests and example-config checks;
  `tests/lua/test_modules.lua` adds module tests. `make test` passes C 648,
  core 100, bytebuf 100, Lua 213; `make SANITIZE=1 test` is clean.
- **Live check**: bar started under Xvfb/Wayland harness with horizontal and
  vertical (`position = "left"`/`"right"`) configs; `mbar -p` validates both the
  example config and the release configs.
- **Version/package metadata**: `Makefile`, `src/version.h`,
  `config/config.toml`, `PKGBUILD` (including the reproducible tarball
  checksum), `packaging/nfpm.yaml`, `rpm/mbar.spec` (version + changelog),
  `debian/changelog`, `README`, `Installation`, `Development`, guide/wiki
  pages and SPEC updated to 0.8.3. Release artifacts: source tarball, `.deb`,
  `.rpm`, Arch package and `SHA256SUMS`, built by the tag-triggered workflow on
  `v0.8.3`.

### 12.20 0.8.4 — transparency controls, upright vertical bars, custom IPC Lua and review fixes

Feature, hardening and performance release. All WIP changes from the 0.8.4
cycle are included; tests pass at **C 688**, core 100, bytebuf 100
and **Lua 213** with a warning-free build and ASan/UBSan run.

- **Transparency controls**: new `opacity` and `bg_opacity` config keys at
  `[general]` and `[bar-N]` (inheritance through the config helpers), plus
  `dropdown_opacity` / `dropdown_bg_opacity` for drop-downs, panel menu and
  toasts. Built-in widgets accept shared `opacity`, `bg` and `radius` options.
  `src/render.c` gains `parse_color_bg()` to apply opacity to existing colour
  alpha; drop-down drawing paths pass the resolved opacity through
  `bar_dd_opacity()` / `bar_dd_bg_opacity()`. Documentation: Configuration
  "Transparency" section, Widget-Options shared options and per-widget rows,
  Toasts and README.
- **Upright vertical bars**: `[bar-N] rotate = false` keeps widget content
  upright on `position = "left" | "right"` bars; taskbar, tray, taglist,
  weather and drop-down geometry follow the orientation without rotated text.
- **Keyboard layout**: MangoWM config reading follows `source` /
  `source_optional` includes (including globs); cycling uses 1-based
  `switch_keyboard_layout,<1..N>` (scroll down selects the previous layout),
  and the drop-down selects a layout by index. Docs updated in Widgets,
  Widget-Options and Configuration.
- **Custom IPC (Lua) guide**: new `docs/guide/Custom-IPC-Lua.md` with
  workspaces, taskbar, layout, keyboard and tray examples; linked from the
  guide README.
- **Review bug fixes**:
  - clock ticks every second when the format contains `%S`/`%T`/`%X`
    (`schedule_next_tick`);
  - weather parses `temp_F` when `unit` is `F`/`f`;
  - notifications apply `[notifications] history` and `max_items`, strip
    pseudo-markup from bodies, and keep the drop-down row count in sync;
  - caffeine persists its active state across reloads/bars;
  - Wayland output hotplug rebuilds bars (`wayland_set_outputs_callback`,
    `app_outputs_changed`);
  - tray resolves SNI service names to unique owners, matches signals against
    either, and adds per-item match rules with the item path;
  - `panel.exec` and Lua/weather children reset the inherited blocked signal
    mask and `SIGCHLD`; capture polls grim's exit instead of flipping the
    global `SIGCHLD` disposition (no zombie window);
  - config validation guards `err` buffers and documents `background`; CLI
    prints argument errors to stderr and rejects a dangling `-c`.
- **Performance**: removed blocking `dbus_connection_flush()` calls from the
  D-Bus glue pump, notify and tray dispatch/reply paths (outgoing messages
  drain through the reactor's writable watches); compact taskbar icon uses
  `render_icon_fit` (aspect-preserving); duplicate JSON-walker banner and
  unused/duplicate includes removed.
- **Version/package metadata**: `Makefile`, `src/version.h`,
  `config/config.toml`, `PKGBUILD` (including the reproducible tarball
  checksum), `packaging/nfpm.yaml`, `rpm/mbar.spec` (version + changelog),
  `debian/changelog`, `README`, `Installation`, `Development`,
  `Configuration` and SPEC updated to 0.8.4. Release artifacts: source tarball,
  `.deb`, `.rpm`, Arch package and `SHA256SUMS`, built by the tag-triggered
  workflow on `v0.8.4`.

### 12.21 Performance waves (shipped in 0.9.0)

Five commits landed on `main` after the `v0.8.4` release (`30e5ba9`): four
performance waves plus tests and documentation, now shipped as part of `0.9.0`
alongside §12.22. Pre-feature baseline tests pass at **C 837**, core 100,
bytebuf 100 and **Lua 290** with a warning-free build and clean ASan/UBSan run.

- **Direct MangoWM IPC (wave 3)**: `src/platform/mango_ipc.c` connects to
  MangoWM's AF_UNIX socket directly (`MANGO_INSTANCE_SIGNATURE`, or the newest
  `mango-*.sock` in `$XDG_RUNTIME_DIR`) for queries, actions and watches;
  `mmsg` is no longer spawned. `src/lua_children.c` deduplicates identical
  `panel.watch` commands across widgets; `panel.monitors()` and
  `panel.active_layout()` are exposed to Lua.
- **Async capture (wave 2)**: `src/capture.c` streams raw PPM from `grim` over a
  reactor pipe instead of temp files (500 ms default timeout, 32 MiB async /
  64 MiB sync limits, 16384 px max dimension); the synchronous fallback stays
  bounded.
- **Async D-Bus (wave 2)**: tray `Properties.GetAll` and `Introspect` probes use
  async calls with pending-call tracking; tray/notification dispatch and
  outgoing replies use the non-blocking reactor path (`dbus_glue`).
- **Caches and memory (waves 1, 4)**: positive/negative icon LRU caches and
  desktop/Steam icon caches (256 entries each); single-buffered SHM for static
  wallpapers and double-buffered SHM for transitions; generation-tagged Rgba
  colour cache; shared sysmon sample store and weather cache; table-driven
  config parser and extracted `keyboard_parse`.
- **JSON and taskbar (wave 2)**: single-pass JSON parsing in the compositor IPC
  path; taskbar client matching is O(N); duplicate JSON-walker banner and
  duplicate includes removed.
- **Lua modules (wave 3)**: shared `_util.lua` / `_pactl.lua` helpers; network,
  MPRIS and audio modules refresh through watches and `exec_async`.
- **Tests and docs (wave 5)**: C tests grow to 837 and Lua to 290; docs updated
  for direct IPC, async tray, Lua hooks, watch dedup and the new performance
  behavior; `make test` and `make SANITIZE=1 test` are green.

### 12.22 0.9.0 — drag-to-reorder, collapsible tray, pills, floating rounded bars, native previews, unified clock and notification sounds

Release `0.9.0` adds seven feature areas, `[wallpaper.<MONITOR>]` override
validation, and bundled notification audio assets (`sounds/`). `make test`
passes at **C 932**, core 100, bytebuf 100 and **Lua 290** (warning-free and
ASan/UBSan clean).

- **Drag-to-reorder (taskbar & tray)**: `WidgetOps` gains `press`,
  `drag_motion`, `release` and `cursor` hooks; `Bar` tracks `grab_widget` /
  `grab_button`, suspends autohide and `bar_leave` teardown during grabs, and
  maps `WidgetCursor` (`DEFAULT`, `POINTER`, `GRAB`, `GRABBING`) via
  `wayland_surface_set_cursor()`. Both `src/widgets/taskbar.c` and
  `src/widgets/tray.c` use a 6 px drag threshold, a per-widget session-only
  `order_ids` array (preserving relative positions of hidden/unmatched items),
  dimmed dragged items and a 2 px insertion bar. Releasing below threshold
  performs a normal left-click activation.
- **Inline collapsible `[widget.tray]`**: adds `collapsible` (bool, default
  `false`), `collapsed` (bool, default `true` when `collapsible = true`),
  `collapse_icon` (string, default `""`, fallback `▸`/`▾`), `expand_icon`
  (string, default `""`, fallback `◂`/`▴`), `toggle_position` (`"start"` or
  `"end"`, default `"start"`), `pinned` (comma-separated case-insensitive
  substring list matched against item title, or numeric ID when title is empty)
  and `hide_empty` (bool, default `true`). Collapsed mode shows only pinned
  items plus the toggle button; dragging works among visible items without
  disturbing hidden order.
- **`[pill-NAME]` containers**: new `src/widgets/pill.c` groups child widgets
  inside a rounded capsule. Section names must match `pill-[A-Za-z0-9_-]+` with
  total length 6..63 bytes. Keys: `widgets` (required non-empty string list;
  built-in names or `lua:<name>`, no nested `pill-*`), `background` (alias
  `bg`, default `""`), `bg_opacity` (unset or `0..100`), `opacity` (unset or
  `0..100`, treated as `100` when unset), `round` (alias `radius`, `0..64`,
  default `0`), `padding` (`0..64`, default `8`), `spacing` (`0..64`, default
  `6`), `margin` (`0..64`, shorthand for `margin_x`/`margin_y`), `margin_x`
  (`0..64`, default `0`), `margin_y` (`0..64`, default `0`), `border_color`
  (default `"#ffffff20"`) and `border_width` (`0..8`, default `0`). Unknown
  `pill-*` references in `[bar-N]` fail validation; pill edits trigger
  `CONFIG_DIFF_BARS`. Children keep absolute bar-logical coordinates for
  dropdown anchoring, ticks, StateBus topics, hover highlights and pointer
  grabs.
- **Floating & rounded `[bar-N]` panels**: adds `round` (alias `radius`,
  `0..64`, default `0`), `margin` (`0..256`, shorthand for `margin_x`/
  `margin_y`), `margin_x` (`0..256`, default `0`), `margin_y` (`0..256`,
  default `0`) and `border` (bool, default `false`, 4-sided border following
  panel rounding using `border_color` and `border_width`). Partial widget
  redraws fall back to a full redraw when `border` is active or a dirty widget
  overlaps the rounded corner radius. `bar_effective_exclusive()` computes
  `thick + outer_margin` when `exclusive = true` (`0` otherwise), and
  `bar_dropdown_place_margined()` offsets drop-downs cleanly from floating
  bars.
- **Native window previews (`ext-image-copy-capture-v1`)**: adds bundled
  protocol XMLs and generated bindings for `ext-foreign-toplevel-list-v1`
  (HPND), `ext-image-capture-source-v1` (Expat) and `ext-image-copy-capture-v1`
  (Expat). `IpcClient` adds optional `foreign_id` parsed from JSON
  `"identifier"`. `src/capture.c` runs an async fallback chain: native
  foreign-toplevel capture (matched by `foreign_id`, else unambiguous
  `app_id` + `title`) → native output capture cropped to window bounds (visible
  non-minimized windows) → `grim` raw PPM pipe fallback. `src/capture_cache.{h,c}`
  provides `capture_shm_to_cairo()` (`XRGB8888`/`ARGB8888`/`XBGR8888`/`ABGR8888`,
  inverse `wl_output_transform`, crop, aspect-preserving box-filter downsample)
  and a headless-tested LRU thumbnail cache (`16` entries, `8 MiB` max,
  stale-while-revalidate refresh at `2000 ms`). `bar_dropdown_resize()` resizes
  open taskbar previews smoothly when frames arrive or fail; `app_cleanup()`
  calls `capture_set_wayland(NULL)` before `wayland_destroy()`.
- **Unified `clock` widget (`date` removed)**: the standalone `"date"` widget
  entry is removed from `widget.c`, `config.c` pill built-ins, default layout
  (`right = ["clock", "sysmon", "tray"]`) and `config/config.toml`
  (`right = ["clock", "tray"]`). `src/widgets/clock.c` defaults to
  `format = "%a %d %b %H:%M"`, `alt_format = "%H:%M:%S"` (empty hides the
  calendar footer and shrinks height from 262 px to 236 px) and
  `calendar = true`; `clock_format_tick_kind()` parses `strftime` specifiers
  ignoring escaped `%%`, toggles only on `BTN_LEFT`, and resets the displayed
  month on close.
- **Notification sounds, DND & hot-reload**: `[notifications]` adds `sound`
  (default `"none"`), `sound_low`, `sound_normal`, `sound_critical` (default
  `""` = inherit), `sound_cmd` (default `""`, whitespace-split `execvp`, max 32
  tokens, `%s` substitution), `sound_volume` (`0..100`, default `100`),
  `sound_cooldown_ms` (`0..10000`, default `250`) and `respect_sound_hints`
  (bool, default `true`). Five synthesized WAV presets live in `sounds/`
  (`default.wav`, `pop.wav`, `chime.wav`, `bell.wav`, `alert.wav`,
  GPL-3.0-or-later, installed to `$(PREFIX)/share/mbar/sounds/`). `GetCapabilities`
  advertises `"sound"`; `Notify` parses `suppress-sound`, `sound-file`
  (`file://` / `file://localhost/` stripped) and `sound-name` (debug-logged),
  skipping sound on `replaces_id != 0`. Playback forks detached (`setsid()`,
  stdio on `/dev/null`, signal mask reset) and tries `pw-play` → `paplay` →
  `aplay` via direct `execvp`. Process-wide Do Not Disturb (`g_dnd`) suppresses
  sound (preserving history and toasts), mutes the bell visual, toggles via
  bell right-click or the header `DND` button, and survives `SIGHUP` reloads.
  In-place config updates run via `notify_update_cfg()` when notifications stay
  enabled.
- **`[wallpaper.<MONITOR>]` validation**: `config_validate()` now validates
  every explicitly set override field (`effect`, `animation_ms`, `order`,
  `mode`) on `[wallpaper.<MONITOR>]` sections using the same ranges and enums
  as `[wallpaper]`.

### 12.23 0.10.0 — grouped-card drop-downs, sysmon Task Manager, audio/mic sliders, MPRIS now playing and Lua art/widget schema

Release `0.10.0` is the drop-down overhaul: grouped cards, sliders, images,
buttons and inline bar controls replace the old flat row menus across the
built-in widgets and bundled Lua modules. `make test` passes at **C 932**,
core 100, bytebuf 100 and **Lua 302** (warning-free and ASan/UBSan clean).

- **Shared grouped-card drop-down layer**: `src/bar_dropdown.c` gains popup
  radius 12, padding 10, card gap 8, card padding 10/8, card radius 8, header
  height 22, row height 28 and separator height 9 (`src/bar.h`), plus
  `dd_draw_popup_bg`, `dd_draw_card`, `dd_draw_card_title`, `dd_draw_hover_rect`,
  `dd_draw_sep`, `dd_draw_scrollbar`, `dd_draw_slider` and `dd_draw_button`.
  Popups clip and wheel-scroll overflowing content, share modal chrome and
  reuse per-row hover state. The clock calendar (~308 px high, 268 px without
  the footer), keyboard picker, tray menu, notification centre, sysmon and
  taskbar quick menu all use these cards.
- **Theme palette**: `src/theme.c` adds `@dd_bg`, `@card_bg`, `@card_border`,
  `@dd_header`, `@dd_text`, `@dd_text_dim`, `@dd_hover`, `@dd_track`, `@danger`,
  `@danger_bg` and `@warn` slots. With a theme active they are derived from
  `@bg`/`@fg`/`@muted`/`@base` (dark/light luminance decides the mix);
  `danger`/`warn` also pick up GTK/Qt `error_color`/`destructive_color` and
  `warning_color` when present. Drop-down opacity still follows the
  widget → bar → general → `bg_opacity` cascade.
- **Sysmon Overview + Task Manager**: sysmon supports up to 256 CPUs
  (`MAX_CPU`), automatic 1–4 core columns by count (≤8, ≤32, ≤64, else 4) or
  fixed `dd_columns`, CPU average load/frequency/temperature, Memory, per-GPU
  cards (core or clock, temperature, VRAM) and a Sensors card. The drop-down
  has `Overview` and `Task Manager` tabs. Task Manager samples `/proc` lazily
  only while visible, updates once a second, has a UTF-8 case-insensitive
  search box (`Ctrl+U`/Backspace/Esc), sortable Name/RAM/CPU columns, comm
  grouping (`Group: ON/OFF`), 28 px rows, 3-row wheel scrolling and per-row
  kill: left click arms `Confirm?` for 3 s then sends `SIGTERM`, right click
  sends `SIGKILL` immediately, and a pending confirmation targets the same
  grouped comm or PID. Process tables are freed when switching back to
  Overview, closing or disabling the widget.
- **Lua audio/microphone mixers**: `modules/_pactl.lua` (with `modules/_util.lua`
  locale-safe command helpers) is rewritten to drive sliders. `audio`/`audio_mic`
  drop-downs are 340 px grouped cards: **Master** (0–150 % slider, 100 % mark,
  `@warn` above, mute button), **Output/Input Devices** and
  **Applications/Recording** with one slider per stream, mute buttons and a
  `⇄` device-routing toggle. `on_change` applies volume live (50 ms throttle)
  and `on_commit`/`on_mute` update immediately; `pactl subscribe` remains the
  asynchronous update source. Mouse-wheel scrolling keeps the configured
  `step`; mute labels/icons and fallbacks are unchanged.
- **MPRIS now playing**: `modules/mpris.lua` rewrites the bar label to show
  `Title — Artist` with inline `‹`/`›` previous/next controls while Playing or
  Paused, and a 320 px card drop-down with **Now Playing** artwork/title/artist,
  **Playback** seek slider (`CanSeek`-gated) plus Prev/Play-Pause/Next/Stop
  buttons, and a **Players** picker. `M.dropdown_tick` refreshes position once
  a second while playing and pauses while dragging the seek slider. Artwork
  comes from `modules/mpris.lua`'s `artwork` URL or local files via the new
  `src/art_cache.{c,h}`: 32-entry/16 MiB decoded LRU, 32-entry/60 s negative
  cache, 64-file on-disk LRU (4 MiB/file), up to 4 async `curl` jobs with
  `--proto =http,https`, polled from the main loop and shut down with the app.
- **Declarative Lua drop-down schema**: `src/lua_widget.c` accepts
  `type = "card"`/`"group"` containers (optional title), `type = "header"`,
  `sep = true`/`type = "sep"`, rows (`label`, `icon`, `value_text`, `active`,
  `muted`, `danger`, `disabled`, `callback`), `type = "slider"` (`min`, `max`,
  clamped `value`, `mark`, `warn_above`, `value_text`, `disabled`, `icon`,
  `on_mute`, `muted`, `action_label`/`action_callback`/`action_active`,
  `on_change`, `on_commit`; 0–100/0–150 auto `NN%`), `type = "image"` (`path` or
  `url`, `fallback_icon`/`icon`, `title`/`label`, `subtitle`, `size` clamped
  32..96 default 56, `disabled`, `callback`) and `type = "action_row"`
  (`buttons`, up to 8, each with label/icon/active/danger/disabled/callback).
  Legacy flat `items` and `lines` remain supported; top-level cards and bare
  rows should not be mixed. Validation caps: 128-byte labels/titles and
  subtitles (64-byte `value_text`, 48-byte `action_label`, 32-byte inline
  control labels), 8 action-row buttons, 8 inline bar controls, 1024-byte image
  URIs; widths are required for drop-downs and height can be overridden.
- **Inline bar controls and refresh hook**: `M.text()` may return `controls`
  (up to 8 entries with `label` and/or `icon`, `side = "left"|"right"`,
  `callback(opts)`), rendered at `icon_size` on horizontal bars only and
  rebuilt on every call; a left click inside a control's padded hit area runs
  the callback and consumes the click instead of opening the drop-down.
  `M.dropdown_tick(opts)` returns 50..60000 ms (or ≤0/off, default 1000 ms);
  while the drop-down is open mbar refreshes `M.text()`/`M.dropdown()` and
  redraws, pausing during slider drags. Callback failure handling: row/image/
  button/mute/action/commit failures enter the existing widget error/backoff
  path, while `M.icon`, `M.dropdown`, `M.dropdown_tick` and slider `on_change`
  errors are logged without disabling the widget.
- **Tests, build and packaging**: C tests add palette-token resolution checks
  (932), Lua tests expand to 302 for nested card/slider/image/action_row
  validation and audio/MPRIS rewrites. `xkbcommon` becomes an explicit
  pkg-config/build dependency in the Makefile, PKGBUILD, Debian/nFPM/RPM
  metadata, guides and CI/release workflows (`libxkbcommon-dev` on Debian/
  Ubuntu, `libxkbcommon` on Arch). No new configuration keys were added for
  these widgets beyond the documented existing options.

Version/release status: `Makefile`, `src/version.h` (`MBAR_VERSION`) and
`config/config.toml` are set to `0.10.0`.
