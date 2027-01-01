# Backends (MangoWM IPC, generic wlr-layer-shell mode and Wayland-standard scope)

mbar needs a compositor data source for:

- tags / workspaces (index, name, active and urgent state, layout symbol/name)
- toplevels / taskbar clients (title, app id, focused state, icon, actions)
- monitors (outputs, active monitor, active tag)
- keyboard layout (current layout name)
- actions (select tag, focus client, set layout, focus monitor)

This page explains which backend 0.10.3 ships, why, and what a Wayland-standard
backend would need. **The only compiled-in backend in 0.10.3 is MangoWM IPC,
behind the `CompositorBackend` seam introduced in 0.8.0.** Since 0.10.3, when
the MangoWM IPC socket is unavailable, mbar starts in **generic
wlr-layer-shell mode**: bars, tray, wallpaper, built-in desktop widgets and
the bundled `lua:ipc_*` widgets keep working, while backend polling and
compositor watches are skipped with an info log instead of a warning.
Alternative C backends are documented scope, not shipped code.

## Current backend: MangoWM IPC

All state arrives directly over MangoWM's `AF_UNIX` IPC socket (resolved from
`MANGO_INSTANCE_SIGNATURE` or the newest `$XDG_RUNTIME_DIR/mango-*.sock`),
speaking the same line protocol as `mmsg` without spawning an `mmsg` subprocess:

| Data | Socket command | Used by |
| --- | --- | --- |
| monitors, tags, active client, keyboard layout | `watch all-monitors` / `get all-monitors` | `src/core/app.c`, `src/widgets/taglist.c`, `src/widgets/keyboard.c`, `modules/layout.lua` (via native `panel.active_layout` / `panel.monitors`) |
| clients | `watch all-clients` | `src/core/app.c`, `src/widgets/taskbar.c` |
| keyboard layout stream | `watch keyboardlayout` | `src/core/app.c`, `src/widgets/keyboard.c` |
| actions | `dispatch <command>\n` over the IPC socket | taglist, taskbar, `modules/layout.lua`, Lua `panel.dispatch` |

Relevant source files:

- `src/platform/mango_ipc.c` / `src/platform/mango_ipc.h` — the MangoWM IPC
  client (direct `AF_UNIX` socket transport, reconnect-on-demand queries), the
  state structs and JSON parsing (`IpcMonitor`, `IpcClient`, `IpcTag`), and the
  `"mango"` `CompositorBackendOps` implementation (`mango_backend_create`).
- `src/platform/backend.h` — the `CompositorBackend` vtable seam (see below).
- `src/core/app.c` — creates the backend (`App.backend`), opens the watches
  (`watch all-monitors`, `watch all-clients`, `watch keyboardlayout`) through
  the backend, registers their descriptors on the Reactor, applies parsed state,
  and publishes StateBus topics; SIGHUP reload keeps the compositor connection.
- `src/bar.c` — receives the backend from `App` (`bar_create(..., backend, ...)`,
  `bar_backend()`), routes `taglist`/`taskbar` actions through
  `backend_dispatch`, and watches through `backend_watch_*`.
- `src/widgets/taglist.c`, `src/widgets/taskbar.c`,
  `src/widgets/keyboard.c` — consume the parsed state.
- Lua API: `panel.active_layout()` / `panel.monitors()` (live cached C monitor
  state), `panel.query(...)`, and `panel.dispatch(...)` go through the same
  backend (`lua_widget_set_backend`); `modules/layout.lua` is a complete
  example.

Widgets are written against the parsed state, not against raw MangoWM IPC JSON,
so a second backend mostly has to fill the same state structs and emit the same
kinds of events. `IpcClient` also carries an optional `foreign_id` field parsed
from JSON `"identifier"`, which `src/capture.c` uses to match native
`ext-foreign-toplevel-list-v1` handles for window previews (falling back to
unambiguous `app_id` + `title` when absent). The main coupling is
MangoWM-specific semantics: up to 32 tags per monitor (`IpcTag`: `index`,
`is_active`, `is_urgent`, `layout`, `client_count`, with `layout_symbol` on
`IpcMonitor`), and dispatch commands such as `view,`, `setlayout,` and
`focusmon,`.

## Why 0.10.3 still ships only MangoWM IPC

Implementing another backend is not just a different JSON parser:

