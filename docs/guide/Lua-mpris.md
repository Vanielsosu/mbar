# mpris.lua

MPRIS media player widget: shows the active track and controls playback. Uses
`playerctl` when available and falls back to `gdbus` (glib2).


## Options

All options, defaults and shared host options are listed in
[Widget-Options](Widget-Options.md#mpris).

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
