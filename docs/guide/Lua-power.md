# power.lua

Power/session menu: Lock, Log out, Suspend, Reboot and Shutdown. Optionally
shows the battery percentage in the bar.

## Configuration

```toml
[bar-1]
right = ["clock", "lua:power"]

[widget.lua.power]
show_battery = true
label = "power"
max_chars = 16
show_icon = true
icon = "power"
title = "Session"
# cmd_lock = "loginctl lock-session"
# cmd_logout = 'loginctl terminate-session "$XDG_SESSION_ID"'
# cmd_suspend = "systemctl suspend"
# cmd_reboot = "systemctl reboot"
# cmd_shutdown = "systemctl poweroff"
icon_size = 16
spacing = 4
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `show_battery` | `false` | show `<n>%` from the battery when readable |
| `label` | `"power"` | bar text; on battery it prefixes `<n>%` |
| `max_chars` | `16` | truncate the bar text (UTF-8 safe) |
| `show_icon` | `false` | draw the power icon |
| `icon` | `"power"` | icon file name |
| `title` | `"Session"` | drop-down title |
| `cmd_lock` | `loginctl lock-session` | Lock command |
| `cmd_logout` | `loginctl terminate-session "$XDG_SESSION_ID"` | Log out command |
| `cmd_suspend` | `systemctl suspend` | Suspend command |
| `cmd_reboot` | `systemctl reboot` | Reboot command |
| `cmd_shutdown` | `systemctl poweroff` | Shutdown command |

Host options used here: `padding` (10), `fg` (`#d4d4d4`), `icon_size` (16,
clamped 8..64), `spacing` (4) and `hover_bg` (`#ffffff1a`, clickable row hover
fill in the drop-down).

## Display

- `show_battery = false`: `label` (default `power`).
- `show_battery = true` and `/sys/class/power_supply/BAT*/capacity` readable:
  `<n>%` (e.g. `82%`), or `<label> <n>%` when `label` is set.
- Battery unreadable: falls back to `label` (default `power`).

Truncated to `max_chars` (default 16). Icon `power` with `show_icon = true`.
Tick interval 5000 ms.

## Interactions

`M.click()` returns `false` for every button, so a click toggles the
drop-down. No scroll handler.

## Dropdown

Width 240, title `title` (default `Session`). Rows:

1. `Lock` — runs `cmd_lock`
2. `Log out` — runs `cmd_logout`
3. separator
4. `Suspend` — runs `cmd_suspend`
5. `Reboot` — runs `cmd_reboot`
6. `Shutdown` — runs `cmd_shutdown`

Each command runs detached (`setsid sh -c '<cmd>'`) so the bar survives the
action.

## Event-driven updates

None; polling every 5000 ms (battery percentage).

## Requirements

- `loginctl` (systemd-logind) and `systemctl` by default; override the
  `cmd_*` options for other setups.
- `/sys/class/power_supply/BAT*/capacity` for the battery readout.