- MangoWM's tag model (up to 32 indexed tags per monitor, per-tag `layout` and
  monitor `layout_symbol`, urgent flag, `view`/`setlayout` actions) has no
  direct equivalent in Wayland-standard protocols.
- A second backend needs a compositor probe or explicit config selection, a
  protocol XML generated into C (like the layer-shell protocols already in
  `protocols/` and `src/`), a dispatch loop for protocol events, and live
  testing against real compositors. That was out of scope for the 0.7.0
  release, which documented the scope instead of shipping a half-tested
  backend. Since 0.8.0, mbar has had the seam that makes such a backend
  pluggable without touching widgets, while still shipping only MangoWM IPC.

For other compositors, the shipped path in 0.10.3 is generic wlr-layer-shell
mode plus the bundled `lua:ipc_*` widgets (`modules/ipc_workspaces.lua`,
`ipc_taskbar.lua`, `ipc_layout.lua`, `ipc_keyboard.lua` and `ipc_tray.lua`),
which query Sway, Hyprland, Niri and River IPC through `panel.watch` /
`panel.exec_async` and publish the same StateBus topics. A C backend would
still need a probe, protocol bindings, a dispatch loop and live compositor
testing, so the Wayland-standard C backend scope below remains future work.

## What a Wayland-standard backend would map

### `ext-workspace-v1` (`ext_workspace_manager_v1`)

- Workspaces map to taglist entries: `id`, `name`, coordinates, active and
  urgent state, workspace `activate` / `create` / `remove` requests.
- Mapping to MangoWM tag fields: `is_active` → active workspace,
  `is_urgent` → urgent workspace (`IpcTag` has no `name` field; workspace names
  would need to be extended or mapped to indices).
- Not available: `layout`, `layout_symbol`, `client_count`, per-tag layout
  switching.
- Actions become `activate`/`create`/`remove`; there is no `setlayout`.
- Taglist could be built from this; `modules/layout.lua` could not offer
  layout switching (only workspace switching).

### `zwlr_foreign_toplevel_management_v1` (wlroots)

- Toplevels map to taskbar clients: title, `app_id`, `activated`,
  `minimized`, parent, plus activate / close / minimize / maximize requests.
- No workspace/tag assignment. A taskbar built on it cannot show which tag a
  client is on, and tag switching/listing is not available from this protocol.
- Compositors that expose it (typical wlroots-based ones, e.g. Sway, Hyprland
  through its own integration, river, etc.) could get a taskbar-only mode.

### Keyboard layout

There is no standard Wayland protocol for the live keyboard layout. Reading
it requires compositor IPC or a dedicated helper; `org.freedesktop.locale1`
does not report live layout changes. A future backend would keep a
compositor-specific source (or document the keyboard widget as
MangoWM-only).

### The `CompositorBackend` seam (since 0.8.0)

The seam lives in `src/platform/backend.h`. A `CompositorBackend` is an opaque
context plus a `CompositorBackendOps` vtable; inline wrappers are NULL-safe and
return `false`/`NULL`/`-1` when a hook is missing. Hooks:

| Hook | Purpose |
| --- | --- |
| `name` | backend identifier (`"mango"`) |
| `open(err, errlen)` | open the connection, or an object ready to reconnect; may return `NULL` |
| `close(ctx)` | release the context |
| `query(ctx, cmd, out)` | one-shot query, returns JSON in `*out` |
| `dispatch(ctx, cmd)` | run an action |
| `watch_open(ctx, stream)` | open a persistent event stream |
| `watch_fd(watch)` | file descriptor of that stream |
| `watch_drain(watch, cb, ud)` | read and dispatch pending JSON lines |
| `watch_close(watch)` | close a stream |
| `parse_monitors(json, out, count, cap)` | fill/grow the `IpcMonitor` array |
| `parse_clients(json, out, count, cap)` | fill/grow the `IpcClient` array |
| `parse_keyboardlayout(json, out, outlen)` | extract the current layout name |

The data model (`IpcMonitor`, `IpcClient`, `IpcTag` and their free helpers)
stays in `src/platform/mango_ipc.h` and is shared by all backends: a backend
maps its own protocol state onto these records. Widgets still consume that
model, so implementing a backend never touches widget code.

