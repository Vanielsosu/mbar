# audio.lua

Default output sink volume, mute and sink picker built on `pactl` (PulseAudio
or PipeWire's pulse compatibility layer). Refreshes on `pactl subscribe`
events as well as the fallback poll.


## Options

All options, defaults and shared host options are listed in
[Widget-Options](Widget-Options.md#audio).

## Display

`vol NN%` — or `vol NN% muted` while the default sink is muted. When `pactl`
is missing or reports no volume the widget shows `label` (default `no pactl`).
With `show_icon = true` the icon is `volume` (or `icon`) while unmuted and
`mute` (or `icon_mute`) while muted. Tick interval 1000 ms.

## Interactions

- **Scroll up / down** — raise/lower the default sink volume by 5%
  (`pactl set-sink-volume @DEFAULT_SINK@ +5%` / `-5%`).
- **Click** — the module has no `M.click()`; clicking toggles the drop-down.

## Dropdown

Width 320, title `Audio — <default sink>`. Rows:

1. `Volume +5%`, `Volume -5%`
2. `Mute` / `Unmute` (toggles the default sink)
3. separator
4. one row per `pactl list short sinks`; the default sink is prefixed `* ` and
   clicking a row makes it the default (`pactl set-default-sink`)

## Event-driven updates

`M.init()` registers `panel.watch("pactl subscribe", ...)`; each event line
triggers a host refresh that re-reads the sink state immediately. The 1000 ms
`tick_ms` poll stays as a fallback when `panel.watch` is unavailable.

## Requirements

- `pactl` (PulseAudio, or PipeWire with `pipewire-pulse`).
- A default output sink that resolves `@DEFAULT_SINK@`.
