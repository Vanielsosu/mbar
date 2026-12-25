# quickmenu.lua

Drop-down-only example widget: shows a short text label and opens an
informational keybinding cheatsheet when clicked. Use it as a template for
menus that do not act on clicks themselves.

## Options

See [Widget-Options](Widget-Options.md#quickmenu) for the full list of
options, defaults and shared host options.

## Display

`label` (default `menu`). Tick interval 1000 ms.

## Interactions

The module has no `M.click()` or `M.scroll()`: clicking toggles the drop-down.

## Dropdown

Informational lines, width 300, height 132:

```text
quickmenu.lua example

super+return  terminal
super+d       launcher
super+q       close window
```

Rows are not clickable; the menu closes by clicking elsewhere or the bar entry
again.

## Event-driven updates

None.

## Example

```toml
[bar-1]
left = ["lua:quickmenu", "taglist"]

[widget.lua.quickmenu]
label = "keys"
```

## Requirements

- None.