`mango_backend_create(err, sizeof err)` is the first and only compiled-in
implementation. `src/core/app.c` creates it at startup into `App.backend` and
destroys it on shutdown; `bar_create` receives the same pointer and exposes
`bar_backend()`. If creation returns `NULL` (no MangoWM IPC socket), mbar runs
in generic wlr-layer-shell mode: backend wrappers are NULL-safe, the app skips
backend watches and polling, and logs an info line instead of a warning.
Core code never talks to the MangoWM socket directly: queries go through `backend_query`,
actions through `backend_dispatch`, streams through
`backend_watch_open`/`_fd`/`_drain`/`_close`, and state payloads through
`backend_parse_*`. Watch descriptors are registered on the Reactor, so backend
events share the single poll loop. The backend object survives a SIGHUP reload
(the bars are rebuilt with the same pointer). `CompositorBackend *` is
non-owning for bars/widgets/Lua.

There is **no `[general] backend` key and no runtime probe yet**: exactly one
implementation is compiled in and hard-wired in `app_create`. The Lua API
(`panel.query`, `panel.watch`, `panel.dispatch`) is backend-neutral already.

## Compatibility matrix

| Compositor | 0.10.3 backend | Tags / workspaces | Taskbar | Layout actions |
| --- | --- | --- | --- | --- |
| MangoWM | MangoWM IPC | yes | yes | yes (`setlayout`) |
| Sway / Hyprland / Niri / River | generic wlr-layer-shell + `lua:ipc_*` widgets | `lua:ipc_workspaces` | `lua:ipc_taskbar` | `lua:ipc_layout` |
| Compositors with `wlr-foreign-toplevel` (C backend scope) | not implemented | no | taskbar only (future) | no |
| Compositors with `ext-workspace-v1` (C backend scope) | not implemented | taglist only, experimental (future) | no | no |
| GNOME / KDE | not planned | no | no | no |

MangoWM exposes its own IPC; mbar does not rely on MangoWM implementing
`ext-workspace` or `wlr-foreign-toplevel`.

## Current scope (0.10.3) and adding a backend

Shipped since 0.8.0 (current in 0.10.3): the `CompositorBackend` seam, with
MangoWM IPC as the only compiled-in backend; since 0.10.3 a missing backend
falls back to generic wlr-layer-shell mode using the bundled `lua:ipc_*`
widgets, while the documented Wayland-standard C backend scope above remains
future work.

Adding a backend now:

1. Implement a `CompositorBackendOps` table plus `CompositorBackend` context,
   modelled on `src/platform/mango_ipc.c`; map protocol state into
   `IpcMonitor` / `IpcClient` / `IpcTag` and implement `watch_open`/`watch_fd`/
   `watch_drain` (the app opens the stream names `watch all-monitors`,
   `watch all-clients`, `watch keyboardlayout`), `query`, `dispatch`, and the
   three `parse_*` hooks.
2. Add any protocol XML under `protocols/` plus code generation, or hand-write
   bindings; place the new `src/platform/<backend>.{c,h}` in the Makefile
   (`WAYLAND_SRC` / `libmbar_wayland.a`, so the generated protocol code and
   platform sources stay together). Implement factory
   `CompositorBackend *<backend>_backend_create(char*, size_t)` and a destroy
   helper.
3. Select it in `app_create` (`src/core/app.c`) — currently
   `a.backend = mango_backend_create(...)` — and, if config selection is added,
   key on a new `[general]` option and probe the environment. The destructor
   `compositor_backend_destroy` already frees any `CompositorBackend`.
4. If the new backend cannot provide a field (layout symbol, tag assignment),
   leave those records empty so existing widgets degrade gracefully instead of
   being removed.
5. Add unit tests for the parse/mapping hooks, live-test on the target
   compositor, and update this page. For a quick prototype without C and
   compositor-specific bindings, write Lua widgets driven by your compositor's
   IPC (or publish state with `mbar.publish(topic, payload)` and consume it with
   `mbar.subscribe`) — see [Custom IPC as Lua Widgets](Custom-IPC-Lua.md) for
   complete workspaces, taskbar, layout, keyboard layout and tray examples, and
   [Lua-Widgets](Lua-Widgets.md) for the API reference; only built-in topic
   names reach the C widgets.

See also: [Architecture](../ARCHITECTURE.md), [Configuration](Configuration.md),
[Lua-Widgets](Lua-Widgets.md), [Custom IPC as Lua Widgets](Custom-IPC-Lua.md).
