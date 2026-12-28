# Custom IPC as Lua Widgets

mbar's built-in `taglist`, `taskbar`, `keyboard` widgets and `lua:layout` talk
to MangoWM's native C IPC backend. On other Wayland compositors — or for custom
daemons and Unix sockets — mbar ships five ready-to-use, event-driven Lua
widgets in `modules/` (installed to `/usr/share/mbar/modules/`):

- `lua:ipc_workspaces` ([`modules/ipc_workspaces.lua`](../../modules/ipc_workspaces.lua))
- `lua:ipc_taskbar` ([`modules/ipc_taskbar.lua`](../../modules/ipc_taskbar.lua))
- `lua:ipc_layout` ([`modules/ipc_layout.lua`](../../modules/ipc_layout.lua))
- `lua:ipc_keyboard` ([`modules/ipc_keyboard.lua`](../../modules/ipc_keyboard.lua))
- `lua:ipc_tray` ([`modules/ipc_tray.lua`](../../modules/ipc_tray.lua))

The four compositor widgets share backend detection, coalesced async refresh,
and `panel.watch()` scaffolding via [`modules/_ipc.lua`](../../modules/_ipc.lua)
and [`modules/_util.lua`](../../modules/_util.lua). They auto-detect
**Hyprland** (legacy `.conf` and 0.56+ Lua config), **Sway**, **Niri**, and
**River (classic)** — override via
`backend = "auto" | "hyprland" | "hyprland-lua" | "sway" | "niri" | "river"` in
`[widget.lua.<name>]`. You can use them directly without copying anything, or
copy a module to `~/.config/mbar/widgets/` to customize it.

## Prerequisites

- **Hyprland:** `hyprctl`, `jq`, and `socat` (for `.socket2.sock` push events).
  Legacy `.conf` (`hyprland`) and 0.56+ Lua config (`hyprland-lua`) are
  auto-detected.
- **Sway:** `swaymsg` and `jq`.
- **Niri:** `niri` and `jq`.
- **River (classic `0.3.x`):** `riverctl`, `lswt` (and/or `wlrctl`), and
  optionally `river-bedload` + `jq`.
- **Custom tray (`ipc_tray`):** `gdbus` (GLib) for D-Bus StatusNotifierWatcher,
  or custom `list_cmd` / `watch_cmd` / `activate_cmd` hooks. Note that mbar's
  built-in `tray` widget is already compositor-independent (see [Tray](Tray.md)).

Without an event watcher tool (e.g. `socat`), all five widgets still update on
their 30 s (`30000` ms) fallback `tick_ms()`.

## Bundled IPC Widgets

All refreshes run asynchronously via `panel.exec_async()` with in-flight
coalescing, and identical `panel.watch()` commands across widgets are
deduplicated by mbar into a single subprocess.

### 1. `lua:ipc_workspaces`

Shows active and occupied workspaces/tags (`[1] 2 3`, `!` for urgent), cycles on
left click or wheel, and opens a picker with window counts and
`+ Next empty workspace` (Hyprland/Sway/Niri) on right click.

- Options: `backend` (`"auto"`), `monitor` (filter to one output), `tags`
  (`"1,2,3,4,5,6,7,8,9"` River fallback when `river-bedload` is absent),
  `inline_controls` (`false`; clickable per-workspace bar controls, up to 8 on
  horizontal bars), `empty` (`"-"`).

### 2. `lua:ipc_taskbar`

Displays the active window title and window count (`Title (N)`), scrolls
through open windows in unified `clients`-list order across all four
compositors, and opens a clickable window switcher with **Close focused window**.

- Options: `backend` (`"auto"`), `max_chars` (`32`), `show_icon` (`false`),
  `icon` (`"app"`), `empty` (`"Desktop"`), `inline_controls` (`false`; adds
  clickable `‹` / `›` cycle buttons).

### 3. `lua:ipc_layout`

