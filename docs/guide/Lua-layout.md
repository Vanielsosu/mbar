# layout.lua

Per-tag MangoWM layout switcher: shows the active window layout of the
current tag and switches layouts on the current tag only through MangoWM's
`setlayout` IPC command.


## Options

All options, defaults and shared host options are listed in
[Widget-Options](Widget-Options.md#layout).

## Display

The full layout name of the active tag on the selected monitor (e.g.
`dwindle`, `fair`). MangoWM's `get all-monitors` JSON reports a short symbol
(`DW`, `F`, `T`, ...), which the module maps to the full name using
`get layouts`. `?` is shown when the MangoWM query fails or no active tag is
found. With `show_icon = true` the current layout's icon is drawn before the
name (`layout-tile`, `layout-scroller`, `layout-monocle`, `layout-grid`,
`layout-deck`, `layout-dwindle` or `layout-fair`; unknown layouts fall back to
`layout`); `icon` pins a fixed icon and `icon_only` shows only the icon.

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
