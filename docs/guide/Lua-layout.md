# layout.lua

Per-tag MangoWM layout switcher: shows the active window layout of the
current tag and switches layouts on the current tag only through MangoWM's
`setlayout` IPC command.

## Configuration

```toml
[bar-1]
right = ["lua:layout"]

[widget.lua.layout]
layouts = "tile,scroller,monocle,grid,deck,dwindle,fair"
# monitor = "DP-1"
```

| Option | Default | Description |
|---|---|---|
| `layouts` | `"tile,scroller,monocle,grid,deck,dwindle,fair"` | comma-separated layout names used for click/scroll cycling and the drop-down; names must match MangoWM's `get layouts` (`tile`, `scroller`, `monocle`, `grid`, `deck`, `dwindle`, `fair`, `center_tile`, ...) |
| `monitor` | focused monitor | monitor name whose active tag is shown; when omitted the monitor MangoWM reports as active (the focused one) is used |
| `show_icon` | `false` | show the icon of the current layout before the name: `icons/layout-tile.png`, `layout-scroller.png`, `layout-monocle.png`, `layout-grid.png`, `layout-deck.png`, `layout-dwindle.png` or `layout-fair.png` (unknown layouts fall back to `layout.png`) |
| `icon` | per-layout | pin a fixed icon name instead (e.g. `"layout"`) when `show_icon = true` |
| `icon_only` | `false` | show only the per-layout icon (no text): `M.text` returns `""`, and the icon is drawn even without `show_icon = true`; click, scroll and the drop-down keep working |

`padding`, `fg`, `icon_size`, `spacing` and `hover_bg` are accepted as host
options. The module reads no `label` option.

## Display

The full layout name of the active tag on the selected monitor (e.g.
`dwindle`, `fair`). MangoWM's `get all-monitors` JSON reports a short symbol
(`DW`, `F`, `T`, ...), which the module maps to the full name using
`get layouts`. `?` is shown when the MangoWM query fails or no active tag is
found.

## Interactions

- **Left click** — cycle to the next layout in `layouts` on the focused tag
  (`setlayout,<name>`). If the current layout is not in the list, the cycle
  starts at the first entry.
- **Scroll up / down** — cycle forward / backward through `layouts`.
- **Right click** — returns `false`; the bar opens the drop-down.

`setlayout` applies to the **focused tag of the focused monitor**, as defined
by MangoWM. The `monitor` option only selects which monitor's tag is displayed
(both bars can therefore show the same focused-monitor state, or a fixed one).

## Dropdown

Interactive menu, width 180. Title `Layout — tag N` (the active tag index), one
row per configured layout with its per-layout icon (`icon = "layout-<name>"`)
and the current one marked `● <name>`; clicking a row runs `setlayout,<name>`
for that layout.

## Event-driven updates

`M.init()` registers `panel.watch("mmsg watch all-monitors", ...)` so the
layout text refreshes immediately when the active tag or its layout changes.
The 300 ms tick stays as a fallback. (`panel.watch()` runs its argument through
`/bin/sh`, so the `mmsg` prefix is needed; `panel.query()` adds `mmsg` itself.)

## Requirements

- MangoWM with the `get all-monitors`, `get layouts`, `watch all-monitors` and
  `setlayout` IPC commands (verified against MangoWM 0.19.14).
- No external tools.

## Example

```toml
[bar-1]
left = ["taglist", "lua:layout"]

[widget.lua.layout]
layouts = "tile,center_tile,scroller,monocle,grid,deck,dwindle,fair"
```
