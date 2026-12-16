# network.lua

NetworkManager status and connection picker built on `nmcli`
(NetworkManager). Refreshes on `nmcli monitor` events.

## Configuration

```toml
[bar-1]
right = ["clock", "lua:network"]

[widget.lua.network]
show_icon = true
icon_wifi = "wifi"
icon_ethernet = "ethernet"
icon_offline = "offline"
# icon = ""                # optional single override for all states
label = "no nmcli"         # shown when nmcli is missing or fails
max_chars = 24
max_profiles = 6           # saved (inactive) connections in the drop-down
max_wifi = 8               # nearby wifi networks in the drop-down
icon_size = 16
spacing = 4
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `label` | `"no nmcli"` | text when `nmcli` is unavailable or returns nothing |
| `max_chars` | `24` | truncate the bar text (UTF-8 safe) |
| `show_icon` | `false` | draw a state icon |
| `icon_wifi` / `icon_ethernet` / `icon_offline` | `"wifi"` / `"ethernet"` / `"offline"` | icons for wifi / wired / offline |
| `icon` | — | single icon override for all states |
| `max_profiles` | `6` | maximum inactive saved connections shown |
| `max_wifi` | `8` | maximum nearby wifi networks shown |

Host options used here: `padding` (10), `fg` (`#d4d4d4`), `icon_size` (16,
clamped 8..64), `spacing` (4) and `hover_bg` (`#ffffff1a`, clickable row hover
fill in the drop-down).

Icon precedence: `icon_wifi` / `icon_ethernet` / `icon_offline`, then `icon`,
then the built-in name.

## Display

One status for the primary connection. Ethernet is preferred over wifi and the
first device whose state starts with `connected` wins:

- wifi: `<SSID> <signal>%` (e.g. `HomeNet 72%`); if the in-use network cannot
  be found, the connection name (else device name) is used
- ethernet / other: connection name, else device name
- nothing connected: `offline`
- `nmcli` missing or failing: `label` (default `no nmcli`)

Truncated to `max_chars` (default 24). Tick interval 2000 ms. Icon: `wifi`,
`ethernet` or `offline`; none when `show_icon` is false or `nmcli` is
unavailable.

## Interactions

The module has no `M.click()` or `M.scroll()`: clicking toggles the drop-down.

## Dropdown

Width 340, title `Network — <short status>`. Rows in order:

1. `Disconnect <name>` for every active connection (loopback is skipped)
2. `Connect <name>` for up to `max_profiles` saved but inactive profiles
3. separator
4. up to `max_wifi` nearby wifi networks: `* <ssid>  <signal>%  <security>`
   (`* ` marks the in-use network; signal omitted when 0, security omitted when
   open). Clicking an in-use network disconnects it; any other connects
   (`nmcli device wifi connect`; a secured network without a saved secret just
   fails quietly)
5. separator
6. `Wi-Fi: off` / `Wi-Fi: on` radio toggle
7. `Open network settings` (starts `nm-connection-editor` when installed)

With no usable devices the menu shows `nmcli not available` and
`Install NetworkManager`.

## Event-driven updates

`M.init()` registers `panel.watch("nmcli monitor", ...)`; each event line
triggers a host refresh. The 2000 ms `tick_ms` poll stays as a fallback.

## Requirements

- `nmcli` from NetworkManager.
- `nm-connection-editor` for the settings row (optional).

