# quickmenu.lua

Drop-down-only example widget: shows a short text label and opens an
informational keybinding cheatsheet when clicked. Use it as a template for
menus that do not act on clicks themselves.

## Configuration

```toml
[bar-1]
right = ["lua:quickmenu"]

[widget.lua.quickmenu]
label = "menu"
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `label` | `"menu"` | bar text |
| `padding` | `10` | horizontal padding (host option) |
| `fg` | `"#d4d4d4"` | text colour (host option) |

No icon, click or scroll handling; `icon_size`, `spacing`, `show_icon` and
`hover_bg` are accepted by the host but unused.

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

## Requirements

- None.

## Example

```toml
[bar-1]
right = ["clock", "lua:quickmenu"]

[widget.lua.quickmenu]
label = "keys"
```
