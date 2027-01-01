# Changelog

Release history for mbar (0.8.0 and later). Earlier design notes and historical
milestones (0.1.0–0.7.0) remain in [docs/SPEC.md](docs/SPEC.md).

## 0.10.3 — starter presets, reload notifications and generic compositor mode

Release `0.10.3` adds ready-to-use starter configs, makes reload failures
visible as local toasts, and lets mbar run cleanly on non-Mango wlroots
compositors through generic wlr-layer-shell mode. `make test` passes at
**C 1003**, core 108, bytebuf 100 and **Lua 438** (warning-free and
ASan/UBSan clean).

- **Starter config presets**: `minimal`, `telemetry` and `dual-monitor` presets
  live in `config/presets/`, install to `/usr/share/mbar/presets/`, and are
  covered by config load/validate unit tests and packaging metadata.
- **Reload error toasts**: failed config reloads push a `Config reload failed`
  local notification with the config path and error; failed Lua module reloads
  push a `Lua widget reload failed` notification, deduplicated per reload pass.
  Both preserve the previous valid configuration and go through
  `notify_push_local()` without a D-Bus round-trip.
- **Generic wlr-layer-shell mode**: when the MangoWM IPC socket is missing,
  mbar logs an info line, skips backend polling and compositor watches instead
  of warning, and continues on Sway, Hyprland, Niri and River with the bundled
  `lua:ipc_*` widgets.
- **Docs, tests and packaging**: README widget overview, compatibility matrix,
  presets and reload notes expanded; guides and architecture updated; version,
  packaging metadata and example config bumped to 0.10.3.

---

## 0.10.2 — wallpaper drag-and-drop, calmer drop-downs and reliability fixes

Release `0.10.2` adds file drag-and-drop to the wallpaper engine and makes
regular drop-down menus stay open after the pointer leaves. `make test` passes
at **C 994**, core 108, bytebuf 100 and **Lua 438** (warning-free and
ASan/UBSan clean).

- **Wallpaper drag-and-drop**: drop image files from a file manager onto a
  wallpaper surface to import and display them. PNG, JPEG and WebP files are
  validated by magic bytes and copied directly; other convertible formats are
  converted to PNG with `ffmpeg`. Imports run in a background worker with
  collision-safe unique names and atomic copies, and unreadable files are
  ignored with a warning. While dragging, the surface shows a blurred backdrop,
  scrim and a centered icon badge with fade/zoom animation; configure the badge
  with `[wallpaper] drag-n-drop-icon` or per-monitor `drag-n-drop-icon` (alias
  `drag_n_drop_icon`; default built-in picture badge).
- **Drop-downs stay open**: click- and keyboard-opened drop-downs no longer
  auto-close when the pointer leaves; dismiss them with `Esc`, clicking outside
  or selecting an action. Hover previews (taglist workspace minimaps and
  taskbar `preview = "hover"`) still auto-close after `preview-autohide-delay`
  (`0` disables auto-close), and the taskbar opts in explicitly.
- **Async drop reliability**: drop workers avoid GdkPixbuf/Cairo in the forked
  child, which could deadlock in the multithreaded bar; they validate file magic
  bytes only, with parent-side decoding and the `ffmpeg` fallback.
- **Docs, tests and packaging**: Wallpaper, Widgets, Widget Options and
  Architecture guides updated; `drag-n-drop-icon` global/per-monitor config
  checks added; version, packaging metadata and example config bumped to
  0.10.2.

---

## 0.10.1 — hover tooltips, runtime control CLI, micro-animations and Lua hot-reload

Release `0.10.1` layers interaction and runtime-control polish on top of the
0.10.0 drop-down overhaul: bar hover tooltips, universal keyboard navigation,
opt-in micro-animations and markup, the `mbar --ctl` control socket, and
targeted Lua hot-reload. `make test` passes at **C 993**, core 108, bytebuf
100 and **Lua 438** (warning-free and ASan/UBSan clean).

- **Drop-down flicker/blinking fixes**: Wayland SHM pools now retire old resize
  buffers safely once released by the compositor instead of reusing active
  buffers mid-commit; drop-down geometry updates commit atomically; redraws
  coalesce on compositor frame pacing; and Lua drop-down heights apply a short
  shrink-hold debounce to eliminate transient blink on async refreshes.
