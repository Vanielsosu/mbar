# mbar architecture

This page describes how mbar 0.10.3 is put together: the runtime layers, the
event/reload model, the widget and Lua hosts, the compositor backend seam, the
internal build archives and the test strategy. It is meant for contributors
who need to change the internals or reuse pieces of mbar.

The guiding rule is that the panel is a thin coordinator: pure, headless-testable
components (layout, autohide, state fan-out, allocator, byte buffer, reactor) do
the logic, and the Wayland/D-Bus/UI layers only wire them together.

## Layers

```
src/main.c                 thin CLI entry point (flags in guide/Installation.md)
└── src/core/app.{h,c}     struct App: owns the Reactor, backend, StateBus,
    │                      bars, D-Bus services, wallpaper and timers
    ├── src/core/reactor.{h,c}     single-poll event loop, timer heap, signalfd
    ├── src/core/statebus.{h,c}    topic fan-out for state changes
    ├── src/config.{h,c}           transactional arena-backed config + diff
    ├── src/ctl.{h,c}              Unix socket control server + `--ctl` CLI client
    ├── src/platform/backend.h     CompositorBackend vtable + NULL-safe wrappers
    │   └── src/platform/mango_ipc.{h,c}  first backend ("mango")
    ├── src/bar.{h,c} + bar_layout / bar_autohide / bar_dropdown / bar_tooltip
    │   ├── src/widget.{h,c}       widget factory and lifecycle
    │   └── src/widgets/*.c        built-in widgets
    ├── src/lua_widget.{h,c}       Lua host, module envs, StateBus API
    │   ├── src/lua_dropdown.c     declarative card drop-down layout, draw & input
    │   ├── src/lua_children.c     panel.exec / watch / exec_async plumbing (posix_spawn)
    │   ├── src/lua_reload.{h,c}   inotify debounced Lua hot-reload watcher
    │   └── src/art_cache.{h,c}    async artwork fetch + data:image decode + LRU cache
    ├── src/wayland.{h,c}          wl_display, layer-shell, shm, pointer + libxkbcommon input
    └── src/notify / toast / tray / wallpaper  (self-contained services)
```

