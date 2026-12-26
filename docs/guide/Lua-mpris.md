# mpris.lua

MPRIS media player widget: shows the active track and controls playback. Uses
`playerctl` when available and falls back to `gdbus` (glib2), running
coalesced async refreshes driven by `playerctl -F status` with a 15 s fallback
tick.

## Options

See [Widget-Options](Widget-Options.md#mpris) for the full list of options,
defaults and shared host options.

## Display

`<title> — <artist>` (the artist is omitted when empty), truncated to
`max_chars` (default `28`, UTF-8 safe) with a trailing `…` when too long. With
no Playing/Paused track (or an empty title) the widget shows `label` (default
`Nothing playing`).

While a track is Playing or Paused, a horizontal bar shows clickable inline
`‹` (previous) and `›` (next) controls on either side of the label. They are
horizontal-only; on an upright vertical bar the label is shown without them.

With `show_icon = true`, icon override precedence is:

- Playing: `icon_play` → `icon` → `play`
- Paused: `icon_pause` → `icon` → `pause`
- Stopped / idle: no icon

`M.text()` and `M.icon()` read cached state without blocking on subprocesses.
Fallback tick interval is 15 s (`15000` ms).

### Active player selection

With several MPRIS players on the bus the module lists all of them and picks
one: the preferred player (`player` option if configured, else the player last
chosen from the drop-down) is tried first and wins when it is **Playing**;
otherwise the first **Playing** player wins, then the first **Paused** player.
A preferred Stopped player never hides another player that is playing. This
applies to both the `playerctl` and the `gdbus` back-ends. When no player is
Playing or Paused the widget shows `label`; the preferred (or first) player
stays selected for the control commands.

Note that if `player` is configured in `[widget.lua.mpris]`, it takes
precedence over a player selected in the drop-down on the next refresh.

## Interactions

- **Left click** — returns `false`, so the bar opens the drop-down (except on
  the inline `‹`/`›` controls, which send previous/next).
- **Right click** or **middle click** — play/pause on the active player (async
  via `panel.exec_async`).
- **Scroll up** — next track; **scroll down** — previous track (async).

## Dropdown

Width 320, title `Media — <active player>`. Three cards:

1. **Now Playing** — 60 px artwork (cover art from the track URL, local file or
   remote http/https through the art cache) or a fallback play/pause icon,
   track title, and artist or status line. With no player it shows
   `Nothing playing` / `No media player running`.
2. **Playback** — when the track length is known, a seek slider with
   elapsed/total time (`value_text`), disabled unless the player reports
   `CanSeek`; **Prev**, **Play**/**Pause**, **Next** and danger-styled
   **Stop** buttons (disabled when no player). Dragging pauses live position
   updates; releasing seeks.
3. **Players** — one row per detected player, with the active player marked;
   with none it shows `No media player running`.

Choosing a player switches immediately, so the bar text and controls follow it
(unless a `player` option is configured in `[widget.lua.mpris]`, which
overrides the drop-down selection on the next refresh). While the drop-down is
open on a Playing player, the seek position refreshes once a second; multiple
monitor bars share the state.

## Event-driven updates

`M.init()` registers `panel.watch("playerctl -F status", ...)` and kicks off an
initial async refresh via `panel.exec_async`. Each status line triggers a
coalesced async refresh so `M.text()` and `M.icon()` never block. Multi-monitor
bars share a single `playerctl -F status` subprocess via `panel.watch`
deduplication. The 15 s (`15000` ms) `tick_ms` poll stays as a fallback (and
drives the `gdbus` fallback path, which has no event watch).

## Example

```toml
[bar-1]
center = ["lua:mpris"]

[widget.lua.mpris]
show_icon = true
max_chars = 32
```

## Requirements

- `playerctl` (preferred), **or** `gdbus` (glib2) plus a session D-Bus with
  MPRIS players.
- `gdbus` path uses `ListNames`, `Properties.Get` (`PlaybackStatus`,
  `Metadata`) and the MPRIS control methods (`PlayPause`, `Play`, `Pause`,
  `Next`, `Previous`, `Stop`).