- **Opt-in Pango markup, inline progress bars and sparklines**:
  - Lua widgets support opt-in Pango markup via `[widget.lua.<name>] markup = true`
    or per-return `{ markup = true }` in `M.text()`, `M.tooltip()`, and
    `M.dropdown()` rows/sparklines (validated with `pango_parse_markup()`, safe
    plain-text fallback on invalid XML).
  - `M.text()` supports inline horizontal progress bars (`progress`,
    `progress_width`, `progress_color`) and inline sparklines (`sparkline`,
    `sparkline_width`, `sparkline_color`, `sparkline_min`, `sparkline_max`).
  - `M.dropdown()` adds `type = "sparkline"` items (`values`, `label`,
    `value_text`, `color`, `height`, `min`, `max`).
  - `[widget.sysmon]` adds `style = "text" | "bars" | "sparkline"` (default
    `"text"`) on the bar and rolling CPU/Memory sparklines in the Overview tab.
- **Opt-in micro-animations**: `[general]` adds `animations` (bool, default
  `false`) and `animation_ms` (`50..1000`, default `150`) for bar hover pill
  fades, drop-down/tooltip fade-in, toast fade-in/fade-out and autohide slide
  transitions, with zero idle timers once settled.
- **Universal drop-down keyboard navigation**: consistent keyboard control
  across built-in and Lua drop-downs (`Up`/`Down`/`j`/`k`/`Tab`/`Shift+Tab`,
  `Enter`/`Space`, `Left`/`Right` for sliders/buttons/tabs/calendar months, `m`
  mute, `/` search in sysmon Task Manager, `Esc` close); hover previews never
  steal keyboard focus.
- **Bar hover tooltips**: new `src/bar_tooltip.c` overlay surface controlled by
  `[general] tooltip_delay_ms` (`0..5000`, default `400`; `0` disables).
  Built-in tooltips cover `tray`, `taskbar`, `sysmon`, `clock`, `weather`,
  `keyboard`, `caffeine` and `notifications` (delegated through `pill-NAME`
  containers), and Lua widgets expose `M.tooltip(opts)`.
- **Runtime control CLI (`mbar --ctl`)**: new `src/ctl.{h,c}` Unix domain
  socket server and CLI (`--ctl <cmd> [args...]`, `--ctl-socket <path>` /
  `$MBAR_CTL_SOCKET`) supporting `status`, `reload`, `reload-lua [name]`,
  `bar show|hide|toggle [output]`, `dnd on|off|toggle`,
  `publish <topic> [payload]` and `quit` (`ok ...` exit 0 / `err ...` exit 1).
- **Targeted `inotify` Lua hot-reload**: new `src/lua_reload.{h,c}` controlled
  by `[lua] hot_reload` (bool, default `true`) watches the Lua module directory
  with a 150 ms debounce and reloads only affected `lua:<name>` widgets in
  place, or all Lua widgets when a shared `_*.lua` helper changes.
- **Toplevel preview padding trim**: captured toplevel frames whose buffer
  exceeds the window's expected pixel size now have pure-black or fully
  transparent edge strips trimmed (strictly capped to the buffer-over-window
  excess, rotation-aware) before downscaling. This removes opaque black bars
  and CSD shadow margins from compositor scene trees such as Firefox's
  CSD/subsurface captures while leaving normal dark windows intact.
- **Build, packaging and docs cleanup**: Wayland protocol `.c`/`.h` sources are
  generated at build time by `wayland-scanner` into gitignored
  `src/generated/` from `protocols/*.xml`; sysmon was split into
  `sysmon_store.c`/`sysmon_ui.c`; bundled Lua modules share `_ipc.lua` and
  `_util.lua` helpers (coalesced async refreshes, cached sysfs probes, single
  MPRIS/network refresh paths); twelve per-module Lua guide pages were
  consolidated into [Bundled Lua Widgets](docs/guide/Bundled-Lua-Widgets.md);
  and [CONTRIBUTING.md](CONTRIBUTING.md) documents the PR checklist.

---

## 0.10.0 — grouped-card drop-downs, sysmon Task Manager, audio/mic sliders, MPRIS now playing and Lua art/widget schema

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

---

## 0.9.0 — drag-to-reorder, collapsible tray, pills, floating rounded bars, native previews, unified clock and notification sounds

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

---

## Performance waves (shipped in 0.9.0)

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

---

## 0.8.4 — transparency controls, upright vertical bars, custom IPC Lua and review fixes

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

---

## 0.8.3 — panel menu, keyboard layout picker, cursor shapes and minimal example config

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

---

## 0.8.2 — vertical bars, workspace/window previews, service and lifecycle fixes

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

---

## 0.8.1 — CI portability fixes (Pango 1.52, fortify warnings, SVG loader)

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

---

## 0.8.0 — Reactor/StateBus architecture, transactional config, Lua host upgrade, static archives and CompositorBackend seam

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