The internal static archives group these files into reusable units; see
[Build and static archives](#build-and-static-archives).

## Startup and application shell

`main.c` only parses the command line (see [Installation](guide/Installation.md#configuration)
for the full CLI flag reference), opens the log, loads and validates the
configuration into a `ConfigArena` and either exits (`-p`) or calls
`app_run(&arena, config_path)`. The application object owns:

- the `Reactor` and the compositor `CompositorBackend`;
- the `StateBus`;
- a dynamic array of `Bar *` (one per `[bar-N]` per output);
- `Notify`, `Toast`, `Tray`, `Wallpaper` and the D-Bus glue for notify/tray;
- cached monitor/client/keyboard state and periodic refresh/memory timers;
- the signalfd carrying `SIGINT`/`SIGTERM`/`SIGUSR1`/`SIGHUP`.

`app_run` tears everything down symmetrically before returning; in
`app_cleanup()`, `capture_set_wayland(NULL)` and `capture_set_reactor(NULL)` run
**before** `wayland_destroy(a->wl)` so active Wayland capture sessions release
their protocol objects before the display closes. The caller keeps the log open
so startup errors and the final `[MEM] shutdown` line are recorded.

## Reactor event loop

`src/core/reactor.{h,c}` replaces the old hand-rolled poll loop in `main.c`.
It keeps a single `poll()` call for everything:

- file descriptors added with `reactor_add_fd()` (add or replace) and removed
  with `reactor_del_fd()`; D-Bus and Wayland fds are ordinary watches;
- a single `timerfd` driven by a min-heap of timers
  (`reactor_add_timer(delay_ms, repeat, fn, ud)`), so the loop sleeps until the
  earliest deadline instead of waking every 250 ms; repeating timers catch up
  rather than drift;
- `reactor_set_prepare()` before each poll, `reactor_set_after()` after it and
  `reactor_set_cancel()` when poll is interrupted, used by the Wayland layer to
  register `wayland_prepare_read()` and clean up with `wayland_cancel_read()`
  when the process is interrupted between prepare and read;
- `reactor_set_extra_fds()` for dynamically growing fd sets such as Lua watch
  pipes and `exec_async` jobs;
- `reactor_now_ms()` (monotonic) and `reactor_stop()`.

`src/core/dbus_glue.{h,c}` bridges libdbus: it installs libdbus watch and timeout
functions as Reactor fds/timers for the notification and tray connections, and
detaches them before a connection is destroyed. The glue never owns the
connection. Outgoing messages and async pending calls drain through these
watches; tray metadata and icon probes use async calls with pending-call
tracking.

Signals arrive through a `signalfd` registered in the same Reactor; signal
handlers are not used. Lua child processes reset the signal mask before `exec`
(`src/lua_children.c`) so blocked signals are not inherited by helper commands.

## Performance mechanisms

- **Async capture & thumbnail cache** — `src/capture.c` captures window
  previews asynchronously on the Reactor via a three-step fallback chain:
  native `ext-image-copy-capture-v1` foreign-toplevel capture (matched through
  `ext-foreign-toplevel-list-v1` using optional `IpcClient.foreign_id` or
  unambiguous `app_id`+`title`), native output capture cropped to visible window
  bounds, and `grim` streaming raw PPM over a non-blocking pipe (no temp files;
  `CAPTURE_DEFAULT_TIMEOUT_MS` 500, `CAPTURE_MAX_BYTES` 32 MiB,
  `CAPTURE_SYNC_MAX_BYTES` 64 MiB, `CAPTURE_MAX_DIM` 16384; bounded sync
  fallback remains). `src/capture_cache.{h,c}` is a pure C+Cairo module
  providing `capture_shm_to_cairo()` (`XRGB8888`/`ARGB8888`/`XBGR8888`/`ABGR8888`,
  inverse `wl_output_transform`, crop, aspect-preserving box-filter downsample)
  and a stale-while-revalidate LRU thumbnail cache (`16` entries, `8 MiB`,
  `TB_PREVIEW_MAX_AGE_MS` 2000).
- **Cursor shapes** — `src/wayland.{h,c}` defines `WlCursorShape`
  (`WL_CURSOR_DEFAULT`, `POINTER`, `GRAB`, `GRABBING`) and
  `wayland_surface_set_cursor()`, backed by `wp_cursor_shape_device_v1` with a
  `libwayland-cursor` theme fallback.
- **Notification sounds & DND** — `src/notify.c` updates live config via
  `notify_update_cfg()` (preserving history and process-wide `g_dnd`), parses
  freedesktop sound hints, checks `sound_cooldown_ms`, and plays resolved WAV
  presets (`sounds/*.wav`) or custom paths via detached `fork()` + `setsid()` +
  direct `execvp()` (`pw-play` → `paplay` → `aplay`, or whitespace-split
  `sound_cmd`).
- **Icon cache** — `src/icon.c` keeps positive/negative LRU caches (256 entries
  each) plus desktop/Steam icon caches and the theme-directory chain; caches are
  invalidated when `icon_set_path()` reloads configuration.
- **Wallpaper SHM and drag-and-drop** — `src/wallpaper.c` uses single-buffered
  Wayland SHM and drops the decoded Cairo copy for static images (single image,
  cycling off or instant cut), while transitions and an active drag-and-drop
  overlay keep double-buffered SHM and the current image resident. Drags are
  received through `wl_data_device_manager` (`text/uri-list`) in
  `src/wayland.c`; an async forked worker validates file magic bytes only
  (never GdkPixbuf/Cairo in the child), and the parent copies PNG/JPEG/WebP or
  converts other formats with `ffmpeg`. The overlay caches a quarter-resolution
  blurred snapshot and an optional `drag-n-drop-icon` (global or per monitor);
  up to 512 wallpaper files and 8 monitor slots are tracked.
- **Renders and shared state** — `src/render.c` caches resolved Rgba colours by
  theme generation; sysmon and weather keep shared sample/response stores so
  multiple widgets do not duplicate work; compositor IPC JSON parsing is
  single-pass and taskbar matching is O(N).

## Configuration: arena, transaction, diff

`src/config.{h,c}` parses the TOML subset into a `Config` whose dynamic strings
and lists live in an `Arena` (`src/core/arena.{h,c}`, 16-byte aligned bump
allocator in 16 KiB blocks). A configuration is therefore a `ConfigArena
{ Arena arena; Config cfg; }` value with explicit ownership.

- `config_load(ConfigArena *ca, path, err, errlen)` parses and validates into the
  arena. On any failure it resets the arena and returns false, so a failed load
  leaks nothing and leaves no half-built config.
- `config_validate()` checks values and cross-references; `-p` uses it and exits
  non-zero on errors.
- `config_diff(old, new)` returns a bitmask: `CONFIG_DIFF_BARS`,
  `CONFIG_DIFF_GENERAL`, `CONFIG_DIFF_THEME`, `CONFIG_DIFF_LUA`,
  `CONFIG_DIFF_TOAST`, `CONFIG_DIFF_WALLPAPER`, `CONFIG_DIFF_NOTIFICATIONS`,
  `CONFIG_DIFF_QUICK_MENU`.
- Bar sides, widget types/options, wallpaper monitors and value arrays are
  dynamic (`char **` plus counts/capacities); there is no `MAX_BARS`, fixed
  widget-type table, fixed monitor list or `vals[][64]`. `Widget.name` is
  `WIDGET_NAME_MAX` (80) bytes so `"lua:"` plus a 64-byte module name fits.

The old global `ConfigStore`/`g_cfg` aliases are gone. Services do not keep
`const Config *` pointers into an arena: `Toast` keeps its own copy and reloads
via `toast_reload()`, `Notify` exposes `notify_connection()`, `Tray` exposes
`tray_connection()`, and `Wallpaper` no longer holds a config pointer. That is
what lets the config arena be swapped at runtime without invalidating service
state.

### SIGHUP reload

`app_reload()` in `src/core/app.c` is transactional and diff-based:

1. Load a candidate `ConfigArena`. On failure log
   `mbar: reload: %s (keeping current config)` and destroy the candidate; the
   running configuration is untouched. Reload failures are also pushed via
   `notify_push_local()` as a `Config reload failed` local toast (and kept in
   notification history) when notifications are available.
2. Compute `config_diff(old, new)`.
3. Tear down bars and the Lua state **before** freeing the old arena (both hold
   pointers into it), swap the arenas, then recreate bars/Wayland state from the
   new config and republish monitor/client/keyboard/tray/notify state. A failed
   Lua module reload triggers a deduplicated `Lua widget reload failed` local
   notification from `lw_reload_one()`.
4. Apply service changes: `[notifications]` enable/disable is synced at runtime
   (`app_notifications_sync()`); when notifications stay enabled and
   `CONFIG_DIFF_NOTIFICATIONS` is set, `notify_update_cfg()` updates sound and
   limits in place so history and Do Not Disturb (`g_dnd`) survive reloads; a
   disabled server is destroyed with its D-Bus glue. Toast is synced via
   `app_toast_sync()`: when toast stays enabled (and notifications remain
   active), it calls `toast_reload()` in place; it only calls `toast_destroy()`
   / `toast_init()` when toggled off or on, or destroys the toast service if
   notifications are disabled. `[wallpaper]` is recreated only when
   `CONFIG_DIFF_WALLPAPER` is set.
5. The compositor connection, tray host/observer, backend watches and keyboard
   state survive. Log `[reload] configuration and Lua modules reloaded (SIGHUP)`.

`SIGUSR1` triggers the memory report, `SIGINT`/`SIGTERM` exit cleanly.

## StateBus and selective redraw

`src/core/statebus.{h,c}` is a small topic registry:

- topics are bits: `STATEBUS_TOPIC_MONITORS`, `CLIENTS`, `KEYBOARD`, `TRAY`,
  `NOTIFY`, `THEME`, `CONFIG` and the `ALL` mask;
- `statebus_subscribe(bus, topics, cb, ud)` registers a subscriber,
  `statebus_unsubscribe()` removes it, and `statebus_publish(bus, topics)`
  delivers only to subscribers whose bits overlap (a snapshot is taken, so a
  callback may unsubscribe itself);
- `statebus_topic_bit(name)` maps the built-in topic names (`monitors`,
  `clients`, `keyboard`, `tray`, `notify`, `theme`, `config`) to bits; unknown
  names are custom topics handled by the Lua host.

`WidgetOps` carries a `uint32_t topics` mask: taglist subscribes
`MONITORS | CLIENTS`, taskbar `CLIENTS`, tray `TRAY`, notifications `NOTIFY`,
keyboard `KEYBOARD`, and other widgets leave it at 0. Bars subscribe to
`MONITORS|CLIENTS|KEYBOARD|TRAY|NOTIFY`. When state changes, the app publishes
the affected topics once; each bar calls `bar_state_changed(topics)`, which
marks only subscribed widgets and the affected rows dirty. `bar_redraw()` is the
single full-redraw entry point (the old `bar_request_redraw()` was removed).

On redraw the bar computes the damaged rectangle and commits just that region
with `wayland_surface_commit_damage(surface, buffer, x, y, w, h)`
(`src/wayland.{h,c}`), instead of always damaging the full bar. A full damage is
the fallback when nothing narrower is known. Live partial-damage checks produced
sub-rectangles such as `(230,0,428,34)` for a taskbar focus change and
`(8,0,216,34)` for a taglist change.

## Bar: coordinator over pure components

`src/bar_internal.h` holds `struct Bar` and internal prototypes. `bar.c` is now
a thin coordinator (surface, widget layout, render, event routing) over four
explicitly split components:

- **`src/bar_layout.{h,c}`** — pure layout engine. `BarLayoutSpec { width, height,
  padding, spacing }`, explicit `left`/`center`/`right` widget arrays,
  `bar_layout_compute()` (measures widgets, assigns boxes, shrinks the center
  proportionally when space runs out), `bar_effective_exclusive(thick,
  outer_margin, exclusive)` (adds the bar's outer edge margin when `exclusive`
  is enabled), `bar_layout_hit()` and `bar_layout_free()`. No Wayland
  dependency, so hit-testing/overflow/exclusive rules are unit tested headless.
- **`src/bar_autohide.{h,c}`** — pure autohide state machine
  (`enabled`/`hidden`/`hide_at`; `on_enter`/`on_motion`/`on_leave`/`arm`/`poll`/
  `cancel`/`should_hide`/`hide`/`show`). No Wayland calls.
- **`src/bar_dropdown.c`** — popup surface lifecycle, input grab, dynamic
  resizing (`bar_dropdown_resize()` for async previews) and deferred close,
  extracted from `bar.c`; placement accounts for floating bar margins and
  exclusive zones via `bar_dropdown_place_margined()` in `src/bar.h`, and
  rendering helpers draw unified Lua rows. Click- and keyboard-opened popups
  keep `autohide_delay_ms = 0` and stay open until dismissed; only hover
  previews opt into deferred close via `bar_dropdown_set_autohide_delay()`.
- **`src/bar_tooltip.c`** — lightweight non-interactive overlay surface
  (`mbar-tooltip`, `keyboard = false`) armed after `[general] tooltip_delay_ms`
  when hovering a widget implementing `WidgetOps.tooltip()`, suppressed during
  open drop-downs or pointer grabs.

`Bar` also owns active pointer grab state (`grab_widget` / `grab_button`) so
drag gestures keep receiving `drag_motion()` and `release()` even outside the
widget or bar bounds while suspending autohide and `bar_leave` teardown, and
caches `last_cursor` when calling `wayland_surface_set_cursor()`. Rounded
panels and 4-sided borders (`round`, `border`) fall back from partial widget
damage to a full bar redraw when a dirty slice could clip corners or borders.

The drop-down popup surface itself is still created through `wayland.c`; the
split only separates its lifetime/close logic from the bar coordinator.

## Widgets

`src/widget.h` defines `Widget`, `WidgetOps` (init, measure, draw, click,
scroll, tick, drop-down size/draw/click/motion/close, hover enter/motion/leave,
pointer grab `press`/`drag_motion`/`release`, `cursor`, container hooks
`hit_child`/`owns_widget`/`child_count`/`child_at`, destroy,
`multi_item_dropdown` and the `topics` mask) and `WIDGET_NAME_MAX`.
`src/widget.c` maps a configured widget name to its implementation: the `pill-`
prefix creates a pill container (`src/widgets/pill.c`), the `lua:*` prefix
creates a Lua widget, and a uniform creation factory dispatches built-in
widgets (`taglist`, `taskbar`, `tray`, unified `clock`, `weather`, `sysmon`,
`notifications`, `caffeine`, `keyboard`). After creation `widget_create()` calls
`ops->init` exactly once for every widget, including pills and `lua:*`; Lua
widgets use `lw_init_op` for that call. There is no separate special path that
skips init.

`src/widgets/pill.c` implements `[pill-NAME]` containers: it instantiates
non-nested child widgets, lays them out in absolute bar-logical coordinates so
drop-down anchoring, hover highlights, ticks, StateBus topics and pointer
press/drag/release work unchanged, forwards `child_count`/`child_at` (used by
`bar_apply_keyboard_layout()`), `hit_child` and `owns_widget`, and draws the
capsule background, hover highlight behind interactive children and optional
4-sided border. `src/widgets/clock.c` is the unified clock/date widget (the
legacy `date` widget is removed), with `%%`-aware `strftime` tick scheduling,
`BTN_LEFT`-only toggling and month reset on close.

Built-in widgets only know `BarState` (parsed monitors/tags/clients) and the
compositor backend through `bar_backend()`; they do not parse raw MangoWM IPC
JSON themselves. Actions go through `backend_dispatch()`.

## Lua host

`src/lua_widget.c` keeps one shared Lua state (5.3 preferred, falling back to
the system `lua` package) for the whole panel, with
`lua_widget_init`/`shutdown`, `lua_widget_set_bus(StateBus *)` and
`lua_widget_set_backend(CompositorBackend *)`. Internal structures and constants
live in `src/lua_widget_internal.h`.

### Per-widget context and environment

The old globals (`g_current`, `g_widgets`, `g_nwidgets`, `L`) are gone. Each
widget has a `LuaWidgetCtx` bound as a closure upvalue (lightuserdata index 1) of
every `panel.*` / `mbar.*` function, so calls always act on the calling widget.
Module lookup searches `<dir>/<name>.lua` or `<dir>/<name>/init.lua` in the
configured `[lua] dir`, then `/usr/share/mbar/modules/`, then `./modules/`.
Modules are loaded with `luaL_loadfile`; the main module chunk gets a per-widget
environment table `{ __index = _G, panel = <ctx-bound panel>, mbar = <ctx-bound
mbar> }`, installed as the chunk's `_ENV`. They are not loaded with `require()`,
and the per-widget `_ENV` is what makes two `lua:*` widgets with the same module
name independent. The global `panel`/`mbar` tables still exist for helper modules
that a module might `require()`; they are bound with no widget context and
`panel.watch`/`exec_async`/`mbar.subscribe` warn when called without one.

`src/lua_children.c` keeps the child plumbing in dynamic arrays: `panel.exec`
(blocking, 64 KiB cap), `panel.watch` (line-buffered, heap-grown `ByteBuf`
capped at `LUA_WATCH_MAX` 64 KiB, lazy 2 s respawn) and `panel.exec_async` (heap-grown `ByteBuf`
output, still capped at `LUA_EXEC_MAX` 64 KiB). Identical `panel.watch` commands
are shared across widgets; there is no fixed per-widget watch/job count and the
main loop sizes its poll fd array from `lua_widget_watch_fd_count()`.
`panel.monitors()` and `panel.active_layout()` expose cached snapshots to Lua.

### Scriptable StateBus

`mbar.subscribe(topic, fn)` registers a callback for a built-in topic
(`monitors`, `clients`, `keyboard`, `tray`, `notify`, `theme`, `config`) or a
custom name; `mbar.publish(topic, payload)` sends an event. The callback is
`fn(topic, payload)`; built-in events arrive with a `nil` payload, while a Lua
publish passes its payload table/string. Subscriptions are a dynamic per-widget
array (`LuaSub`, no `LUA_SUB_MAX`), each holding a Lua function reference.
Publishing is synchronous on the main loop. A Lua publish of a built-in topic
also sets the corresponding StateBus bit (`publishing_lua` guards against
loops), so C widgets and bars react to it; custom topics only reach Lua
subscribers. Built-in StateBus events are forwarded to Lua subscribers through
`lua_host_on_statebus`.

### Unified drop-down model

`dd_lines[32][128]` and `LUA_DROPDOWN_MAX` are gone. Every widget has one
dynamic `LuaDDItem *dd_items` vector (`dd_items_cap` doubles on demand) that
serves both forms of `M.dropdown()`: `lines` become informational rows
(`dd_interactive = false`) and `items` become clickable rows with Lua callback
references and separators. Row label text is still bounded by
`LUA_DROPDOWN_LINE` (128 bytes), and the drop-down title uses the same buffer;
the number of rows is unbounded. The `M.text` style table, error backoff and
`!<name>` placeholder from 0.7.0 remain.

## Platform backend seam

`src/platform/backend.h` defines `struct CompositorBackend`:

```
CompositorBackendOps:
  name, open, close, query, dispatch,
  watch_open, watch_fd, watch_drain, watch_close,
  parse_monitors, parse_clients, parse_keyboardlayout
```

and NULL-safe inline wrappers `backend_name()`, `backend_query()`,
`backend_dispatch()`, `backend_watch_open/fd/drain/close()` and
`backend_parse_monitors/clients/keyboardlayout()`. A backend is created as
`CompositorBackend *mango_backend_create(char *err, size_t errlen)` and destroyed
with `compositor_backend_destroy()`.

`src/platform/mango_ipc.{h,c}` is the MangoWM IPC backend (`ops.name =
"mango"`): it wraps the direct `AF_UNIX` socket transport (`MANGO_INSTANCE_SIGNATURE`
or newest `$XDG_RUNTIME_DIR/mango-*.sock`), streaming watches, `IpcMonitor`,
`IpcClient` and `IpcTag` data model and JSON parsers, and exposes them through
the vtable. `ipc_new()` creates the client even when the initial connect fails
(one-shot queries reconnect on demand), so a compositor started after mbar is
picked up. All call sites use the seam: `App.backend`; `bar_create()` takes a
`CompositorBackend *` and exposes `bar_backend()`; taglist/taskbar call
`backend_dispatch()`; the keyboard widget no longer owns its own IPC client; the
Lua host receives the backend via `lua_widget_set_backend()` for
`panel.dispatch()`/`panel.query()`, and app watchers and parsers use
`backend_watch_*`/`backend_parse_*`.

### Adding a backend

1. Add protocol XML to `protocols/` and generate code (or hand-write bindings)
   for the compositor's protocol; place the transport in `src/platform/` and add
   the source to `WAYLAND_SRC` in `Makefile`.
2. Implement the `CompositorBackendOps` table (`name`, query/dispatch, watch
   open/fd/drain/close, parse hooks) and a `<name>_backend_create()` factory.
   Keep `mmsg`-independent data in `IpcMonitor`/`IpcClient`/`IpcTag` shapes; the
   widgets read the parsed state, not raw protocol JSON.
3. Construct the backend in `App` (currently `mango_backend_create()` in
   `src/core/app.c`) and pass it to bars, the Lua host and watch setup. A future
   config key or runtime probe can choose among factories.
4. Provide NULL-safety for unsupported operations (the wrappers already treat
   missing hooks as no-ops/errors), unit-test the parsers and live-test on the
   target compositor. Unsupported fields must degrade gracefully instead of
   hiding widgets.
5. Update [docs/guide/Backends.md](guide/Backends.md) (the GitHub wiki mirrors
   the guide in a separate wiki repository not tracked in this repo).

For prototyping a protocol without a C backend, the Lua StateBus path is the
recommended route: run a helper through `panel.watch`, transform its output into
a payload, and `mbar.publish()` a custom (or built-in) topic that other Lua
widgets subscribe to with `mbar.subscribe()`.

## Build and static archives

`Makefile` splits the build into internal static archives:

| Archive | Sources |
|---|---|
| `libmbar_core.a` | `src/core/*` (`arena`, `bytebuf`, `vec.h`, `reactor`, `statebus`, `dbus_glue`, `app`), `src/config.c`, `src/ctl.c`, `src/log.c` |
| `libmbar_gfx.a` | `src/render.c`, `src/theme.c`, `src/icon.c`, `src/capture.c`, `src/capture_cache.c`, `src/art_cache.c` |
| `libmbar_wayland.a` | `src/wayland.c`, `src/platform/mango_ipc.c`, `src/xdg-popup-stub.c`, build-time `src/generated/*-protocol.c` generated via `wayland-scanner` from `protocols/*.xml` |
| `libmbar_services.a` | `src/notify.c`, `src/toast.c`, `src/tray.c`, `src/tray_icon.c`, `src/dbusmenu.c`, `src/wallpaper.c` |

UI objects (`main`, `bar*` including `bar_tooltip.c`, `widget`, `lua*`
including `lua_reload.c`, `widgets/*` including `pill.c`)
link against the archives with `-Wl,--start-group ... -Wl,--end-group` so the
archives can refer to each other. `make clean` removes the archives, and
`make dist` copies `src/` (including `src/platform/`), `protocols/` and
`sounds/`.

Header dependencies are generated per object with `-MMD -MP` and pulled in with
`-include $(DEPS)`; there is no full-tree `HDR` rule any more, so editing a
header rebuilds only the objects that actually include it. `.gitignore` ignores
`*.d` and `*.a`.

## Testing strategy

Run `make test` to execute every automated suite (current release check counts
are tracked in [README.md](../README.md) and [SPEC.md](SPEC.md)):

- **C unit tests** — `tests/test_unit.c` links the config, core (`arena`,
  `bytebuf`, `statebus`), layout/autohide (`bar_layout`, `bar_autohide`),
  `icon`, `mango_ipc`, `render`, `theme`, `log`, `keyboard_parse.c` and
  `capture_cache.c` sources (see `TEST_SRC` in `Makefile`) and exercises config
  parsing/validation/rollback, fixture files in `tests/fixtures/`
  (`config-minimal.toml`, `config-invalid.toml`, `config-hover.toml`,
  `config-many.toml`), thumbnail cache/decoder behavior and backend NULL safety.
- **Core self-tests** — `tests/core_selftest.c` links `arena.c` and `reactor.c`
  and verifies allocator alignment/growth and reactor timers/fd/prepare hooks.
- **ByteBuf self-tests** — `tests/bytebuf_selftest.c` links `bytebuf.c` and
  checks growth, NUL termination and capped append.
- **Lua contract tests** — `tests/lua/test_modules.lua` loads every bundled
  module offline against stubbed shell output and exercises the module and
  drop-down contracts, watchers, state bus API and error recovery.
- **Sanitizers** — `make SANITIZE=1 test` builds with
  AddressSanitizer+UndefinedBehaviorSanitizer and runs the suites clean.
- **Live checks** — run `./mbar -c config/config.toml` in a MangoWM session and
  verify bars, focus changes, partial damage, drop-down and autohide; see
  [Development](guide/Development.md).

All suites run in `make test`; the normal build is warning-free.

## Source tree

```
src/
├── main.c                CLI entry point
├── version.h             MBAR_VERSION
├── config.{c,h}          arena-backed TOML parser, validation, config_diff
├── ctl.{c,h}             Unix domain socket control server and `--ctl` CLI client
├── log.{c,h}             optional timestamped file logging with rotation
├── core/
│   ├── app.{c,h}         App ownership, run loop, SIGHUP reload
│   ├── arena.{c,h}       bump/arena allocator
│   ├── bytebuf.{c,h}     growable capped byte buffer
│   ├── vec.h             overflow-checked dynamic array growth (`vec_grow` / `VEC_PUSH`)
│   ├── reactor.{c,h}     single-poll event loop, timer heap, signalfd
│   ├── statebus.{c,h}    topic subscriptions and publication
│   └── dbus_glue.{c,h}   libdbus watch/timeout → Reactor bridge
├── platform/
│   ├── backend.h         CompositorBackend vtable + wrappers
│   └── mango_ipc.{c,h}   MangoWM IPC backend and data model
├── bar.{c,h}             bar coordinator (surface, render, routing)
├── bar_internal.h        internal Bar struct/prototypes
├── bar_layout.{c,h}      pure widget layout engine
├── bar_autohide.{c,h}    pure autohide state machine
├── bar_dropdown.c        drop-down popup surface lifecycle
├── bar_tooltip.c         non-interactive bar hover tooltip overlay surface
├── widget.{c,h}          widget factory and lifecycle
├── widgets/              taglist, taskbar, tray, clock, pill, weather,
│                         sysmon_store.c, sysmon_ui.c, sysmon_internal.h,
│                         notifications, caffeine, keyboard, keyboard_parse.c
├── lua_widget.{c,h}      Lua host, module envs, bar rendering, StateBus API
├── lua_dropdown.c        Lua declarative card drop-down engine
├── lua_widget_internal.h shared Lua widget structs/constants
├── lua_children.c        panel.exec/watch/exec_async children (`posix_spawn`)
├── lua_reload.{c,h}      inotify debounced Lua module hot-reload watcher
├── art_cache.{c,h}       async HTTP(S)/file/data:image artwork cache
├── wayland.{c,h}         wl_display, layer-shell, shm, input, cursor shapes,
│                         ext-foreign-toplevel-list, ext-image-copy-capture
├── render/theme/icon/capture  drawing, palettes, icon lookup, async capture
├── capture_cache.{c,h}   pure C+Cairo LRU thumbnail cache and SHM pixel decoder
├── notify.{c,h}          org.freedesktop.Notifications server, sounds, DND
├── toast.{c,h}           notification popup surfaces
├── tray.{c,h}, tray_icon.c, tray_internal.h, dbusmenu.{c,h}
├── wallpaper.{c,h}       per-output wallpaper surfaces
├── xdg-popup-stub.c      xdg-popup protocol stub
└── generated/            build-time `wayland-scanner` protocol C/H files (gitignored)
sounds/
└── default, pop, chime, bell, alert (.wav)  synthesized notification presets
config/
├── config.toml          minimal example config
└── presets/             minimal, telemetry and dual-monitor starter configs
modules/
├── _util.lua             shared Lua helpers (quoting, trim, opt_bool/num, UTF-8 truncate, exec/exec_async/exec_detached, make_async_state)
├── _pactl.lua            shared PulseAudio/PipeWire factory for audio & audio_mic
├── _ipc.lua              shared compositor detection, watch/refresh poller (`make_poller`) & IPC helpers
└── *.lua                 12 bundled + 5 custom-IPC Lua widget modules
tests/
├── test_unit.c           C unit tests
├── core_selftest.c       arena + reactor self-tests
├── bytebuf_selftest.c    ByteBuf self-tests
├── fixtures/             TOML fixtures and test icons
└── lua/test_modules.lua  offline Lua module tests
```
