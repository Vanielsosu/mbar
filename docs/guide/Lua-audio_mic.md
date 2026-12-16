# audio_mic.lua

Default microphone (input source) volume, mute and source picker built on
`pactl` (PulseAudio or PipeWire's pulse compatibility layer). Monitor sources
(`*.monitor`) are skipped.

## Configuration

```toml
[bar-1]
right = ["clock", "lua:audio_mic"]

[widget.lua.audio_mic]
show_icon = true
icon = "mic"              # default unmuted icon name
icon_mute = "mic_mute"    # muted icon name
label = "no pactl"        # shown when pactl is missing or fails
icon_size = 16
spacing = 4
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `show_icon` | `false` | draw the `mic` / `mic_mute` icon before the text |
| `icon` | `"mic"` | unmuted icon name (from `icons-path` or the bundled set) |
| `icon_mute` | `"mic_mute"` | icon name while muted; falls back to `icon` |
| `label` | `"no pactl"` | text shown when `pactl` output is unavailable |
| `padding` | `10` | horizontal padding (host option) |
| `fg` | `"#d4d4d4"` | text colour (host option) |
| `icon_size` | `16` | icon edge, clamped 8..64 (host option) |
| `spacing` | `4` | gap between icon and text (host option) |
| `hover_bg` | `"#ffffff1a"` | drop-down row hover fill (host option) |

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

## Example

```toml
[bar-1]
right = ["clock", "lua:audio_mic"]

[widget.lua.audio_mic]
show_icon = true
icon_size = 14
```
