# Troubleshooting

Quick checks for the most common problems. Configuration details live on the
linked pages.

## The bar does not appear or refuses to start

1. Validate the config: `mbar -p -c ~/.config/mbar/config.toml` prints invalid
   values and exits non-zero. Unknown keys are only warnings; a wrong value
   aborts start-up (for example `[bar-1] position must be top|bottom|left|right`).
2. Run it from a terminal and read stderr:
   `mbar -c ~/.config/mbar/config.toml`.
3. Check that you are inside a MangoWM Wayland session:
   `echo $WAYLAND_DISPLAY $XDG_CURRENT_DESKTOP`.
4. Check the layer surfaces with MangoWM's optional `mmsg` CLI:
   `mmsg get all-layers` should list `{"name":"mbar"}` on each configured
   monitor (mbar itself uses direct AF_UNIX IPC, not `mmsg`).
5. If another bar (another mbar instance or a different panel) is already on the
   same output, both may render on top of each other.

See also [Configuration](Configuration.md) for `-c`, `-p` and reload options.

## Tray shows no icons / icons do nothing

See [Tray](Tray.md#troubleshooting); most cases are a missing/dead SNI item in the
application or another tray host also running.

## Notifications never appear

- Another daemon owns `org.freedesktop.Notifications` (dunst/mako/swaync). mbar
  then stays passive; either disable the other daemon or set
  `[notifications] enabled = false` — see [Notifications](Notifications.md#opting-out).
- Only the built-in server shows mbar toasts; a foreign daemon shows its own
  popups.
- Check with `notify-send test` and `MBAR_DEBUG=1 mbar ...`.

## Weather widget is empty

`curl` must be installed and `[widget.weather] url` reachable; the widget hides
itself while no data is available. Increase `interval` if you hit rate limits
(see [Widget-Options](Widget-Options.md#weather)).

## Lua widget missing

- `lua:<name>` prints `[lua] widget '<name>': ...` on stderr with the reason.
- Module lookup, recovery and backoff are described in
  [Lua Widgets](Lua-Widgets.md#error-recovery-and-reloading); fix the file and the
  widget recovers without a restart.

## Wallpaper not changing

- `[wallpaper] enabled = true`, `folder` exists and has more than one image,
  and `interval_sec` > 0; a single image is static by design.
- Another wallpaper daemon may be painting over mbar's background layer; see
  [Wallpaper](Wallpaper.md) for the options and per-monitor overrides.

## Autohide behaviour

`autohide` and `hide_delay_ms` (bar or `[general]`), the reveal sliver and the
`position`/`width` interaction for vertical bars are covered in
[Configuration](Configuration.md#input-and-autohide).

## Debug logging

```sh
MBAR_DEBUG=1 mbar -c ~/.config/mbar/config.toml 2>&1 | tee mbar.log
```

Prints Wayland protocol activity, tray item discovery/activation, configure
events and Lua module errors. Include the log when reporting an issue.

For a persistent file log add `--log`; see
[Configuration](Configuration.md#diagnostics-and-file-logging---log) for the
format, rotation and memory reports.
