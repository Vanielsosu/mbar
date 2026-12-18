# Lua Widgets

Any bar entry of the form `"lua:<name>"` creates a widget implemented in Lua.
mbar keeps one shared Lua 5.3 state for all Lua widgets.

```toml
[bar-1]
right = ["clock", "lua:cpu_temp", "lua:hello"]

[lua]
dir = "~/.config/mbar/widgets"     # default (XDG config dir is honoured)

[widget.lua.cpu_temp]              # options for "lua:cpu_temp"
label = "CPU"
```

Module lookup: `<dir>/<name>.lua` or `<dir>/<name>/init.lua` in the configured
`[lua] dir`, then `/usr/share/mbar/modules/` (the bundled examples), then
`./modules/` (running from a source checkout). Modules are **not** loaded with
`require()`: mbar reads the module file with `luaL_loadfile` and gives the
module chunk its own environment table (`{ __index = _G, panel = <bound
panel>, mbar = <bound mbar> }`) as `_ENV`. That is what makes two `lua:<name>`
widgets independent: each widget has its own module table, its own options and
its own `panel`/`mbar` functions bound to the calling widget's context. Helper
modules may still be pulled in with `require()`; they see the global `panel` /
`mbar` tables, which are not bound to a widget context (see below).

The options section for `lua:<name>` is `[widget.lua.<name>]` (the colon becomes
a dot because TOML section names cannot contain `:`); every key/value in it is
passed to the module as the `opts` table. Clickable drop-down rows
(`{ label = ..., callback = ... }`) are highlighted while the pointer is over
them; the fill colour is `hover_bg` in `[widget.lua.<name>]` (default
`#ffffff1a`). Informational rows and separators are not highlighted.

The host itself also reads these options from `[widget.lua.<name>]`:
`padding` (default 10), `fg` (default `#d4d4d4`), `icon_size` (16, clamped
8..64), `spacing` (4, gap between icon and text), `bg_radius` (default 4,
clamped 0..32) and `bg_margin_x` / `bg_margin_y` (default 0, clamped 0..32)
for the dynamic background pill, and `hover_bg` (clickable row fill, default
`#ffffff1a`).

## Module contract

```lua
local M = {}

function M.init(opts) end                 -- optional, once at creation
function M.text(opts) return "..." end    -- REQUIRED: bar text
function M.icon(opts) return nil end      -- optional: icon file name from icons-path
function M.tick_ms() return 1000 end      -- optional: refresh rate, 100..60000
function M.click(button, x, y, opts) end  -- optional: true = handled/redraw
function M.scroll(delta, opts) end        -- optional
function M.dropdown(opts) end             -- optional: drop-down contents
return M
```

