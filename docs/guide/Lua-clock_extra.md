# clock_extra.lua

Date and time with seconds. Left click toggles between 24-hour and 12-hour
formatting.

## Options

See [Widget-Options](Widget-Options.md#clock_extra) for the full list of
options, defaults and shared host options.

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

## Example

```toml
[bar-1]
right = ["lua:clock_extra"]

[widget.lua.clock_extra]
format = "%Y-%m-%d %H:%M:%S"
```

## Requirements

- None beyond the host; uses Lua's `os.date()` only.
