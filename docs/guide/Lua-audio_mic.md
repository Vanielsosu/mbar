# audio_mic.lua

Default microphone (input source) volume, mute and source picker built on
`pactl` (PulseAudio or PipeWire's pulse compatibility layer). Implemented as a
thin wrapper around the shared `modules/_pactl.lua` factory, filtering out
loopback monitor sources matching `.monitor$` (`*.monitor`).

## Options

See [Widget-Options](Widget-Options.md#audio_mic) for the full list of options,
defaults and shared host options.

## Display

`mic NN%` — or `mic NN% muted` while the default source is muted. When `pactl`
is missing or reports no volume the widget shows `label` (default `no pactl`).

With `show_icon = true` (parsed via `opt_bool()`, so `show_icon = false`
disables the icon cleanly):

- unmuted (or `pactl` unavailable): `icon` → `mic`
- muted: `icon_mute` → `icon` → `mic_mute`

`M.text()` and `M.icon()` read cached state without blocking on subprocesses.
Fallback tick interval is 30 s (`30000` ms).

## Interactions

- **Scroll up / down** — raise/lower the default source volume by 5% (or
  `step`%, default `5`: `pactl set-source-volume @DEFAULT_SOURCE@ +5%` / `-5%`)
  asynchronously.
- **Middle click** — toggle mute on `@DEFAULT_SOURCE@`
  (`pactl set-source-mute @DEFAULT_SOURCE@ toggle`) asynchronously.
- **Left / right click** — returns `false`; the bar toggles the drop-down.

## Dropdown

Width 340, title `Microphone — <active source description>`, grouped into
three cards:

1. **Master** — a 0–150 % slider labelled with the active input device, with a
   100 % mark, `@warn` styling above 100 %, value text and a mute button.
   Dragging updates the source volume live (`on_change`, async); releasing
   commits the final value (`on_commit`) and the window refreshes from
   `pactl subscribe`.
2. **Input Devices** — one row per `pactl list short sources` excluding
   names matching `.monitor$`; the default source has the active accent and
   clicking a row makes it the default (`pactl set-default-source`).
3. **Recording** — one slider per active source-output with the same 0–150 %
   range, mark and mute toggle. When more than one input device exists, each
   recording stream also has a `⇄` button that expands to the device list;
   clicking a device row moves that stream to it (`pactl move-source-output`)
   and collapses the list.

Long lists scroll inside the drop-down. The old `Volume +`/`Volume -` rows are
gone; the mouse wheel and `step` still adjust volume from the bar.

## Event-driven updates

`M.init()` registers `panel.watch("pactl subscribe", ...)` and starts an
initial async refresh via `panel.exec_async`. Relevant `source` and `server`
events trigger coalesced async refreshes (avoiding overlapping `pactl` forks).
Because `panel.watch()` deduplicates identical commands, `lua:audio_mic`,
`lua:audio` and multi-monitor bars share a single `pactl subscribe` subprocess.
The 30 s `tick_ms` poll stays as a fallback when `panel.watch` is unavailable.

## Example

```toml
[bar-1]
right = ["lua:audio_mic", "lua:audio", "clock"]

[widget.lua.audio_mic]
show_icon = true
```

## Requirements

- `pactl` (PulseAudio, or PipeWire with `pipewire-pulse`).
- A default input source that resolves `@DEFAULT_SOURCE@`.
