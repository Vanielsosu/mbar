# layout.lua

Per-tag MangoWM layout switcher: reads the active layout and tag directly from
MangoWM's native C IPC snapshot (`panel.active_layout()` / `panel.monitors()`)
and switches layouts on the current tag through MangoWM's `setlayout` IPC
command. Purely event-driven via `mbar.subscribe("monitors", ...)` with
`tick_ms() == 0` — zero subprocesses and zero polling.

## Options

See [Widget-Options](Widget-Options.md#layout) for the full list of options,
defaults and shared host options.

## Display

The full layout name of the active tag on the selected monitor (e.g.
`dwindle`, `fair`). The module reads the active tag's layout symbol (or monitor
`layout_symbol`) directly from `panel.active_layout(monitor)` (falling back to
`panel.monitors()`) and maps standard symbols (`T`, `S`, `M`, `G`, `K`/`D`,
`DW`, `F`) to full names (`tile`, `scroller`, `monocle`, `grid`, `deck`,
`dwindle`, `fair`), falling back to one lazy `panel.query("get layouts")` lookup
if an unrecognised custom symbol appears. `?` is shown when no monitor state or
active tag is available.

Both `show_icon` and `icon_only` are parsed via `opt_bool()` so setting them to
`false` works cleanly:

- With `show_icon = true`, the current layout's icon is drawn before the name
  (`layout-tile`, `layout-scroller`, `layout-monocle`, `layout-grid`,
  `layout-deck`, `layout-dwindle` or `layout-fair`; unknown layouts fall back
  to `layout`).
- `icon` pins a fixed icon name whenever an icon is drawn.
- `icon_only = true` hides the text and draws only the icon (even without
  `show_icon = true`).

Tick interval is `0` ms (polling disabled).

## Interactions

- **Left click** — cycle to the next layout in `layouts` on the focused tag
  (`panel.dispatch("setlayout,<name>")`). If the current layout is not in the
  list, the cycle starts at the first entry.
- **Scroll up / down** — cycle forward / backward through `layouts`.
- **Right click** — returns `false`; the bar opens the drop-down.

`setlayout` applies to the **focused tag of the focused monitor**, as defined
by MangoWM. The `monitor` option only selects which monitor's tag is displayed
(both bars can therefore show the same focused-monitor state, or a fixed one).

## Dropdown

Interactive menu, width 180. Title `Layout — tag N` (the active tag index, or
`Layout` if unknown), one row per configured layout with its per-layout icon
(`layout-<name>`, fallback `layout`) and the current one marked `● <name>`;
clicking a row runs `setlayout,<name>` for that layout.

## Event-driven updates

`M.init()` subscribes to MangoWM monitor/tag updates via
`mbar.subscribe("monitors", ...)` and `M.tick_ms()` returns `0`. Because mbar
maintains the live MangoWM IPC watch connection in C and triggers an immediate
Lua refresh whenever monitor/tag state changes, the widget spawns no
`mmsg watch` subprocess and never polls.

## Example

```toml
[bar-1]
left = ["taglist", "lua:layout"]

[widget.lua.layout]
layouts = "tile,scroller,monocle,grid,dwindle"
show_icon = true
```

## Requirements

- MangoWM with native C IPC support (`setlayout`, plus `get layouts` only when
  resolving an unmapped custom layout symbol).
- No external tools or subprocesses.
