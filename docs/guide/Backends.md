# Backends (MangoWM IPC and Wayland-standard scope)

mbar needs a compositor data source for:

- tags / workspaces (index, name, active and urgent state, layout symbol/name)
- toplevels / taskbar clients (title, app id, focused state, icon, actions)
- monitors (outputs, active monitor, active tag)
- keyboard layout (current layout name)
- actions (select tag, focus client, set layout, focus monitor)

This page explains which backend 0.7.0 ships, why, and what a Wayland-standard
backend would need. **The only implemented backend in 0.7.0 is MangoWM IPC
(`mmsg`).** Alternative backends are documented scope, not shipped code.

## Current backend: MangoWM IPC

All state arrives through `mmsg`:

| Data | Command | Used by |
| --- | --- | --- |
| monitors, tags, active client, keyboard layout | `watch all-monitors` / `get all-monitors` | `src/main.c`, `src/widgets/taglist.c`, `src/widgets/keyboard.c`, `modules/layout.lua` |
| clients | `watch all-clients` | `src/main.c`, `src/widgets/taskbar.c` |
| keyboard layout stream | `watch keyboardlayout` | `src/widgets/keyboard.c` |
| actions | `mmsg dispatch <command>` | taglist, taskbar, `modules/layout.lua`, Lua `panel.dispatch` |

Relevant source files:

- `src/ipc.c` / `src/ipc.h` — the IPC client, state structs and JSON parsing
  (`Ipc`, `ipc_new`, `ipc_fd`, `ipc_send`, `ipc_add_monitor`,
  `ipc_add_client`, `ipc_remove_client`).
- `src/main.c` — opens the watches (`watch all-monitors`,
  `watch all-clients`, `watch keyboardlayout`), polls their file descriptors,
  applies state and triggers redraws; SIGHUP reload keeps the compositor
  connection.
- `src/widgets/taglist.c`, `src/widgets/taskbar.c`,
  `src/widgets/keyboard.c` — consume the parsed state.
- Lua API: `panel.query("get all-monitors")` and
  `panel.watch("watch all-monitors", fn)`, plus `panel.dispatch(...)`;
  `modules/layout.lua` is a complete example.

Widgets are written against the parsed state, not against `mmsg` output, so a
second backend mostly has to fill the same state structs and emit the same
kinds of events. The main coupling is MangoWM-specific semantics: tags 1-9
with `symbol`, `name`, `layout`, `layout_symbol`, commands such as `view,`,
`setlayout,` and `focusmon,`.

## Why 0.7.0 stays MangoWM-only

Implementing another backend is not just a different JSON parser:

- MangoWM's tag model (named tags, per-tag layout symbol, urgent flag,
  `view`/`setlayout` actions) has no direct equivalent in Wayland-standard
  protocols.
- A second backend needs a compositor probe or explicit config selection, a
  protocol XML generated into C (like the layer-shell protocols already in
  `protocols/` and `src/`), a dispatch loop for protocol events, and live
  testing against real compositors. That was out of scope for the 0.7.0
  release, so this release documents the scope instead of shipping a
  half-tested backend.

## What a Wayland-standard backend would map

### `ext-workspace-v1` (`ext_workspace_manager_v1`)

- Workspaces map to taglist entries: `id`, `name`, coordinates, active and
  urgent state, workspace `activate` / `create` / `remove` requests.
- Mapping to MangoWM tag fields: `is_active` → active workspace,
  `is_urgent` → urgent workspace, `name` → workspace name.
- Not available: layout symbol/name, client count, per-tag layout switching.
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

### Backend selection and internal shape

Future design (not in 0.7.0): a `BackendOps` table — init, poll fds, dispatch,
state query, action dispatch — with the current `ipc.c` implementation as
`"mango"`. Config could add `[general] backend = "mango"` with optional
`"ext-workspace"` / `"wlr-foreign-toplevel"` and/or runtime probing. The Lua
API (`panel.query`, `panel.watch`, `panel.dispatch`) should stay stable, with
backend-neutral JSON keys.

## Compatibility matrix

| Compositor | 0.7.0 backend | Tags / workspaces | Taskbar | Layout actions |
| --- | --- | --- | --- | --- |
| MangoWM | MangoWM IPC | yes | yes | yes (`setlayout`) |
| Compositors with `wlr-foreign-toplevel` | not implemented | no | taskbar only (future) | no |
| Compositors with `ext-workspace-v1` | not implemented | taglist only, experimental (future) | no | no |
| GNOME / KDE | not planned | no | no | no |

MangoWM exposes its own IPC; mbar does not rely on MangoWM implementing
`ext-workspace` or `wlr-foreign-toplevel`.

## Scope for 0.7.0 and adding a backend

Shipped in 0.7.0: MangoWM IPC backend, documented scope above, dynamic
widget/watch capacities and non-blocking Lua child processes.

Adding a backend later would require:

1. Protocol XML in `protocols/` plus code generation (or hand-written bindings
   for `ext-workspace` / `wlr-foreign-toplevel`), added to `src/` and `SRC` in
   the Makefile.
2. A backend module implementing init, fds, dispatch, state fill and actions,
   selected by config and/or runtime probe.
3. Updates to widgets that rely on MangoWM-specific fields (layout symbol,
   tag assignment per client); unsupported fields should degrade gracefully
   instead of hiding the widget.
4. Unit tests for the state mapping and live verification on the target
   compositor; then a docs update replacing this "not implemented" note.

See also: [Architecture](Architecture), [Configuration](Configuration),
[Lua-Widgets](Lua-Widgets).