- `text(opts)` is required and is called on every tick (and on creation).
  It may return a plain string or a table `{ text = "...", fg = "...",
  bg = "..." }` for per-state styling (see
  [Dynamic text styling](#dynamic-text-styling)).
- `icon(opts)` is optional and refreshed together with the text: return an icon
  name from `[general] icons-path` (see
  [Configuration](Configuration.md#icon-files-icons-path)) and it is drawn
  before the text at `icon_size` (widget option, default 16, clamped 8..64).
  Monochrome files are tinted with the widget's `fg` colour; return `nil`/`""`
  for text only.
- `tick_ms()` defaults to 1000 ms, clamped to 100..60000.
- If `click` returns `true`, mbar redraws the widget. If a module defines
  `dropdown()` **and** `click` returns nothing/false, clicking the widget
  toggles its drop-down (like the built-in clock).
- `scroll(delta, opts)` is called for mouse-wheel events over the widget
  (`delta > 0` = up, `delta < 0` = down); the module decides the step.
- `dropdown(opts)` returns `nil` or a table. Two forms are accepted:
  - informational: `{ width = 240, height = 90, lines = { "line 1", "line 2" } }`
    — lines are drawn but not clickable;
  - interactive: `{ width = 260, title = "Volume", items = { ... } }` where each
    entry is `{ label = "Volume +5%", callback = function(opts) ... end }`, a
    separator is `{ sep = true }`, and the optional `height` overrides the
    computed height. A row may also carry `icon = "name"` — a named icon from
    `icons-path` (drawn at 16 px to the left of the label; monochrome icons are
    tinted like the label). Tapping an item runs its `callback(opts)`; mbar then
    refreshes the bar text and the drop-down and redraws. The drop-down is
    re-fetched every time it is opened.
  - The number of rows is **not capped** (the old 32-row limit is gone): mbar
    stores all rows from both forms in one dynamically growing row list. Row
    label text is truncated to 128 bytes (`LUA_DROPDOWN_LINE`), and the
    drop-down title uses the same limit. `lines` and `items` may be mixed in the
    same table; `lines` rows are informational, `items` rows carry callbacks and
    separators.
- Clicking the widget itself (outside the drop-down) still goes through
  `click()`; returning `false`/`nil` toggles the drop-down.
- A module error shows a `!<name>` placeholder and retries with exponential
  backoff (1 s, 2 s, 4 s, 8 s, 16 s, then 30 s), reloading the module from disk
  on each attempt; see [Error recovery and reloading](#error-recovery-and-reloading).
  Fix the file and the widget recovers on the next retry without a restart.

## Dynamic text styling

`M.text(opts)` may return a table instead of a string to colour the widget per
state — for example, a warning temperature:

```lua
function M.text(opts)
    local temp = read_temp()
    if temp > 80 then
        return { text = string.format("%d°C", temp), fg = "#ff5555",
                 bg = "#ff000033" }
    end
    return { text = string.format("%d°C", temp), fg = "#d4d4d4" }
end
```

- `text` (string, required) is the bar text; `fg` and `bg` are optional
  `#rrggbb` / `#rrggbbaa` colours validated with the config colour parser
  (invalid values are ignored).
- `fg` overrides the widget `fg` for the text and its icon; `bg` fills a
  rounded pill behind the whole widget.
- Pill geometry uses the widget options `bg_radius` (default 4, clamped
  0..32), `bg_margin_x` / `bg_margin_y` (default 0, clamped 0..32) so the
  pill can be inset from the widget bounds.
- Returning a string keeps the default styling. `fg`/`bg` are reset on every
  call, so returning a string clears any dynamic colours.

## Error recovery and reloading

Module errors no longer disable a widget until restart:

- If module loading or `M.text`, `M.click`, `M.scroll`, `M.dropdown` or a
  drop-down row callback raises an error, mbar logs
  `[lua] widget '<name>': <phase>: <error>` and shows a `!<name>` placeholder
  instead of the bar text.
- The widget is retried with an exponential backoff: 1 s, 2 s, 4 s, 8 s, 16 s,
  then every 30 s. Each retry drops the module table and its per-widget
  environment, stops its watches and `exec_async` jobs, clears the drop-down
  state, reloads the module file from disk into a fresh environment and runs
  `init`/`text` again. Fix the file and the widget recovers on the next retry
  without restarting mbar.
- A successful `text()` call clears the error state and restores the normal
  `tick_ms` refresh.
- `SIGHUP` reloads the configuration file and all Lua modules in place (bars
  are rebuilt; compositor state, tray, notifications and wallpaper stay alive)
  — see [Configuration](Configuration.md#reloading-sighup). The same reload
  also repairs modules that failed to load at startup.

## panel table

| Call | Description |
|---|---|
| `panel.dispatch(cmd)` | run a MangoWM IPC command, e.g. `panel.dispatch("view,2")` |
| `panel.exec(cmd)` | run a shell command with `/bin/sh -c` and return its stdout (CR/LF trimmed, 64 KiB cap; `nil` on failure) |
| `panel.exec_async(cmd, callback)` | run a shell command **without blocking the bar**; `callback(stdout)` is called once when the command exits (CR/LF trimmed, 64 KiB cap; see below) |
| `panel.watch(cmd, callback)` | run a long-lived helper command and call `callback(line)` for each stdout line (see below) |
| `panel.query(cmd)` | run a MangoWM IPC query and return the JSON string (or nil) |
| `panel.log(msg)` | print `lua: <msg>` to stderr |
| `panel.now()` | milliseconds from a monotonic clock |
| `panel.BTN_LEFT` / `panel.BTN_RIGHT` / `panel.BTN_MIDDLE` | Linux button codes (272/273/274) |

## Event-driven updates (`panel.watch`)

`panel.watch(cmd, callback)` is the event-driven counterpart of the polling
tick: mbar keeps a helper command running and refreshes the widget when it
prints something. `cmd` runs as `/bin/sh -c <cmd>` with stdout piped back;
`callback` is invoked with **one stdout line at a time** (a Lua string without
the trailing newline). After a batch of lines the host calls `M.text()` again
and redraws the bar, so the module only has to mark its state dirty (or
nothing at all, if `text()` re-reads fresh data every call).

```lua
function M.init(opts)
    if panel and panel.watch then
        panel.watch("pactl subscribe", function(line)
            -- an event arrived; the host refreshes text() right after
        end)
    end
end
```

- `panel.watch` may only be called from module code: `init`, `text`, `icon`,
  `dropdown`, `click`, `scroll`, drop-down row callbacks or another watch
  callback. Outside a module call it logs a warning and returns `nil`.
- There is no fixed per-widget watch limit: watch and `exec_async` storage
  grows on demand, and the main loop sizes its polling fd array from the number
  of active children, so many widgets and watches work without a cap. It
  returns `true` when the helper was started, `nil` on failure.
- After the child exits, the watch is respawned lazily **2 seconds later** by
  the main loop (a failed respawn is retried 2 s later).
- Callback errors are logged and do not stop the watch; a `SIGTERM` is sent
  and the pipe closed when the widget is destroyed.
- The `tick_ms` polling timer is unchanged and stays as the **fallback**
  (e.g. when the helper command is missing or does not support streaming).
  Watch pipes are polled alongside the Wayland/D-Bus fds in the main loop.

## Non-blocking one-shot commands (`panel.exec_async`)

`panel.exec(cmd)` waits for the command to finish before returning, so a slow
command freezes the whole bar. `panel.exec_async(cmd, callback)` runs `cmd` as
`/bin/sh -c <cmd>` in the background and returns immediately; `callback` is
invoked once with the command's stdout (trailing CR/LF trimmed, at most
64 KiB) — or `""` when it produced no output — when the command exits. The bar
keeps repainting and handling input while the command runs.

```lua
local temperature = "?"

function M.init(opts)
    if panel and panel.exec_async then
        panel.exec_async("sensors | grep Package", function(out)
            temperature = out:match("(%d+)°C") or "?"
        end)
    end
end

function M.text(opts)
    return "CPU " .. temperature
end
```

- The callback runs from the main loop with the current widget's `opts` table,
  the same context as `panel.watch` callbacks; `M.text()` is refreshed and the
  bar is redrawn right after it. An error in the callback is logged and does
  not disable the module.
- It may only be called from module code (`init`, `text`, `icon`, `dropdown`,
  `click`, `scroll`, drop-down row callbacks or a watch/exec callback).
  Outside a module call it logs a warning and returns `nil`.
- There is no fixed per-widget job limit: pending `exec_async` jobs are stored
  in a dynamically growing list. Each job accumulates stdout on the heap in a
  `ByteBuf` that starts small and doubles as needed, up to the 64 KiB
  `LUA_EXEC_MAX` cap.
- If the command writes more than 64 KiB, the job is finished (and the child
  terminated) with the first 64 KiB as the callback argument, so a noisy
  command cannot stall the loop.
- The pipe is non-blocking and polled alongside the Wayland/D-Bus/watch fds
  in the main loop; pending jobs are killed and their callbacks dropped when
  the widget is destroyed.

## State bus from Lua (`mbar.subscribe` / `mbar.publish`)

Lua modules can take part in the same state fan-out that drives the C widgets.
The `mbar` table is bound to the calling widget's context, just like `panel`:

| Call | Description |
|---|---|
| `mbar.subscribe(topic, fn)` | call `fn(topic, payload)` when `topic` fires; returns `true`, or `nil` when there is no widget context / out of memory |
| `mbar.publish(topic, payload)` | publish an event; returns `true` when a built-in topic was also published on the C StateBus, else `false`/`nil` |

Built-in topic names and their bits:

| Topic | Meaning |
|---|---|
| `monitors` | monitor/tag state (`all-monitors`) |
| `clients` | taskbar client list (`all-clients`) |
| `keyboard` | keyboard layout |
| `tray` | tray items changed |
| `notify` | notification history changed |
| `theme` | theme/colours reloaded |
| `config` | configuration reloaded |

- A callback has the signature `fn(topic, payload)`. For built-in StateBus
  events the host calls it with the subscribed topic and a **`nil` payload**;
  for `mbar.publish(topic, payload)` the second argument is whatever the
  publisher passed (a string, number, boolean or table). Lua strings/tables are
  passed by reference for the duration of the call — copy data you keep.
- Publishing and delivery are **synchronous** on the main loop. The host walks
  all live widgets' subscription lists; a callback may itself call
  `mbar.publish()`, though avoid unbounded publish/subscribe cycles.
- Publishing a **built-in** topic name also publishes on the C StateBus, so
  bars and C widgets subscribed to that topic are notified and repaint (a
  `publishing_lua` guard prevents the C event from being bounced back to Lua a
  second time). The publish carries no state records: built-in widgets keep
  drawing the monitor/client data they already have. Publishing a **custom**
  name only reaches Lua subscribers of that name.
- Subscriptions are per widget and dynamic (no fixed count). They disappear
  when the widget is destroyed or reloaded; there is no unsubscribe call —
  create/restart the module or keep the callback small.
- The callback does not itself force `M.text()`; the widget's text is rebuilt on
  its next tick (`tick_ms`, default 1000 ms), so lower `tick_ms` for a
  fast-changing consumer. A `panel.watch()` callback refreshes text immediately.

### Publisher module

A module can import workspaces from `hyprctl` or `swaymsg` and publish them on
a custom topic:

```lua
-- workspaces.lua: publish the workspace list on the "workspaces" topic
local M = {}

local function import()
    -- Sway:  swaymsg -t get_workspaces | jq -r '.[].name'
    -- Hyprland: hyprctl -j workspaces | jq -r '.[].name'
    local out = panel.exec("hyprctl -j workspaces | jq -r '.[].name'")
    if not out then return end
    local names = {}
    for line in out:gmatch("[^\n]+") do names[#names + 1] = line end
    mbar.publish("workspaces", names)
end

function M.init(opts)
    import()
end

function M.text(opts) return "ws" end

return M
```

On Hyprland you can trigger `import()` from its event socket with a
`panel.watch` helper (e.g. `socat -U - UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/...`),
or simply keep `M.tick_ms()` at a few seconds as a fallback. On Sway,
`swaymsg -t subscribe -m '["workspace"]'` works well as a watch command.

### Consumer module

```lua
-- workspace_list.lua: render the list published by workspaces.lua
local M = {}
local names = {}

function M.init(opts)
    mbar.subscribe("workspaces", function(topic, payload)
        names = payload or {}
    end)
end

function M.text(opts)
    return #names > 0 and table.concat(names, " ") or "no workspaces"
end

function M.tick_ms() return 500 end

return M
```

Built-in topics work the same way: `mbar.subscribe("monitors", fn)` is called
whenever monitor/tag state changes, and `mbar.publish("monitors")` notifies
subscribers (bars repaint), although it does not replace the monitor/tag data
itself. To prototype a whole compositor protocol in Lua, publish a custom topic
from one module and have custom widgets subscribe to it (see
[Backends](Backends.md)).

## Bundled Lua widgets

Bundled in `modules/` (installed to `/usr/share/mbar/modules/`). Every module
has its own reference page:

| Module | Page | Shows |
|---|---|---|
| `audio.lua` | [Lua-audio.md](Lua-audio.md) | default output sink volume/mute and sink picker via `pactl`; scroll ±5%, `pactl subscribe` watch |
| `audio_mic.lua` | [Lua-audio_mic.md](Lua-audio_mic.md) | default microphone volume/mute and source picker via `pactl`; scroll ±5%, `pactl subscribe` watch |
| `clock_extra.lua` | [Lua-clock_extra.md](Lua-clock_extra.md) | date + time with seconds; click toggles 12h/24h |
| `cpu_temp.lua` | [Lua-cpu_temp.md](Lua-cpu_temp.md) | hottest hwmon CPU temperature (or one `path`); sensor list drop-down |
| `hello.lua` | [Lua-hello.md](Lua-hello.md) | minimal text widget; click rotates a greeting; two-line drop-down |
| `launcher.lua` | [Lua-launcher.md](Lua-launcher.md) | application launcher: `cmd` > `launcher` + `launcher_args` > `rofi`, favorites drop-down |
| `layout.lua` | [Lua-layout.md](Lua-layout.md) | per-tag MangoWM layout switcher: shows the active tag layout, click/scroll cycles `setlayout`, drop-down picks any layout; `mmsg watch all-monitors` watch |
| `mpris.lua` | [Lua-mpris.md](Lua-mpris.md) | MPRIS media widget via `playerctl` or `gdbus`; play/pause, next/previous scroll, player switching, `playerctl -F status` watch |
| `network.lua` | [Lua-network.md](Lua-network.md) | NetworkManager status + connection/wifi picker via `nmcli`; `nmcli monitor` watch |
| `pomodoro.lua` | [Lua-pomodoro.md](Lua-pomodoro.md) | 25/5 pomodoro timer; click starts/pauses; timestamp-based countdown |
| `power.lua` | [Lua-power.md](Lua-power.md) | Lock / Log out / Suspend / Reboot / Shutdown menu, optional battery % |
| `quickmenu.lua` | [Lua-quickmenu.md](Lua-quickmenu.md) | drop-down-only widget with a keybinding cheatsheet |

### What changed in 0.8.0

- Each widget module is now loaded with `luaL_loadfile` into its **own
  environment table** (`{ __index = _G, panel = ..., mbar = ... }`); each
  `panel.*`/`mbar.*` function is bound to the calling widget's context through a
  closure upvalue. Module lookup adds `<name>/init.lua`; the entry module is no
  longer loaded with `require()`, and the old global widget context is gone.
- New scriptable StateBus from Lua: `mbar.subscribe(topic, fn)` and
  `mbar.publish(topic, payload)` — see
  [State bus from Lua](#state-bus-from-lua-mbarsubscribe--mbaspublish).
- The drop-down row limit (32) is gone: `lines` and `items` share one dynamic
  row vector. Row text is still truncated to 128 bytes (`LUA_DROPDOWN_LINE`).
- `exec_async` output is accumulated in a heap `ByteBuf` instead of a fixed
  inline buffer, still capped at 64 KiB (`LUA_EXEC_MAX`); the per-widget pending
  job limit is dynamic.
- Monitor/client arrays and config widget type/options are dynamic (no fixed
  caps); Lua `panel.watch` lines still use a 512-byte buffer (`LUA_WATCH_BUF`),
  and watches/`exec_async` children reset their signal mask before `exec`.
- SIGHUP rebuilds every widget in a fresh environment through the same
  reactor-based reload path; watch/exec children of the old widget are stopped.
- Pointer wheel direction is normalized in `bar_axis()`: Wayland sends positive
  axis values for scrolling down, and the bar passes `bar_scroll_delta()` so the
  documented contract (`delta > 0` = up, `delta < 0` = down) holds for every
  widget and Lua module.

### What changed in 0.7.0

- `M.text(opts)` may return `{ text=..., fg=..., bg=... }` for dynamic colours
  and a rounded background pill (`bg_radius`, `bg_margin_x`, `bg_margin_y`).
- Module errors are logged and retried with exponential backoff (1 s → 30 s);
  the module is reloaded from disk on retry and shows `!<name>` meanwhile.
- `SIGHUP` reloads config and Lua modules without restarting mbar.
- Watch/`exec_async` limits are dynamic, as are the widget registry, bar
  widget lists and polled file descriptors.

### What changed in 0.6.1

- `audio.lua` / `audio_mic.lua`: **scroll up/down** raises/lowers the default
  sink/source volume by 5% and registers a `pactl subscribe` watch.
- `network.lua`: registers an `nmcli monitor` watch; the bar updates as soon as
  NetworkManager reports a change. The polling tick stays as fallback.
- `mpris.lua`: registers a `playerctl -F status` watch, shows the **best
  active player** with several players on the bus (the preferred `player`, or
  the player last chosen from the drop-down, wins when Playing; otherwise the
  first Playing, then the first Paused player) and scrolls to next/previous
  track.
- `launcher.lua`: command precedence is `cmd` > `launcher` (plus optional
  `launcher_args`) > `rofi -show drun`; `launcher = "tablonch"` is the typical
  setup. The drop-down's "All applications" row uses the same precedence.
- `hello.lua`: its drop-down now returns two informational lines (`hello`,
  `click to cycle`); left click cycles, right click opens the drop-down.
- `pomodoro.lua`: the countdown is derived from `panel.now()` timestamps
  instead of counting `text()` calls, so it keeps correct time regardless of
  the refresh rate.

Interactive drop-down example (from `audio.lua`):

```lua
local function set_vol(delta)
    return function()
        panel.exec("pactl set-sink-volume @DEFAULT_SINK@ " .. delta)
    end
end

function M.dropdown()
    return {
        width = 260,
        title = "Volume",
        items = {
            { label = "Volume +5%", callback = set_vol("+5%") },
            { label = "Volume -5%", callback = set_vol("-5%") },
            { sep = true },
            { label = "Mute / Unmute", callback = function() panel.exec("pactl set-sink-mute @DEFAULT_SINK@ toggle") end },
        },
    }
end
```

Note: `pactl` (PulseAudio/PipeWire) must be installed for `audio*` modules; they
show `label` (default `no pactl`) while no server is reachable. `network.lua`
needs `nmcli` (NetworkManager) and shows `no nmcli` otherwise. `mpris.lua` uses
`playerctl` when available and otherwise `gdbus` (glib2) plus a session bus
with MPRIS players. `launcher.lua` runs `rofi -show drun` by default (override
with `cmd` or `launcher`/`launcher_args`) and uses `gtk-launch` for bare
desktop ids in `favorites`. `power.lua` calls `loginctl` and `systemctl` by
default (override with `cmd_*`). With `show_icon = true` the audio modules
return `volume` / `mute` and `mic` / `mic_mute`, `network.lua` returns `wifi` /
`ethernet` / `offline`, and `mpris.lua` / `launcher.lua` / `power.lua` return
`play` / `pause`, `launcher` and `power` from the bundled default icon set.
Override them with `icon_wifi` / `icon_ethernet` / `icon_offline` (network),
`icon` / `icon_mute` (audio) or `icon` / `icon_play` / `icon_pause` (mpris),
point `[general] icons-path` at your own icons folder, or set
`show_icon = false` for text only:

```toml
[general]
icons-path = "~/.config/mbar/icons"

[widget.lua.network]
show_icon = true
hover_bg = "#ffffff1a"     # drop-down row hover fill (default)

[widget.lua.audio]
show_icon = true

[widget.lua.mpris]
show_icon = true

[widget.lua.launcher]
launcher = "tablonch"
launcher_args = "--drun"
favorites = "firefox, org.gnome.Nautilus"

[widget.lua.power]
show_battery = true
```

Minimal example:

```lua
local M = {}
function M.text(opts) return opts.label or "hello" end
function M.icon(opts) return "caffeine" end   -- icon file from icons-path
function M.tick_ms() return 1000 end
function M.click(button, x, y, opts)
    if button ~= panel.BTN_LEFT then return false end
    panel.log("hello clicked")
    return true
end
return M
```

Debug: module errors are logged as
`[lua] widget '<name>': <phase>: <error>` (stderr and the `--log` file) and
retried with [exponential backoff](#error-recovery-and-reloading).
