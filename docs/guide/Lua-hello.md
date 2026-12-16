# hello.lua

Minimal example custom widget: shows a greeting and cycles through a small list
on left click. Useful as a starting point for your own module.

## Configuration

```toml
[bar-1]
right = ["lua:hello"]

[widget.lua.hello]
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `padding` | `10` | horizontal padding (host option) |
| `fg` | `"#d4d4d4"` | text colour (host option) |

The module reads no options of its own (no `label`, `icon` or `show_icon`).
`icon_size`, `spacing` and `hover_bg` are accepted by the host; the drop-down
uses only informational `lines`, so `hover_bg` has no visible effect.

## Display

One of the rotating greetings: `hello`, `привет`, `hola`, `salut`, `ciao`.
Tick interval 1000 ms; the greeting only changes on click.

## Interactions

- **Left click** — advance to the next greeting (wrapping) and log it through
  `panel.log`.
- **Right click** — returns `false`; the bar opens the drop-down.

## Dropdown

Informational lines, width 200: `hello` and `click to cycle`. Rows are not
clickable.

## Event-driven updates

None.

## Requirements

- None.

## Example

```toml
[bar-1]
right = ["lua:hello"]

[widget.lua.hello]
fg = "#83e0f2"
```
