# audio_mic.lua

Default microphone (input source) volume, mute and source picker built on
`pactl` (PulseAudio or PipeWire's pulse compatibility layer). Monitor sources
(`*.monitor`) are skipped.


## Options

All options, defaults and shared host options are listed in
[Widget-Options](Widget-Options.md#audio_mic).

## Display

`mic NN%` — or `mic NN% muted` while the default source is muted. When
`pactl` is missing or reports no volume the widget shows `label` (default
`no pactl`). With `show_icon = true` the icon is `mic` (or `icon`) while
unmuted and `mic_mute` (or `icon_mute`) while muted. Tick interval 1000 ms.

## Interactions

- **Scroll up / down** — raise/lower the default source volume by 5%
  (`pactl set-source-volume @DEFAULT_SOURCE@ +5%` / `-5%`).
- **Click** — the module has no `M.click()`; clicking toggles the drop-down.

## Dropdown

Width 320, title `Microphone — <default source>`. Rows:

1. `Volume +5%`, `Volume -5%`
2. `Mute` / `Unmute` (toggles the default source)
3. separator
4. one row per `pactl list short sources` except `*.monitor`; the default
   source is prefixed `* ` and clicking a row makes it the default
   (`pactl set-default-source`)

## Event-driven updates

`M.init()` registers `panel.watch("pactl subscribe", ...)`; each event line
triggers a host refresh that re-reads the source state immediately. The
1000 ms `tick_ms` poll stays as a fallback when `panel.watch` is unavailable.

## Requirements

- `pactl` (PulseAudio, or PipeWire with `pipewire-pulse`).
- A default input source that resolves `@DEFAULT_SOURCE@`.
