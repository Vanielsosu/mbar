# Troubleshooting

## The bar does not appear

1. Validate the config: `mbar -p -c ~/.config/mbar/config.toml` — it prints the
   error and exits non-zero on invalid values.
2. Run it from a terminal and read stderr:
   `mbar -c ~/.config/mbar/config.toml`
3. Check that you are inside a MangoWM Wayland session:
   `echo $WAYLAND_DISPLAY $XDG_CURRENT_DESKTOP`.
4. Check the layer surfaces: `mmsg get all-layers` should list
   `{"name":"mbar"}` on each configured monitor.
5. If another bar (another mbar instance or a different panel) is already on the
   same output, both may render on top of each other.

## Config errors

Unknown keys are warnings; wrong values abort start-up with a message like
`[bar-1] position must be top|bottom`. Run with `-p` after every edit.

## Tray shows no icons / icons do nothing

See [Tray](Tray.md) — most cases are a missing/dead SNI item in the application or
another tray host also running.

## Notifications never appear

- Another daemon owns `org.freedesktop.Notifications` (dunst/mako/swaync). mbar
  then stays passive; either disable the other daemon or set
  `[notifications] enabled = false`.
- Only the built-in server shows mbar toasts; a foreign daemon shows its own
  popups.
- Check with `notify-send test` and `MBAR_DEBUG=1 mbar ...`.

## Weather widget is empty

`curl` must be installed and `[widget.weather] url` reachable. The widget hides
itself while no data is available. Increase `interval` if you hit rate limits.

## Lua widget missing

- `lua:<name>` prints `[lua] widget '<name>': ...` on stderr with the reason
  (module not found, Lua error, missing `text()`).
- Module directory: `[lua] dir` (default `~/.config/mbar/widgets`), then
  `/usr/share/mbar/modules`, then `./modules`; a module can be `<name>.lua` or
  `<name>/init.lua`.
- A module that errors shows `!<name>` and retries with exponential backoff
  (1 s, 2 s, 4 s, 8 s, 16 s, then every 30 s), reloading from disk; fix the
  file and the widget recovers without a restart.

## Wallpaper not changing

- `[wallpaper] enabled = true`, `folder` exists and has more than one image,
  `interval_sec` > 0.
- A single image is static by design.
- Another wallpaper daemon may be painting over mbar's background layer.

## Autohide behaviour

- `autohide = true` on the bar (or `[general] autohide`); a 3 px reveal sliver
  stays at the edge so the pointer can reach the bar.
- `hide_delay_ms` controls the delay before hiding.

## Debug logging

```sh
MBAR_DEBUG=1 mbar -c ~/.config/mbar/config.toml 2>&1 | tee mbar.log
```

Prints Wayland protocol activity, tray item discovery/activation, configure
events and lua module errors. Please include the log when reporting an issue.

For a persistent file log use `--log` (see
[Configuration](Configuration.md#diagnostics-and-file-logging---log)):

```sh
mbar -c ~/.config/mbar/config.toml --log ~/.cache/mbar.log
```

It writes timestamped `[WARN]`, `[INFO]` and `[MEM]` lines and rotates the file
to `<file>.1` at 2 MiB. Memory reports are logged every 30 minutes, on
`SIGUSR1` and at shutdown; the periodic and `SIGUSR1` reports are followed by
an `[INFO] [cache]` line with the icon-cache count and Lua heap size.
