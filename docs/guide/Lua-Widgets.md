# Lua Widgets

Any bar entry of the form `"lua:<name>"` creates a widget implemented in Lua.
mbar keeps one shared Lua state (5.3 preferred, falling back to the system
`lua` package) for all Lua widgets.

```toml
[bar-1]
right = ["clock", "lua:cpu_temp", "lua:hello"]

[lua]
dir = "~/.config/mbar/widgets"     # default (XDG config dir is honoured)
hot_reload = true                  # default: inotify targeted reload on edit

[widget.lua.cpu_temp]              # options for "lua:cpu_temp"
label = "CPU"
```

Module lookup: dashes `-` in `<name>` are converted to underscores `_` to form
`<modname>`, and mbar searches for `<dir>/<modname>.lua` or
`<dir>/<modname>/init.lua` in the configured `[lua] dir`, then
`/usr/share/mbar/modules/` (the bundled examples), then `./modules/` (running
from a source checkout). Modules are **not** loaded with `require()`: mbar
reads the module file with `luaL_loadfile` and gives the chunk its own
environment table (`{ __index = _G, panel = <bound panel>, mbar = <bound mbar> }`)
as `_ENV`. That is what makes two `lua:<name>` widgets independent: each widget
has its own module table, options and `panel`/`mbar` functions bound to the
calling widget's context. Helper modules may still be pulled in with
`require()`; they run in the global environment (`_G`), so any helper calling
widget-bound host APIs (`panel.watch`, `panel.exec_async`, `mbar.subscribe`)
must be passed the widget's `panel`/`mbar` table explicitly (see
[Bundled helper modules](#bundled-helper-modules)).

The options section for `lua:<name>` is `[widget.lua.<name>]` (the colon becomes
a dot because TOML section names cannot contain `:`); every key/value in it is
passed to the module as the `opts` table. All TOML values in `opts` are passed
as **Lua strings**: TOML `false` arrives as `"false"` (which is truthy in Lua),
and numbers arrive as strings that require `tonumber()`. Bundled modules parse
boolean and numeric options with `_util.lua`'s `opt_bool()` and `opt_num()`
helpers. The host also reads shared options
(`padding`, `fg`, `bg`, `icon_size`, `spacing`, `bg_radius`, `bg_margin_x`/`y`,
`hover_bg`, `markup`, `opacity`, `bg_opacity`, `dropdown_opacity`, `dropdown_bg_opacity`)
— defaults and ranges are in
[Widget-Options](Widget-Options.md#bundled-lua-widgets). Clickable drop-down
rows (`{ label = ..., callback = ... }`) are highlighted while the pointer is
over them; informational rows and separators are not.

## Module contract

```lua
local M = {}

function M.init(opts) end                 -- optional, once at creation
function M.text(opts) return "..." end    -- REQUIRED: bar text (string or table)
function M.icon(opts) return nil end      -- optional: icon file name from icons-path
function M.tooltip(opts) return nil end   -- optional: bar hover tooltip (string or table)
function M.tick_ms() return 1000 end      -- optional: <= 0 disables polling; else 100..60000
function M.click(button, x, y, opts) end  -- optional: true = handled/redraw
function M.scroll(delta, opts) end        -- optional
function M.dropdown(opts) end             -- optional: drop-down contents
function M.dropdown_tick(opts) return 0 end -- optional: ms until open refresh; <=0 off
return M
```

- `text(opts)` is required and is called on every tick and on creation. It may
  return a string or a table `{ text = "...", fg = "...", bg = "...",
  markup = true, progress = ..., sparkline = { ... }, controls = { ... } }`
  for per-state styling, Pango markup, inline meters/sparklines and inline
  controls (see [Dynamic text styling](#dynamic-text-styling)).
- `icon(opts)` is refreshed together with the text; return an icon name from
  `[general] icons-path` (see
  [Configuration](Configuration.md#icon-files-icons-path)) and it is drawn
  before the text at `icon_size`. Monochrome files are tinted with the widget's
  `fg`; return `nil`/`""` for text only.
- `tooltip(opts)` is called when the pointer rests over the widget for
  `[general] tooltip_delay_ms` (default 400 ms; `0` disables tooltips). Return
  `nil`/`""` for no tooltip, a plain string, or `{ text = "...", markup = true }`
  for opt-in Pango markup (inherits `[widget.lua.<name>] markup` when omitted).
  Errors in `M.tooltip()` are logged without disabling the widget.
- `tick_ms()` defaults to 1000 ms. Returning `<= 0` disables periodic polling
  (`0`, useful for purely event-driven widgets); positive values are clamped to
  `100..60000`.
- `scroll(delta, opts)` receives wheel events over the widget (`delta > 0` = up,
  `delta < 0` = down); the module decides the step.
- If `click` returns `true`, mbar redraws the widget. If a module defines
  `dropdown()` and `click` returns nothing/false, clicking the widget toggles
  its drop-down (like the built-in clock).
- A module error shows a `!<name>` placeholder and retries with exponential
  backoff; see [Error recovery and reloading](#error-recovery-and-reloading).

> **Performance best practices:** Never call blocking `panel.exec()` inside
> `M.text()`, `M.icon()`, or `M.dropdown()` — it stalls the single-threaded
> Wayland event loop for the entire panel. Instead, read cached module state
> in `M.text()` / `M.dropdown()` and refresh it asynchronously via
> `panel.exec_async()` driven by `panel.watch()` (or direct `io.open()` for
> local `sysfs` files, caching discovered paths in `M.init()`).

### Drop-down contents

`dropdown(opts)` returns `nil` or a table. `width` (px) is required for any
drop-down; `title` is optional; `height` overrides the computed height.

```lua
return {
    width = 320,
    title = "Mixer",
    items = {
        { type = "card", title = "Master", items = {
            { label = "Speaker", value_text = "42%", callback = ... },
        } },
    },
}
```

**Legacy forms** still work:

- informational only: `{ width = 240, lines = { "line 1", "line 2" } }` — drawn
  but not clickable;
- flat interactive items: `{ width = 260, items = { { label = "...",
  callback = ... }, { sep = true } } }` — with no cards present, all rows are
  wrapped in one implicit card.

**Cards.** Entries with `type = "card"` (or `"group"`) create a floating card
with an optional `title`, containing nested `items`. A `type = "header"` entry
is a section heading inside a card (`label`, or `title`); `{ sep = true }` or
`type = "sep"` draws a divider. Cards are laid out as a vertical stack of
rounded boxes; long drop-downs scroll with the wheel, and a scrollbar appears
when content exceeds the view. Do not mix top-level cards and bare rows.

**Card items.**

- **Rows** (default, or `type = "row"`): `label`, `icon` (named icon from
  `icons-path`, 16 px, tinted with the label), `value_text` (right-aligned
  secondary text), `markup` (bool, default `false`; enables Pango markup on
  `label` and `value_text`), `active` (accent colour), `muted` (dimmed, e.g.
  muted audio), `danger` (danger colour; an active danger row also gets the
  danger background), `disabled` (dimmed, non-clickable) and `callback(opts)`.
- **Sliders** (`type = "slider"`): `label`, `min` (default `0`), `max` (default
  `100`; if `max <= min` it becomes `min + 100`), clamped `value`, optional
  numeric `mark` (tick line; defaults to `max`), `warn_above` (render the value
  in `@warn` when above `mark`), `value_text` (automatic `NN%` when omitted and
  the range is 0–100 or 0–150), and `disabled`. `icon` is used for a mute
  button when `on_mute` is set (otherwise as a leading icon), `muted` dims
  it; `action_label` / `action_callback` add a right-side button (also
  `action_active`). `on_change(value, opts)` fires while dragging (throttled to
  50 ms); `on_commit(value, opts)` (or `callback` as a fallback) fires once on
  release. `on_mute(opts)` and `action_callback(opts)` run on their buttons.
  Dragging temporarily overrides `value` with the pointer position, and mbar
  refreshes the drop-down when the callback returns.
- **Images** (`type = "image"`): `path` or `url` (local file or remote
  http/https via the art cache), `fallback_icon` (or `icon`) shown when the
  image cannot load, `title` (or `label`), `subtitle`, `size` (default `56`,
  clamped to `32..96`), `disabled` and `callback(opts)` (the image tile is
  clickable).
- **Action rows** (`type = "action_row"`): `buttons = { { label, icon, active,
  danger, disabled, callback } , ... }` up to 8 buttons sharing the row width;
  `active` uses the selected style, `danger` the danger style, and `icon` is
  drawn at 16 px beside the label.
- **Sparklines** (`type = "sparkline"`): `values` (1-indexed numeric array, up
  to 64 samples), optional `label` and right-aligned `value_text` (support
  `markup = true`), `color` (default `"@accent"`), `height` (px, default `36`,
  clamped `18..96`), and optional `min` / `max` range bounds (auto-scaled when
  omitted or `max <= min`).

Tapping a row, image or button runs its callback with `opts`; mbar then
refreshes the bar text and the open drop-down and redraws. Interactive Lua
drop-downs also support keyboard navigation: `Up`/`Down`/`j`/`k`/`Tab`/
`Shift+Tab` move focus across rows, sliders, images and action rows,
`Enter`/`Space` activate the focused item (or toggle mute / run the action
button on a slider), `Left`/`Right` adjust a focused slider or cycle buttons in
an `action_row`, `m` toggles mute on a focused slider, and `Esc` closes the
popup. A slider callback error is logged without disabling the widget; a failing
`on_commit` follows the module error/backoff path. Labels, titles and subtitles
are truncated to 128 bytes.

### Drop-down refresh tick

If a module defines `M.dropdown_tick(opts)`, mbar calls it while its drop-down
is open. Return the milliseconds until the next refresh (`50..60000`; values
outside the range are clamped) or `<= 0` to stop; no return value defaults to
1000 ms. Each refresh re-runs `M.text()` and `M.dropdown()` and redraws, and
pauses while a slider is being dragged. A missing `dropdown_tick` disables the
timer; an error is logged and retried after 1000 ms. `mpris.lua` uses it to
advance the seek position once a second while playing.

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

- `text` (string; optional if `progress` or `sparkline` is provided) is the bar
  text; `fg` and `bg` are optional colours validated with the config colour
  parser (invalid values are ignored).
- `fg` overrides the widget `fg` for the text and its icon; `bg` fills a rounded
  pill behind the whole widget.
- Pill geometry uses `bg_radius`, `bg_margin_x` and `bg_margin_y` (see
  [Widget-Options](Widget-Options.md#bundled-lua-widgets)).
- Returning a string keeps the default styling. `fg`/`bg`, `progress`,
  `sparkline` and `controls` are reset on every call, so returning a string
  clears any dynamic styling or inline visuals.

### Opt-in Pango markup

Pango markup (`<b>`, `<i>`, `<span foreground="...">`, etc.) is **off by
default** so plain text containing `<` or `&` never breaks rendering. Enable it
per return value or per widget:

- Set `[widget.lua.<name>] markup = true` to enable markup by default for that
  widget's bar text and `M.tooltip()` strings.
- Pass `markup = true` (or `markup = false` to override the widget option) in
  the table returned by `M.text()`, `M.tooltip()`, or individual `M.dropdown()`
  rows / sparkline items.

All markup strings are validated with `pango_parse_markup()` before rendering;
invalid XML safely falls back to plain text instead of failing or logging Pango
criticals.

### Inline progress bars and sparklines

The `M.text()` return table can include an inline progress bar and/or a
sparkline drawn beside the label:

```lua
return {
    text = "CPU 42%",
    markup = true,
    progress = 0.42,           -- 0..1 (clamped)
    progress_width = 48,       -- px (12..160, default 44)
    progress_color = "@accent",
    sparkline = { 12, 24, 38, 42 }, -- up to 64 numeric samples
    sparkline_width = 48,      -- px (16..180, default 48)
    sparkline_color = "@accent",
    sparkline_min = 0,         -- optional fixed lower bound (requires sparkline_max > sparkline_min)
    sparkline_max = 100,       -- optional fixed upper bound
}
```

- `progress` (`0..1`, clamped) draws a horizontal bar meter; `progress_width`
  (default `44`, clamped `12..160`) and `progress_color` customise its width
  and fill colour.
- `sparkline` (1-indexed numeric array, up to 64 samples) draws a mini area/line
  sparkline; `sparkline_width` (default `48`, clamped `16..180`),
  `sparkline_color`, and optional `sparkline_min` / `sparkline_max` control its
  appearance (auto-scaled when bounds are omitted or `sparkline_max <= sparkline_min`).

### Inline bar controls

The same returned table may carry clickable controls butted against the label:

```lua
return {
    text = "Title — Artist",
    controls = {
        { label = "‹", side = "left", callback = function() prev() end },
        { label = "›", side = "right", callback = function() next() end },
    },
}
```

- Each entry takes `label` and/or `icon` (a named icon from `icons-path`,
  drawn at `icon_size`), `side = "left"` (default) or `"right"`, and
  `callback(opts)`. Up to 8 controls are kept; entries with neither label nor
  icon are dropped.
- Controls render only on horizontal bars. A left click inside a control's
  padded hit area runs its callback and consumes the click, so it does not
  open the drop-down; other clicks still reach `M.click`.
- The `controls` list is rebuilt from every `M.text()` call (like `fg`/`bg`), so
  return it on each call or it disappears.

## Error recovery and reloading

- If module loading or `M.init`, `M.tick_ms`, `M.text`, `M.click`, `M.scroll`,
  a bar-control callback, or a drop-down row/image/button/`on_mute`/
  `action_callback`/`on_commit` callback raises an error, mbar logs
  `[lua] widget '<name>': <phase>: <error>` and shows a `!<name>` placeholder
  instead of the bar text. Errors in `M.icon`, `M.dropdown`, `M.dropdown_tick`
  and slider `on_change` are logged via `lw_log()` without disabling the
  widget.
- The widget is retried with an exponential backoff: 1 s, 2 s, 4 s, 8 s, 16 s,
  then every 30 s. Each retry drops the module table and its per-widget
  environment, stops its watches and `exec_async` jobs, clears the drop-down
  state, reloads the module file from disk into a fresh environment and runs
  `init`/`text` again. Fix the file and the widget recovers on the next retry
  without restarting mbar.
- A successful `text()` call clears the error state and restores the normal
  `tick_ms` refresh.
- **Targeted `inotify` hot-reload (`[lua] hot_reload = true`, default):** mbar
  watches the configured Lua module directory via `inotify` (150 ms debounce).
  Saving `<name>.lua` reloads only live `lua:<name>` widgets in place (closing
  their old watches/async jobs, clearing `package.loaded`, running `M.init()`
  and refreshing any open drop-down); saving a shared helper (`_*.lua`) reloads
  all Lua widgets. Set `[lua] hot_reload = false` to disable automatic watching.
- **CLI control (`mbar --ctl`):** trigger a targeted Lua reload at any time
  with `mbar --ctl reload-lua [name]` (omit `name` to reload all Lua widgets),
  or push a topic/payload into Lua StateBus subscribers with
  `mbar --ctl publish <topic> [payload]` (see
  [Runtime control](Configuration.md#runtime-control-mbar---ctl)).
- `SIGHUP` (or `mbar --ctl reload`) reloads the configuration and all Lua
  modules in place (bars are rebuilt; compositor state, tray, notifications and
  wallpaper stay alive) — see
  [Configuration](Configuration.md#reloading-sighup). The same reload repairs
  modules that failed to load at startup.

## panel table

| Call | Description |
|---|---|
| `panel.dispatch(cmd)` | run a MangoWM IPC command, e.g. `panel.dispatch("view,2")` |
| `panel.exec(cmd)` | run a shell command with `/bin/sh -c` and return its stdout (CR/LF trimmed, 64 KiB cap; `nil` on failure) |
| `panel.exec_async(cmd, callback)` | run a shell command **without blocking the bar**; `callback(stdout)` is called once when the command exits (CR/LF trimmed, 64 KiB cap; see below) |
| `panel.watch(cmd, callback)` | run a long-lived helper command and call `callback(line)` for each stdout line (see below) |
| `panel.query(cmd)` | run a MangoWM IPC query and return the JSON string (or nil) |
| `panel.monitors()` | return a 1-indexed array of MangoWM monitor snapshot tables (`name`, `is_active`, `layout_symbol`, `tags`), or `nil` when unavailable (see below) |
| `panel.active_layout([monitor_name])` | return `symbol, tag_idx, monitor_name` for `monitor_name` (or the active monitor when omitted), or `nil` when unavailable / not found |
| `panel.log(msg)` | print `lua: <msg>` to stderr |
| `panel.now()` | milliseconds from a monotonic clock |
| `panel.BTN_LEFT` / `panel.BTN_RIGHT` / `panel.BTN_MIDDLE` | Linux button codes (272/273/274) |

Each entry in `panel.monitors()` has the shape:

```lua
{
    name          = "DP-1",     -- string
    is_active     = true,       -- boolean
    layout_symbol = "T",        -- string
    tags = {
        {
            index        = 1,       -- integer
            is_active    = true,    -- boolean
            is_urgent    = false,   -- boolean
            layout       = "T",     -- string
            client_count = 2,       -- integer
        },
        -- ...
    },
}
```

`panel.active_layout([monitor_name])` selects the named monitor (or the active
monitor, falling back to the first monitor, when `monitor_name` is omitted or
`""`) and returns `symbol, tag_idx, monitor_name` — where `symbol` is the
active tag's `layout` (falling back to the monitor's `layout_symbol`, or `nil`)
and `tag_idx` is the active tag's integer index (or `nil`). Both functions read
mbar's in-memory MangoWM IPC snapshot directly without spawning a subprocess.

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
- Identical `cmd` strings are **deduplicated across widgets and monitors**:
  when multiple widgets watch the exact same `cmd` (for example `lua:audio` and
  `lua:audio_mic` both watching `"pactl subscribe"`, or the same widget across
  multiple bars), mbar runs a single OS subprocess and fans out each stdout line
  to every attached callback, refreshing each notified widget once per batch.
- There is no fixed per-widget watch limit: watch and `exec_async` storage
  grows on demand, each watch buffers partial lines in a heap-grown `ByteBuf`
  capped at **64 KiB** (`LUA_WATCH_MAX`), and the main loop sizes its polling
  fd array from active children. It returns `true` when the helper was started
  (or attached to an existing shared watch), `nil` on failure.
- After the child exits, the watch is respawned lazily **2 seconds later** by
  the main loop (a failed respawn is retried 2 s later).
- Callback errors are logged and do not stop the watch or fan-out to other
  subscribers. When a widget is destroyed, its subscriptions are detached; once
  the last subscriber leaves a shared watch, `SIGTERM` is sent to the child's
  process group and the pipe is closed.
- The `tick_ms` polling timer is unchanged and stays as the **fallback** (e.g.
  when the helper command is missing or does not support streaming). Watch
  pipes are polled alongside the Wayland/D-Bus fds in the main loop.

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

- The callback runs from the main loop in the widget's bound environment (the
  same context as `panel.watch` callbacks) and receives only `stdout` as its
  single argument (not `opts`); `M.text()` is refreshed and the bar is redrawn
  right after it. An error in the callback is logged and does not disable the
  module.
- It may only be called from module code (like `panel.watch`).
- The number of pending `exec_async` jobs is not capped. Each job accumulates
  stdout on the heap in a `ByteBuf` that starts small and doubles as needed, up
  to the 64 KiB `LUA_EXEC_MAX` cap.
- If the command writes more than 64 KiB, the job is finished (and the child
  terminated) with the first 64 KiB as the callback argument, so a noisy
  command cannot stall the loop.
- The pipe is non-blocking and polled alongside the Wayland/D-Bus/watch fds in
  the main loop; pending jobs are killed and their callbacks dropped when the
  widget is destroyed.

## State bus from Lua (`mbar.subscribe` / `mbar.publish`)

Lua modules can take part in the same state fan-out that drives the C widgets.
The `mbar` table is bound to the calling widget's context, just like `panel`:

| Call | Description |
|---|---|
| `mbar.subscribe(topic, fn)` | call `fn(topic, payload)` when `topic` fires; returns `true`, or `nil` when there is no widget context / out of memory |
| `mbar.publish(topic, payload)` | publish an event; returns `true` when a built-in topic was also published on the C StateBus, else `false` |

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
- Publishing a **built-in** topic name also publishes on the C StateBus, so bars
  and C widgets subscribed to that topic are notified and repaint (a
  `publishing_lua` guard prevents the C event from being bounced back to Lua a
  second time). The publish carries no state records: built-in widgets keep
  drawing the monitor/client data they already have. Publishing a **custom**
  name only reaches Lua subscribers of that name.
- Subscriptions are per widget and dynamic (no fixed count). They disappear
  when the widget is destroyed or reloaded; there is no unsubscribe call —
  create/restart the module or keep the callback small.
- After invoking a widget's matching subscriber callbacks, mbar immediately
  calls `M.text()` and redraws the bar when anything changed, so purely
  event-driven consumers (such as `layout.lua`) can return `0` from
  `M.tick_ms()`.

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
or keep `M.tick_ms()` at a few seconds as a fallback. On Sway,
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

function M.tick_ms() return 0 end

return M
```

Built-in topics work the same way: `mbar.subscribe("monitors", fn)` is called
whenever monitor/tag state changes, and `mbar.publish("monitors")` notifies
subscribers (bars repaint), although it does not replace the monitor/tag data
itself. To prototype a whole compositor protocol in Lua, publish a custom topic
from one module and have custom widgets subscribe to it (see
[Backends](Backends.md) and the full five-widget walkthrough in
[Custom IPC as Lua Widgets](Custom-IPC-Lua.md)).

## Minimal custom widget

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

## Bundled Lua widgets

The bundled modules live in `modules/` and install to
`/usr/share/mbar/modules/`. Behaviour, interactions, drop-downs and
requirements are summarized in
[Bundled Lua Widgets](Bundled-Lua-Widgets.md) (and
[Custom IPC (Lua)](Custom-IPC-Lua.md) for the `ipc_*` widgets); every option
is listed in [Widget-Options](Widget-Options.md#bundled-lua-widgets).

### Bundled helper modules

Three underscore-prefixed helper modules also ship in `modules/` (and install to
`/usr/share/mbar/modules/`) for reuse via `require()`:

- `modules/_util.lua` — shared utilities: shell quoting (`shq`), whitespace
  trimming (`trim`), stringified TOML option coercion (`opt_bool`, `opt_num`),
  UTF-8-safe truncation (`truncate_utf8`), subprocess helpers (`exec`,
  `exec_async`, `exec_detached`), and coalesced async state tracking
  (`make_async_state`).
- `modules/_pactl.lua` — parameterized PulseAudio/PipeWire `pactl` widget
  factory shared by `audio.lua` and `audio_mic.lua`.
- `modules/_ipc.lua` — compositor detection (`resolve_backend`), shared
  watch/refresh poller (`make_poller`), Lua quoting, watch command definitions,
  and CSV/tag-mask helpers shared by the bundled multi-compositor custom-IPC
  widgets (`ipc_workspaces.lua`, `ipc_taskbar.lua`, `ipc_layout.lua`,
  `ipc_keyboard.lua`; see [Custom IPC (Lua)](Custom-IPC-Lua.md)).

Because modules loaded with `require()` execute in the global environment (`_G`)
rather than a widget's per-module `_ENV`, pass the widget's bound `panel` (or
`mbar`) table explicitly whenever a helper invokes context-bound APIs such as
`panel.watch()`, `panel.exec_async()` or `mbar.subscribe()` (for example
`U.exec_async(panel, cmd, cb)` or a `function() return panel end` getter as in
`_pactl.lua`).
