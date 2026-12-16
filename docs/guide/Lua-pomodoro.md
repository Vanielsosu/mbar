# pomodoro.lua

Pure-Lua 25/5 pomodoro timer with no external dependencies. Remaining time is
derived from `panel.now()` monotonic timestamps, so the countdown never drifts
with the rendering rate.

## Configuration

```toml
[bar-1]
right = ["lua:pomodoro"]

[widget.lua.pomodoro]
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `padding` | `10` | horizontal padding (host option) |
| `fg` | `"#d4d4d4"` | text colour (host option) |

The module reads no options of its own; `label`, `icon`, `show_icon`,
`icon_size`, `spacing` and `hover_bg` have no effect.

## Display

- running: `pomodoro MM:SS` (counts down from `25:00`)
- paused: `pomodoro paused MM:SS`

At zero the timer switches between the 25-minute work phase and the 5-minute
break phase (logging the transition through `panel.log`) and continues with the
next phase immediately. Tick interval 1000 ms; because the state is
timestamp-based, calling `text()` more or less often does not change the
countdown.

## Interactions

- **Left click** — start/pause; toggling resets the clock anchor so paused
  time never accumulates.
- **Right click** — returns `false`; the bar opens the drop-down.

## Dropdown

Informational lines, width 200, height 60: `25:00 work` and `5:00 break`.

## Event-driven updates

None; the 1000 ms polling tick drives the countdown.

## Requirements

- None (`panel.now()` or `os.time()` when run under a bare Lua interpreter).

## Example

```toml
[bar-1]
right = ["clock", "lua:pomodoro"]

[widget.lua.pomodoro]
fg = "#83e0f2"
```
