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

Module lookup: `<dir>/<name>.lua` first, then `/usr/share/mbar/modules/` (the
bundled examples), then `./modules/` (running from a source checkout). Modules
are loaded with `require()`, so they can `require()` each other. The options
section for `lua:<name>` is `[widget.lua.<name>]` (the colon becomes a dot
because TOML section names cannot contain `:`); every key/value in it is passed
to the module as the `opts` table.

## Module contract

```lua
local M = {}

function M.init(opts) end                 -- optional, once at creation
function M.text(opts) return "..." end    -- REQUIRED: bar text
function M.tick_ms() return 1000 end      -- optional: refresh rate, 100..60000
function M.click(button, x, y, opts) end  -- optional: true = handled/redraw
function M.scroll(delta, opts) end        -- optional
function M.dropdown(opts) end             -- optional: drop-down contents
return M
```

- `text(opts)` is required and is called on every tick (and on creation).
- `tick_ms()` defaults to 1000 ms, clamped to 100..60000.
- If `click` returns `true`, mbar redraws the widget. If a module defines
  `dropdown()` **and** `click` returns nothing/false, clicking the widget
  toggles its drop-down (like the built-in clock).
- `dropdown(opts)` returns `nil` or a table:
  `{ width = 240, height = 90, lines = { "line 1", "line 2" } }`.
  Lines are informational; clicking the drop-down is handled by mbar.
- A module that errors is logged once and then disabled (empty text) until
  mbar restarts; fix the module and restart mbar.

## panel table

| Call | Description |
|---|---|
| `panel.dispatch(cmd)` | run a MangoWM IPC command, e.g. `panel.dispatch("view,2")` |
| `panel.query(cmd)` | run a MangoWM IPC query and return the JSON string (or nil) |
| `panel.log(msg)` | print `lua: <msg>` to stderr |
| `panel.now()` | milliseconds from a monotonic clock |
| `panel.BTN_LEFT` / `panel.BTN_RIGHT` / `panel.BTN_MIDDLE` | Linux button codes (272/273/274) |

## Examples

Bundled in `modules/` (installed to `/usr/share/mbar/modules/`):

| Module | Shows |
|---|---|
| `hello.lua` | minimal text widget; click rotates a greeting |
| `cpu_temp.lua` | CPU temperature from hwmon sysfs |
| `clock_extra.lua` | date + time with seconds; click toggles 12h/24h |
| `pomodoro.lua` | 25/5 pomodoro timer; click starts/pauses |
| `quickmenu.lua` | drop-down-only widget (click opens a summary) |

Minimal example:

```lua
local M = {}
function M.text(opts) return opts.label or "hello" end
function M.tick_ms() return 1000 end
function M.click(button, x, y, opts)
    if button ~= panel.BTN_LEFT then return false end
    panel.log("hello clicked")
    return true
end
return M
```

Debug: module errors are printed to stderr as
`[lua] widget '<name>': <phase>: <error>`.
