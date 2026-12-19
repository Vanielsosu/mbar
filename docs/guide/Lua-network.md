# network.lua

NetworkManager status and connection picker built on `nmcli`
(NetworkManager). Refreshes on `nmcli monitor` events.


## Options

All options, defaults and shared host options are listed in
[Widget-Options](Widget-Options.md#network).

## Display

One status for the primary connection. Ethernet is preferred over wifi and the
first device whose state starts with `connected` wins:

- wifi: `<SSID> <signal>%` (e.g. `HomeNet 72%`); if the in-use network cannot
  be found, the connection name (else device name) is used
- ethernet / other: connection name, else device name
- nothing connected: `offline`
- `nmcli` missing or failing: `label` (default `no nmcli`)

Truncated to `max_chars` (default 24). Tick interval 2000 ms. Icon (
`show_icon = true`): `icon_wifi`, `icon_ethernet` or `icon_offline`, then the
single `icon` override, then the built-in names; none when `nmcli` is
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
