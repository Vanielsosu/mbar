# network.lua

NetworkManager status and connection picker built on `nmcli`
(NetworkManager). Refreshes asynchronously on `nmcli monitor` events with a
30 s fallback tick.

## Options

See [Widget-Options](Widget-Options.md#network) for the full list of options,
defaults and shared host options.

## Display

One status for the primary connection. Ethernet is preferred over wifi and the
first non-loopback device whose state starts with `connected` wins:

- wifi: `<SSID> <signal>%` (e.g. `HomeNet 72%`; signal omitted when 0); if the
  in-use network cannot be found, the connection name (else device name) is used
- ethernet / other: connection name, else device name
- nothing connected: `offline`
- `nmcli` missing or failing: `label` (default `no nmcli`)

Truncated to `max_chars` (default `24`, UTF-8 safe). `M.text()` and `M.icon()`
read cached state without blocking on subprocesses; fallback tick interval is
30 s (`30000` ms).

With `show_icon = true` (parsed via `opt_bool()`, so `show_icon = false`
disables the icon cleanly), icon precedence is:

- wifi: `icon_wifi` → `icon` → `wifi`
- ethernet / other: `icon_ethernet` → `icon` → `ethernet`
- offline: `icon_offline` → `icon` → `offline`
- `nmcli` unavailable: no icon

## Interactions

The module has no `M.click()` or `M.scroll()`: clicking toggles the drop-down.

## Dropdown

Width 340, title `Network — <short status>`. Rows in order:

1. `Disconnect <name>` for every active connection (loopback is skipped)
2. `Connect <name>` for up to `max_profiles` (default `6`) saved but inactive
   profiles
3. separator
4. up to `max_wifi` (default `8`) nearby wifi networks:
   `* <ssid>  <signal>%  <security>` (`* ` marks the in-use network; signal
   omitted when 0, security omitted when open). Clicking an in-use network
   disconnects it; any other connects (`nmcli device wifi connect`; a secured
   network without a saved secret just fails quietly)
5. separator
6. `Wi-Fi: off` / `Wi-Fi: on` radio toggle
7. `Open network settings` (starts `nm-connection-editor` when installed)

Connect, disconnect and radio-toggle actions run asynchronously via
`panel.exec_async` and refresh cached state on completion. With no usable
devices the menu shows `nmcli not available` and `Install NetworkManager`.

## Event-driven updates

`M.init()` registers `panel.watch("nmcli monitor", ...)` and starts an initial
async refresh via `panel.exec_async`. Each monitor event triggers a coalesced
async refresh so `M.text()` and `M.icon()` never block. Multi-monitor bars
share a single `nmcli monitor` subprocess via `panel.watch` deduplication. The
30 s (`30000` ms) `tick_ms` poll stays as a fallback.

## Example

```toml
[bar-1]
right = ["lua:network", "lua:audio", "clock"]

[widget.lua.network]
show_icon = true
max_wifi = 8
```

## Requirements

- `nmcli` from NetworkManager.
- `nm-connection-editor` for the settings row (optional).
