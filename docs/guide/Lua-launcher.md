# launcher.lua

Application launcher widget. Left click opens the launcher; the drop-down
offers "All applications" plus configurable favorites.

## Configuration

```toml
[bar-1]
right = ["lua:launcher"]

[widget.lua.launcher]
show_icon = true
icon = "launcher"
label = "apps"
max_chars = 16
title = "Launcher"
launcher = "tablonch"          # precedence: cmd > launcher (+_args) > default
launcher_args = "--dmenu"
# cmd = "rofi -show drun"      # full command, wins over launcher/launcher_args
favorites = "firefox, org.gnome.Nautilus, foot -e htop"
icon_size = 16
spacing = 4
padding = 10
fg = "#d4d4d4"
```

| Option | Default | Description |
|---|---|---|
| `label` | `"apps"` | bar text |
| `max_chars` | `16` | truncate the bar text; never splits a UTF-8 sequence |
| `show_icon` | `false` | draw the launcher icon |
| `icon` | `"launcher"` | icon file name |
| `cmd` | — | full "All applications" command, e.g. `"fuzzel"`; highest precedence |
| `launcher` | — | launcher program, e.g. `"tablonch"`; used when `cmd` is unset |
| `launcher_args` | `""` | optional arguments appended to `launcher` |
| `favorites` | `""` | comma-separated favorite entries |
| `title` | `"Launcher"` | drop-down title |

Host options used here: `padding` (10), `fg` (`#d4d4d4`), `icon_size` (16,
clamped 8..64), `spacing` (4) and `hover_bg` (`#ffffff1a`, clickable row hover
fill in the drop-down).

## Display

`label` (default `apps`), truncated to `max_chars` (default 16) with UTF-8
safety. With `show_icon = true` the `launcher` icon (or `icon`) is drawn before
the text. Tick interval 1000 ms.

## Interactions

- **Left click** — run the "All applications" command detached
  (`setsid <cmd> ... &`) and return `true`.
- **Right click** — returns `false`; the bar opens the drop-down.
- No scroll handler.

## Dropdown

Width 260, title `title` (default `Launcher`):

1. `All applications` — runs the same command as the left click
2. separator
3. one row per `favorites` entry (label is the entry as written); with no
   favorites a non-clickable `No favorites configured` row is shown

### Command precedence

`cmd` wins when set. Otherwise `launcher` plus a non-empty `launcher_args` (if
set) is used. With neither, the default `rofi -show drun` runs.

### Favorites

`favorites` is split on commas and whitespace is trimmed. An entry containing a
space or `/` is treated as a raw command and run detached; a bare name is
launched with `gtk-launch <name>` (a `.desktop` file id).

## Event-driven updates

None; polling every 1000 ms.

## Requirements

- `rofi` (default), or whatever `cmd` / `launcher` points at.
- `setsid` (util-linux) for detached launches.
- `gtk-launch` for bare favorite names (optional).

