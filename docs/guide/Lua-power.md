# power.lua

Power/session menu: Lock, Log out, Suspend, Reboot and Shutdown. Optionally
shows the battery percentage in the bar.


## Options

All options, defaults and shared host options are listed in
[Widget-Options](Widget-Options.md#power).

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
