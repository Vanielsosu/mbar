# Bundled Lua Widgets

mbar ships 12 general-purpose Lua widgets in `modules/` (installed to
`/usr/share/mbar/modules/`), plus 5 multi-compositor custom-IPC widgets
documented in [Custom IPC (Lua)](Custom-IPC-Lua.md). Enable any of them by
adding `"lua:<name>"` to a bar's `left`, `center`, or `right` list, and
configure it under `[widget.lua.<name>]`.

Every option, default, and shared Lua host key (`padding`, `fg`, `bg`,
`icon_size`, `spacing`, `hover_bg`, opacity) is listed in
[Widget-Options](Widget-Options.md#bundled-lua-widgets). Authoring details live
in [Lua Widgets](Lua-Widgets.md).

**Contents:**
[audio](#audio) · [audio_mic](#audio_mic) · [clock_extra](#clock_extra) ·
[cpu_temp](#cpu_temp) · [hello](#hello) · [launcher](#launcher) ·
[layout](#layout) · [mpris](#mpris) · [network](#network) ·
[pomodoro](#pomodoro) · [power](#power) · [quickmenu](#quickmenu)

---

## `audio`

Default output sink volume, mute, device picker, and per-application mixer
built on `pactl` (PulseAudio or `pipewire-pulse`) via `modules/_pactl.lua`.

- **Display:** `vol NN%` (or `vol NN% muted`; `label`, default `no pactl`, when
  unavailable). With `show_icon = true`: `volume` / `mute` (or overrides
  `icon` / `icon_mute`).
- **Interactions:** scroll adjusts `@DEFAULT_SINK@` by `±step%` (default `5`),
  middle click toggles mute, left/right click opens the drop-down.
- **Dropdown (width 340):** three cards — **Master** (0–150 % slider with 100 %
  mark, `@warn` above 100 %, and mute toggle), **Output Devices** (click to
  set default sink), and **Applications** (per-stream 0–150 % slider, mute, and
  `⇄` routing switcher when multiple sinks exist).
- **Updates:** `panel.watch("pactl subscribe")` + coalesced `panel.exec_async`
  (deduplicated with `audio_mic` and across monitors); 30 s fallback tick.
- **Options:** [Widget-Options#audio](Widget-Options.md#audio).

## `audio_mic`

Default microphone (input source) volume, mute, source picker, and recording
mixer built on `pactl` via `modules/_pactl.lua` (filters out `*.monitor`
loopback sources).

- **Display:** `mic NN%` (or `mic NN% muted`; `label`, default `no pactl`).
  With `show_icon = true`: `mic` / `mic_mute`.
- **Interactions:** scroll adjusts `@DEFAULT_SOURCE@` by `±step%` (default
  `5`), middle click toggles mute, left/right click opens the drop-down.
- **Dropdown (width 340):** three cards — **Master**, **Input Devices**, and
  **Recording** (per-stream slider, mute, and `⇄` source routing).
- **Updates:** shares `pactl subscribe` watch with `audio`; 30 s fallback tick.
- **Options:** [Widget-Options#audio_mic](Widget-Options.md#audio_mic).

## `clock_extra`

Pure-Lua date/time widget with seconds (`os.date()`), zero external tools.

- **Display:** 24 h (`%a %d %b %H:%M:%S`) or 12 h (`%a %d %b %I:%M:%S %p`), or
  verbatim `format` option. 1000 ms tick.
- **Interactions:** left click toggles 12 h / 24 h; right click opens the
  informational drop-down (width 240: `%Y-%m-%d` and `week %V`).
- **Options:** [Widget-Options#clock_extra](Widget-Options.md#clock_extra).

## `cpu_temp`

CPU package temperature read directly from Linux `hwmon` sysfs (`io.open()`,
zero subprocess forks).

- **Display:** `<label> <n>` in °C (default `T 47`; `<label> n/a` if
  unreadable). Discovers valid `/sys/class/hwmon/hwmon*/temp*_input` paths once
  in `M.init()` (re-probing lazily if a path vanishes), or reads `opts.path`.
  2000 ms tick.
- **Dropdown (width 340):** up to 8 `<path>: <temp> C` lines (respects
  `opts.path`).
- **Options:** [Widget-Options#cpu_temp](Widget-Options.md#cpu_temp).

## `hello`

Minimal starter module that cycles greetings (`hello`, `привет`, `hola`,
`salut`, `ciao`) on left click and opens a 200 px informational drop-down on
right click. No options or external dependencies.

## `launcher`

Application launcher with configurable favorites.

- **Display:** `label` (default `apps`, truncated to `max_chars = 16`), icon
  `launcher` when `show_icon = true`.
- **Interactions:** left click runs the launcher detached (`setsid`); right
  click opens the 260 px drop-down (**All applications** + `favorites`).
- **Command precedence:** `cmd` → `launcher` (+ `launcher_args`) →
  `rofi -show drun`. Favorites with a space or `/` run as raw commands; bare
  names run via `gtk-launch <name>`.
- **Requirements:** `setsid`, chosen launcher (`rofi` by default), optional
  `gtk-launch`.
- **Options:** [Widget-Options#launcher](Widget-Options.md#launcher).

## `layout`

Per-tag MangoWM layout switcher using native C IPC (`panel.active_layout()` /
`panel.monitors()`) and `mbar.subscribe("monitors", ...)` — zero subprocesses
and `tick_ms() == 0`.

- **Display:** active tag layout name (`tile`, `scroller`, `monocle`, `grid`,
  `deck`, `dwindle`, `fair`). With `show_icon = true` (or `icon_only = true`),
  draws `layout-<name>` (or pinned `icon`).
- **Interactions:** left click / scroll cycles `layouts` via
  `panel.dispatch("setlayout,<name>")`; right click opens the 180 px layout
  picker (`Layout — tag N`).
- **Options:** [Widget-Options#layout](Widget-Options.md#layout).

## `mpris`

MPRIS media player widget (`playerctl` preferred, single-fork `gdbus`
`Properties.GetAll` fallback).

- **Display:** `<title> — <artist>` (truncated to `max_chars = 28` with `…`),
  or `label` (default `Nothing playing`, or `""` when `hide_empty = true`).
  Inline `‹` / `›` bar controls are opt-in via `show_controls = true`. With
  `show_icon = true`: `play` / `pause` (overridable via `icon_play`,
  `icon_pause`, `icon`). Active player selection prefers `opts.player` or the
  drop-down selection when Playing, else first Playing, else first Paused.
- **Interactions:**
  - Default (`menu_on = "right"`): **left click** toggles play/pause,
    **right click** opens the drop-down, **middle click** skips to next track.
  - With `menu_on = "left"`: left click opens the drop-down, right click
    toggles play/pause, middle click skips to next track.
  - **Scroll up / down:** next / previous track (async).
- **Dropdown (width 320):**
  1. **Now Playing** card — 60 px artwork (local `file://`, remote `http(s)://`
     cached on disk, or inline `data:image/...;base64,...` up to 512 KiB;
     install `webp-pixbuf-loader` for WebP thumbnails), title/artist, seek
     slider (`CanSeek`, 1 s live refresh while playing), and
     Prev / Play-Pause / Next / Stop action buttons.
  2. **Players** card — shown automatically when more than one player is active
     (hidden when `<= 1` player).
- **Updates:** `panel.watch("LC_ALL=C playerctl -F metadata --format '{{status}}|{{title}}|{{mpris:artUrl}}'")`
  + coalesced `panel.exec_async`; 15 s fallback tick.
- **Requirements:** `playerctl` or `gdbus`; optional `curl` (remote art) and
  `webp-pixbuf-loader` (WebP thumbnails).
- **Options:** [Widget-Options#mpris](Widget-Options.md#mpris).

## `network`

NetworkManager status and connection picker built on `nmcli`.

- **Display:** active Wi-Fi `<SSID> <signal>%` or ethernet connection name,
  `offline`, or `label` (`no nmcli`), truncated to `max_chars = 24`. Icons
  (`show_icon = true`): `wifi`, `ethernet`, `offline` (or `icon_*` overrides).
- **Dropdown (width 340):** populated asynchronously (`panel.exec_async`, zero
  blocking `panel.exec` calls; shows `Scanning...` until the first snapshot
  finishes): active connections (click to disconnect), saved profiles (up to
  `max_profiles = 6`), nearby Wi-Fi networks (up to `max_wifi = 8`), Wi-Fi
  radio toggle, and `Open network settings` (`nm-connection-editor`).
- **Updates:** `panel.watch("nmcli monitor")` + coalesced async refresh; 30 s
  fallback tick.
- **Requirements:** `nmcli` (NetworkManager), optional `nm-connection-editor`.
- **Options:** [Widget-Options#network](Widget-Options.md#network).

## `pomodoro`

Pure-Lua 25/5 pomodoro timer driven by monotonic `panel.now()` timestamps
(never drifts with redraw rate).

- **Display:** `pomodoro MM:SS` or `pomodoro paused MM:SS` (1000 ms tick).
- **Interactions:** left click starts/pauses; right click opens the 200 px
  informational drop-down (`25:00 work`, `5:00 break`). No options or external
  tools.

## `power`

Power/session menu with optional zero-fork battery readout.

- **Display:** `label` (default `power`), or `<n>%` / `<label> <n>%` when
  `show_battery = true` and a battery sysfs file is readable (probes
  `/sys/class/power_supply/BAT0..BAT3/capacity` once and caches the path, or
  reads `opts.battery_path` directly with 0 subprocess forks). Icon `power`
  when `show_icon = true`. 5000 ms tick.
- **Dropdown (width 240):** Lock, Log out, separator, Suspend, Reboot, Shutdown
  (each runs detached via `setsid sh -c '<cmd>'`).
- **Requirements:** `loginctl` / `systemctl` (or override `cmd_*` options).
- **Options:** [Widget-Options#power](Widget-Options.md#power).

## `quickmenu`

Drop-down-only example widget showing `label` (default `menu`) and opening a
300 px informational keybinding cheatsheet on click. No external tools.
- **Options:** [Widget-Options#quickmenu](Widget-Options.md#quickmenu).
