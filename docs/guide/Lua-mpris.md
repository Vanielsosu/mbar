# mpris.lua

MPRIS media player widget: shows the active track and controls playback. Uses
`playerctl` when available and falls back to `gdbus` (glib2).

## Configuration

```toml
[bar-1]
right = ["clock", "lua:mpris"]

[widget.lua.mpris]
show_icon = true
player = "vlc"                 # optional preferred player (suffix or full bus name)
label = "Nothing playing"      # shown when no track is playing
max_chars = 28
icon = "play"                  # single icon override
icon_play = "play"
icon_pause = "pause"
icon_size = 16
spacing = 4
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `show_icon` | `false` | draw the `play` / `pause` icon |
| `icon` | — | single icon override for both states |
| `icon_play` / `icon_pause` | `"play"` / `"pause"` | icon while Playing / Paused |
| `player` | auto | preferred player: playerctl name or bus name (e.g. `"vlc"`) |
| `label` | `"Nothing playing"` | text when nothing is playing |
| `max_chars` | `28` | maximum text length; a cut title gets a trailing `…` |

Host options used here: `padding` (10), `fg` (`#d4d4d4`), `icon_size` (16,
clamped 8..64), `spacing` (4) and `hover_bg` (`#ffffff1a`, clickable row hover
fill in the drop-down).

## Display

`<title> — <artist>` (the artist is omitted when empty), truncated to
`max_chars` with a trailing `…` when too long. With no Playing/Paused track
the widget shows `label` (default `Nothing playing`). Icon: `play` while
Playing, `pause` while Paused (only with `show_icon = true`). Tick interval
1500 ms.

### Active player selection

With several MPRIS players on the bus the module lists all of them and picks
one: the preferred player (`player` option or the one last chosen from the
drop-down) wins when it is **Playing**; otherwise the first **Playing** player
wins, then the first **Paused** player. A preferred Stopped player never hides
another player that is playing. This applies to both the `playerctl` and the
`gdbus` back-ends. When no player is Playing or Paused the widget shows
`label`; the preferred (or first) player stays selected for the control
commands.

## Interactions

- **Left click** — play/pause on the active player.
- **Scroll up** — next track; **scroll down** — previous track.
- **Right click** — returns `false`; the bar opens the drop-down.

## Dropdown

Width 280, title `Media — <active player>`:

1. `Play/Pause`, `Next`, `Previous`
2. separator
3. one `Switch to <player>` row per detected player (preferred/selected is
   remembered; with none: `No media player running`)
4. separator
5. `Stop`

Choosing a player makes it the preferred one for the next refresh, so the bar
text and the controls follow it.

## Event-driven updates

`M.init()` registers `panel.watch("playerctl -F status", ...)`; each status
line triggers a host refresh. The 1500 ms `tick_ms` poll remains as a fallback.
The `gdbus` fallback path has no event watch and relies on polling.

## Requirements

- `playerctl` (preferred), **or** `gdbus` (glib2) plus a session D-Bus with
  MPRIS players.
- `gdbus` path uses `ListNames`, `Properties.Get` (`PlaybackStatus`,
  `Metadata`) and the MPRIS control methods (`PlayPause`, `Play`, `Pause`,
  `Next`, `Previous`, `Stop`).

