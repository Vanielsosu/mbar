# clock_extra.lua

Date and time with seconds. Left click toggles between 24-hour and 12-hour
formatting.

## Configuration

```toml
[bar-1]
right = ["lua:clock_extra"]

[widget.lua.clock_extra]
# format = "%a %d %b %H:%M:%S"   # optional; overrides the built-in formats
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `format` | see below | custom `os.date`/`strftime` format; overrides the 12h/24h toggle |
| `padding` | `10` | horizontal padding (host option) |
| `fg` | `"#d4d4d4"` | text colour (host option) |

`icon_size`, `spacing`, `show_icon` and `hover_bg` are accepted by the host but
have no effect on this text-only widget.

## Display

`os.date()` in the current mode:

- 24 h (default): `%a %d %b %H:%M:%S` — e.g. `Tue 16 Dec 02:40:23`
- 12 h: `%a %d %b %I:%M:%S %p` — e.g. `Tue 16 Dec 02:40:23 AM`

A configured `format` is used verbatim in both modes. Tick interval 1000 ms.

## Interactions

- **Left click** — toggle 12 h / 24 h and log the mode through `panel.log`.
- **Right click** — returns `false`; the bar opens the drop-down.

## Dropdown

Informational (non-clickable) lines, width 240, height 60:

- current date (`%Y-%m-%d`)
- ISO week number (`week %V`)

## Event-driven updates

None; the text is recomputed on every 1000 ms polling tick.

## Requirements

- None beyond the host; uses Lua's `os.date()` only.

## Example

```toml
[bar-1]
right = ["lua:clock_extra"]

[widget.lua.clock_extra]
fg = "#83e0f2"
```
