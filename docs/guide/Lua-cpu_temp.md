# cpu_temp.lua

CPU package temperature read from hwmon sysfs. The hottest `temp*_input`
sensor is shown; no external tools are needed.

## Configuration

```toml
[bar-1]
right = ["lua:cpu_temp"]

[widget.lua.cpu_temp]
label = "T"                                    # default prefix
# path = "/sys/class/hwmon/hwmon0/temp1_input" # explicit sensor file
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `label` | `"T"` | prefix before the temperature |
| `path` | (auto) | explicit sysfs file to read instead of scanning hwmon |
| `padding` | `10` | horizontal padding (host option) |
| `fg` | `"#d4d4d4"` | text colour (host option) |

`icon_size`, `spacing`, `show_icon` and `hover_bg` are not used by this
module.

## Display

`<label> <n>` in degrees Celsius, rounded to a whole number — e.g. `T 47`.
Without `path`, every `/sys/class/hwmon/hwmon*/temp*_input` is read and the
highest value is shown. When nothing readable is found (or `path` fails) the
text is `<label> n/a`. Tick interval 2000 ms.

## Interactions

No click or scroll handler: clicking toggles the drop-down. There is no icon.

## Dropdown

Informational lines (width 340, height `24 + 18 * lines`), up to 8 sensors:
`<path>: <temp> C` with one decimal, e.g.
`/sys/class/hwmon/hwmon3/temp1_input: 47.5 C`. When no sensors exist the single
line is `no hwmon temps found`.

## Event-driven updates

None; polling every 2000 ms.

## Requirements

- Linux `hwmon` sysfs (`/sys/class/hwmon/...`).
- `ls` (used for the automatic sensor scan; the drop-down always scans hwmon).

## Example

```toml
[bar-1]
right = ["lua:cpu_temp"]

[widget.lua.cpu_temp]
label = "CPU"
```
