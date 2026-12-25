# audio.lua

Default output sink volume, mute and sink picker built on `pactl` (PulseAudio
or PipeWire's pulse compatibility layer). Implemented as a thin wrapper around
the shared `modules/_pactl.lua` factory, refreshing asynchronously on
`pactl subscribe` events with a 30 s fallback tick.

## Options

See [Widget-Options](Widget-Options.md#audio) for the full list of options,
defaults and shared host options.

## Display

`vol NN%` — or `vol NN% muted` while the default sink is muted. When `pactl`
is missing or reports no volume the widget shows `label` (default `no pactl`).

With `show_icon = true` (parsed via `opt_bool()`, so `show_icon = false`
disables the icon cleanly):

- unmuted (or `pactl` unavailable): `icon` → `volume`
- muted: `icon_mute` → `icon` → `mute`

`M.text()` and `M.icon()` read cached state without blocking on subprocesses.
Fallback tick interval is 30 s (`30000` ms).

## Interactions

- **Scroll up / down** — raise/lower the default sink volume by 5% (or `step`%,
  default `5`: `pactl set-sink-volume @DEFAULT_SINK@ +5%` / `-5%`) asynchronously.
- **Middle click** — toggle mute on `@DEFAULT_SINK@`
  (`pactl set-sink-mute @DEFAULT_SINK@ toggle`) asynchronously.
- **Left / right click** — returns `false`; the bar toggles the drop-down.

## Dropdown

Width 320, title `Audio — <default sink>`. Rows:

1. `Volume +5%`, `Volume -5%` (uses `step` when configured)
2. `Mute` / `Unmute` (toggles the default sink)
3. separator
4. one row per `pactl list short sinks`; the default sink is prefixed `* ` and
   clicking a row makes it the default (`pactl set-default-sink`)

## Event-driven updates

`M.init()` registers `panel.watch("pactl subscribe", ...)` and starts an
initial async refresh via `panel.exec_async`. Relevant `sink` and `server`
events trigger coalesced async refreshes (avoiding overlapping `pactl` forks).
Because `panel.watch()` deduplicates identical commands, `lua:audio`,
`lua:audio_mic` and multi-monitor bars share a single `pactl subscribe`
subprocess. The 30 s `tick_ms` poll stays as a fallback when `panel.watch` is
unavailable.

## Example

```toml
[bar-1]
right = ["lua:audio", "clock"]

[widget.lua.audio]
show_icon = true
```

## Requirements

- `pactl` (PulseAudio, or PipeWire with `pipewire-pulse`).
- A default output sink that resolves `@DEFAULT_SINK@`.
