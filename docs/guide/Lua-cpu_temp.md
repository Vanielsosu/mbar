# cpu_temp.lua

CPU package temperature read from hwmon sysfs. The hottest `temp*_input`
sensor is shown; no external tools are needed.

## Options

See [Widget-Options](Widget-Options.md#cpu_temp) for the full list of options,
defaults and shared host options.

## Display

`<label> <n>` in degrees Celsius, rounded to a whole number — e.g. `T 47`.
Without `path`, the module scans `/sys/class/hwmon/hwmon0..15/temp1..8_input`
(stopping at the first missing `hwmon<N>/name`) and shows the highest readable
value. When nothing readable is found (or `path` fails) the text is
`<label> n/a`. Tick interval 2000 ms.

## Interactions

No click or scroll handler: clicking toggles the drop-down. There is no icon.

## Dropdown

Informational lines (width 340, height `24 + 18 * lines`), up to 8 sensors:
`<path>: <temp> C` with one decimal, e.g.
`/sys/class/hwmon/hwmon3/temp1_input: 47.5 C`. When no sensors exist the single
line is `no hwmon temps found`.

## Event-driven updates

None; polling every 2000 ms.

## Example

```toml
[bar-1]
right = ["lua:cpu_temp", "clock"]

[widget.lua.cpu_temp]
label = "CPU"
```

## Requirements

- Linux `hwmon` sysfs (`/sys/class/hwmon/...`).
- No external tools are needed: sensor files are read directly via Lua's
  `io.open()`.