Displays and cycles the window layout (Hyprland `dwindle`/`master`, Sway
`splith`/`splitv`/`tabbed`/`stacking` with `"stacked"` normalized to
`"stacking"`, Niri column width presets, River `rivertile` `main-location`
tracked separately from the generator name).

- Options: `backend` (`"auto"`), `layouts` (comma-separated list override),
  `label` (Niri/River fallback label), `show_icon` (`false`), `icon_only`
  (`false`).

### 4. `lua:ipc_keyboard`

Shows the active keyboard layout (short code or full name), cycles on left
click / scroll, and opens a layout picker on right click. Hyprland
`activelayout>>` and Niri `KeyboardLayoutSwitched` events update in-place with
zero subprocess forks.

- Options: `backend` (`"auto"`), `format` (`"short"` | `"full"`), `device`
  (Hyprland/Sway keyboard identifier), `layouts` (River set-only list),
  `unknown` (`"--"`), `show_icon` (`false`), `icon` (`"keyboard"`).

### 5. `lua:ipc_tray`

Queries `org.kde.StatusNotifierWatcher` asynchronously over D-Bus via `gdbus`
(parsing single- and double-quoted GVariant titles and invoking `Activate`), or
integrates with any custom daemon.

- Options: `list_cmd` (prints `id<TAB>label` per line), `watch_cmd`,
  `activate_cmd` (receives shell-quoted `id`), `empty` (`"tray 0"`),
  `show_icon` (`false`), `icon` (`"app"`).

## Sharing one event socket (`mbar.publish` / `mbar.subscribe`)

