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
to the module as the `opts` table. Clickable drop-down rows (`{ label = ...,
callback = ... }`) are highlighted while the pointer is over them; the fill
colour is `hover_bg` in `[widget.lua.<name>]` (default `#ffffff1a`).
Informational rows and separators are not highlighted.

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
- `dropdown(opts)` returns `nil` or a table. Two forms are accepted:
  - informational: `{ width = 240, height = 90, lines = { "line 1", "line 2" } }`
    — lines are drawn but not clickable;
  - interactive: `{ width = 260, title = "Volume", items = { ... } }` where each
    entry is `{ label = "Volume +5%", callback = function(opts) ... end }`, a
    separator is `{ sep = true }`, and the optional `height` overrides the
    computed height. Tapping an item runs its `callback(opts)`; mbar then
    refreshes the drop-down and redraws the bar. The drop-down is re-fetched
    every time it is opened.
- Clicking the widget itself (outside the drop-down) still goes through
  `click()`; returning `false`/`nil` toggles the drop-down.
- A module that errors is logged once and then disabled (empty text) until
  mbar restarts; fix the module and restart mbar.

## panel table

| Call | Description |
|---|---|
| `panel.dispatch(cmd)` | run a MangoWM IPC command, e.g. `panel.dispatch("view,2")` |
| `panel.exec(cmd)` | run a shell command with `/bin/sh -c` and return its stdout (CR/LF trimmed, 64 KiB cap; `nil` on failure) |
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

Newer examples (use them as a starting point for your own audio controls):

| Module | Shows |
|---|---|
| `audio.lua` | output volume / mute; drop-down with Volume ±5%, Mute/Unmute and one row per `pactl list short sinks` (default sink marked `*`; clicking a row switches the default sink) |
| `audio_mic.lua` | the same for the default source (`pactl list short sources`, `.monitor` sources skipped) |
| `quickmenu.lua` | interactive drop-down with keybinding cheatsheet |
| `network.lua` | NetworkManager status via `nmcli`: wired/wifi/offline text with signal %, drop-down with Disconnect/Connect rows for active and saved profiles, nearby wifi networks (in-use marked `*`), a Wi-Fi radio toggle and “Open network settings” |
| `mpris.lua` | MPRIS media widget: bar text `<title> — <artist>` (truncated to `max_chars`, default 28) or `label` (default `Nothing playing`); `play` / `pause` icon with `show_icon`; left click play/pause, scroll up/down for next/previous track; drop-down with Play/Pause, Next, Previous, one `Switch to <player>` row per MPRIS bus name and Stop. Uses `playerctl` when installed, otherwise `gdbus`; options `player` (bus-name suffix override), `icon_play` / `icon_pause` / `icon`. Tick 1500 ms |
| `launcher.lua` | Application launcher: text `label` (default `apps`), `launcher` icon with `show_icon`; left click runs `cmd` (default `rofi -show drun`) detached; drop-down with “All applications” and one row per `favorites` entry (comma-separated desktop ids; entries with a space or `/` run as commands, bare names go through `gtk-launch`). Options `title` (default `Launcher`), `cmd`, `favorites`, `icon`. Tick 1000 ms |
| `power.lua` | Power/session menu: text `label` (default `power`) or `<n>%` battery with `show_battery = true` (reads `/sys/class/power_supply/BAT*/capacity`), `power` icon with `show_icon`; clicking opens a drop-down with Lock, Log out, Suspend, Reboot and Shutdown. Each action can be overridden with `cmd_lock`, `cmd_logout`, `cmd_suspend`, `cmd_reboot`, `cmd_shutdown`; title from `title` (default `Session`). Tick 5000 ms |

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
hide their text while no server is reachable. `network.lua` needs `nmcli`
(NetworkManager) and shows `no nmcli` otherwise. `mpris.lua` uses `playerctl`
when available and otherwise `gdbus` (glib2) plus a session bus with MPRIS
players. `launcher.lua` runs `rofi -show drun` by default (override `cmd`) and
uses `gtk-launch` for bare desktop ids in `favorites`. `power.lua` calls
`loginctl` and `systemctl` by default (override with `cmd_*`). With
`show_icon = true` the audio modules return `volume` / `mute` and `mic` /
`mic_mute`, `network.lua` returns `wifi` / `ethernet` / `offline`, and
`mpris.lua` / `launcher.lua` / `power.lua` return `play` / `pause`, `launcher`
and `power` from the bundled default icon set. Override them with `icon_wifi` /
`icon_ethernet` / `icon_offline` (network), `icon` / `icon_mute` (audio) or
`icon` / `icon_play` / `icon_pause` (mpris), point `[general] icons-path` at
your own icons folder, or set `show_icon = false` for text only:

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

Debug: module errors are printed to stderr as
`[lua] widget '<name>': <phase>: <error>`.
