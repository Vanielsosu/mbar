# launcher.lua

Application launcher widget. Left click opens the launcher; the drop-down
offers "All applications" plus configurable favorites.

## Options

See [Widget-Options](Widget-Options.md#launcher) for the full list of options,
defaults and shared host options.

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

## Example

```toml
[bar-1]
left = ["lua:launcher", "taglist"]

[widget.lua.launcher]
show_icon = true
launcher = "fuzzel"
favorites = "foot, firefox, thunar"
```

## Requirements

- `rofi` (default), or whatever `cmd` / `launcher` points at.
- `setsid` (util-linux) for detached launches.
- `gtk-launch` for bare favorite names (optional).