mbar automatically deduplicates identical `panel.watch()` commands into one OS
subprocess. To parse each event line only once across custom widgets, publish
parsed events over the Lua StateBus (see
[Lua Widgets](Lua-Widgets.md#state-bus-from-lua-mbarsubscribe--mbarpublish)):

```lua
-- Primary watcher widget:
panel.watch(socat_cmd, function(line)
    local event, data = line:match("^([^>]+)>>(.*)$")
    if event then mbar.publish("hypr:" .. event, data) end
end)

-- Subscriber widget (can return 0 from M.tick_ms()):
function M.init(_opts)
    mbar.subscribe("hypr:activelayout", function(_topic, payload)
        local _dev, layout = (payload or ""):match("^([^,]*),(.+)$")
        if layout then active_keymap = layout end
    end)
end
```

## Compositor IPC Reference

| Feature | Hyprland (`.conf` / 0.56+ Lua) | Sway | Niri | River (classic `0.3.x`) |
|---|---|---|---|---|
| **Workspaces / Tags** | `hyprctl -j workspaces` / `dispatch workspace <id>` (0.56+: `dispatch 'hl.dsp.focus({ workspace = "<id>" })'`) | `swaymsg -rt get_workspaces` / `swaymsg workspace <name>` | `niri msg -j workspaces` / `niri msg action focus-workspace <idx>` | `river-bedload -print active -minified` / `riverctl set-focused-tags <mask>` |
| **Taskbar / Windows** | `hyprctl -j clients` / `dispatch focuswindow address:<addr>` (0.56+: `dispatch 'hl.dsp.focus({ window = "address:<addr>" })'`) | `swaymsg -rt get_tree` / `swaymsg '[con_id=<id>] focus'` | `niri msg -j windows` / `niri msg action focus-window --id <id>` | `lswt -c iat` (unescape `\,`) or `wlrctl toplevel list` / `wlrctl toplevel focus` |
| **Layout** | `hyprctl -j getoption general:layout` / `keyword general:layout <name>` (0.56+: `general.layout` + `eval "hl.config({ general = { layout = '<name>' } })"`) | `swaymsg -rt get_tree` / `swaymsg layout <name>` | `niri msg action switch-preset-column-width` | `river-bedload -print layout -minified` / `riverctl send-layout-cmd rivertile "main-location <side>"` |
| **Keyboard layout** | `hyprctl -j devices` / `switchxkblayout <dev> next` | `swaymsg -rt get_inputs` / `swaymsg input type:keyboard xkb_switch_layout next` | `niri msg -j keyboard-layouts` / `niri msg action switch-layout next` | Set-only (`riverctl keyboard-layout <layout>`) |
| **Event stream** | `socat -u "UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock" -` | `swaymsg -t subscribe -m '["workspace","window","input"]'` | `niri msg -j event-stream` | `river-bedload -watch focused -minified` / `stdbuf -oL lswt -w` |

**Compositor notes:**

- `panel.watch()` uses a heap-grown `ByteBuf` capped at **64 KiB**
  (`LUA_WATCH_MAX`), so long Sway, Niri, and River JSON lines arrive intact.
- **Sway:** always pass `-rt` (`--raw`) for JSON queries; `layout toggle` acts
  on the focused container rather than always the workspace node.
- **River:** non-monolithic `river 0.5.2` (`river-window-management-v1` only)
  ships no `riverctl`/`rivertile`; classic River is packaged as
  `river-classic` (`0.3.x`). With `lswt 2.0.0`, `lswt -j` emits invalid JSON
  (unquoted hex `identifier`), so `ipc_taskbar` uses `lswt -c iat` and unescapes
  `\,` and `<NULL>`. Pass `-minified` to `river-bedload` and `stdbuf -oL` to
  `lswt -w`.

## Verified Compatibility

| Target | Version tested | Status | Notes |
|---|---|---|---|
| **Hyprland (legacy `.conf`)** | `0.55.4` | Pass | Auto-detected as `hyprland`; workspaces, taskbar, layout, keyboard, `.socket2.sock`. |
| **Hyprland (Lua config)** | `0.57.2` | Pass | Auto-detected as `hyprland-lua`; `hl.dsp.*` + `hl.config(...)` + `.socket2.sock`. |
| **Sway** | `1.12` | Pass | Full `subscribe` JSON lines (up to 3904 B), counts, urgent, `+ Next empty`, `stacked`↔`stacking`. |
| **Niri** | `26.04` | Pass | Full `event-stream` lines, named workspaces, `[name]` labels, in-place `KeyboardLayoutSwitched`. |
| **River (classic)** | `0.3.18` (`lswt 2.0.0`, `wlrctl 0.2.2`) | Pass | Auto-detected as `river`; `opts.tags` fallback, `lswt -c iat`, `wlrctl`, `last_location`. |
| **River (non-monolithic)** | `0.5.2` | No built-in IPC | IPC depends on the external WM chosen for `river-window-management-v1`. |
| **Custom tray (`ipc_tray`)** | Private D-Bus + custom `list_cmd` | Pass | Async D-Bus GVariant parsing, `Activate(0, 0)`, and custom `list_cmd`/`activate_cmd`. |

## Example `config.toml`

```toml
[general]
font = "JetBrainsMono Nerd Font 12"
bg_opacity = 85

[bar-1]
output = ""
position = "top"
height = 32
left = ["lua:ipc_workspaces", "lua:ipc_layout"]
center = ["lua:ipc_taskbar"]
right = ["lua:ipc_keyboard", "clock", "lua:ipc_tray"]

[widget.lua.ipc_workspaces]
backend = "auto"    # "auto" | "hyprland" | "hyprland-lua" | "sway" | "niri" | "river"
padding = 8

[widget.lua.ipc_layout]
backend = "auto"
show_icon = true

[widget.lua.ipc_taskbar]
backend = "auto"
max_chars = 36
show_icon = true

[widget.lua.ipc_keyboard]
backend = "auto"
format = "short"
show_icon = true

[widget.lua.ipc_tray]
show_icon = true
```

See also: [Lua Widgets](Lua-Widgets.md),
[Bundled Lua Widgets](Bundled-Lua-Widgets.md), [Backends](Backends.md),
[Configuration](Configuration.md), [Widgets and options](Widget-Options.md).
