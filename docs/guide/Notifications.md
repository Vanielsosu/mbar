# Notifications

mbar can act as the session notification server
(`org.freedesktop.Notifications`) and shows notifications in two places:

1. **Toast popups** — transient overlay windows (see [Toasts](Toasts.md)).
2. **Notification centre** — the `notifications` bell widget with an unread
   counter and a drop-down history.

## Configuration

```toml
[notifications]
enabled = true             # own org.freedesktop.Notifications
history = 100              # ring buffer size (1..128)
max_items = 10             # rows shown in the drop-down (1..32)
icon = "bell"              # icon name for the bell
sound = "none"             # "none" | default | pop | chime | bell | alert | path
sound_low = ""             # "" = inherit sound
sound_normal = ""          # "" = inherit sound
sound_critical = ""        # "" = inherit sound
sound_volume = 100         # 0..100
sound_cooldown_ms = 250    # 0..10000
respect_sound_hints = true # honour suppress-sound and sound-file hints
sound_cmd = ""             # optional custom player command (e.g. "pw-play %s")
```

## Sound alerts and Do Not Disturb

Notification sounds are off by default (`sound = "none"`). Set `sound` (or the
per-urgency overrides `sound_low`, `sound_normal`, `sound_critical`) to one of:

- `"none"` — silent
- a built-in preset: `"default"`, `"pop"`, `"chime"`, `"bell"` or `"alert"`
- a custom audio file path starting with `/`, `~/`, `./` or `../` (no control
  characters)

Built-in presets are synthesized WAV files installed from `sounds/` and looked
up in order:

1. `$XDG_DATA_HOME/mbar/sounds/<preset>.wav` (or `~/.local/share/mbar/sounds/`)
2. `~/.config/mbar/sounds/<preset>.wav`
3. `/usr/local/share/mbar/sounds/<preset>.wav`
4. `/usr/share/mbar/sounds/<preset>.wav`
5. `<binary-dir>/sounds/<preset>.wav`

Playback runs detached (`fork()` + `setsid()`, stdio on `/dev/null`, signal
mask and handlers reset) with direct `execvp()` — no shell is invoked:

- Without `sound_cmd`, mbar tries `pw-play` → `paplay` → `aplay` (falling
  through only on `ENOENT`). `sound_volume` (`0..100`) passes `--volume 0.XX`
  to `pw-play` and `--volume N` (`round(vol * 65536 / 100)`) to `paplay` when
  below `100`; `aplay -q` does not take a volume flag, and volume `0` skips
  playback when `sound_cmd` is unset.
- With `sound_cmd`, the string is split on ASCII whitespace (up to 32 tokens);
  exact `%s` tokens are replaced with the resolved file path (or the path is
  appended if no `%s` token appears).

When `respect_sound_hints = true` (default), mbar honours the freedesktop
`suppress-sound` (boolean) and `sound-file` (string; `file://` and
`file://localhost/` prefixes stripped) hints. `sound-name` is also parsed and
logged under `MBAR_DEBUG=1`, though it is not currently mapped to sound themes.
Replacement notifications (`replaces_id != 0`) and bursts arriving within
`sound_cooldown_ms` (`0..10000`, default `250`) skip sound playback.

**Do Not Disturb (DND)** is a process-wide toggle (right-click the bell widget
or click **DND** in the notification centre header). While active, sound alerts
are suppressed and the bell icon/badge render muted; notifications are still
stored in history and displayed as toasts. Both DND state and history survive
`SIGHUP` reloads — when `[notifications]` stays enabled, sound and limit
changes apply in place via `notify_update_cfg()`.

## Opting out

If another daemon already owns `org.freedesktop.Notifications` (dunst, mako,
swaync, GNOME Shell, ...), mbar prints a warning and does not take the name —
you can simply leave `[notifications] enabled = true` and keep using your
daemon, but mbar's history/toasts will then receive nothing.

To use another daemon explicitly:

```toml
[notifications]
enabled = false
```

With notifications disabled, the bell shows a muted colour state (no
crossed-bell icon is drawn) and toasts are never shown. The rest of the bar is
unaffected.

## Notification centre widget

Add `notifications` to a bar section (for example
`right = ["clock", "notifications"]`); its padding and icon size are listed in
[Widget-Options](Widget-Options.md#notifications).

- Left click opens the drop-down; second click closes it. The centre is two
  cards: a header card with the **Notifications** title, **DND** toggle and
  **Clear all** button, above a history card. With an empty history the card
  shows `No notifications`.
- Right click toggles Do Not Disturb (also toggled by the **DND** button in
  the drop-down header); while DND is active the bell and badge render muted.
- Rows show the notification icon (28×28 px; raw `image-data` avatars are
  clipped to a circle), `summary` (falling back to `app_name` only when
  `summary` is empty), a body preview wrapped to at most two lines with an
  ellipsis, and the age; a coloured stripe indicates urgency (red = critical,
  cyan = normal, grey = low).
- Click a row to dismiss that notification.
- "Clear all" dismisses the whole history.

## Protocol details

Implemented methods: `Notify`, `CloseNotification`, `GetCapabilities`,
`GetServerInformation`. Only the `NotificationClosed` signal is emitted; the
`actions` array passed to `Notify` is currently ignored (no `ActionInvoked`
signal is emitted). Advertised capabilities: `body`, `body-markup`,
`icon-static`, `persistence`, `sound`. Raw `image-data`/`icon_data` hints are
decoded directly from raw RGB/RGBA bytes and area-downscaled at ingest to at
most `96×96` premultiplied Cairo ARGB32 surfaces (shared with toasts via
refcounting); application icons resolve via `icon_lookup()`. Sound hints
(`suppress-sound`, `sound-file`, `sound-name`) are parsed when
`respect_sound_hints = true`.
[Toasts](Toasts.md) describes how they are drawn in popups.

The server name is `mbar`; disabling `[notifications]` releases the name so a
real daemon can start afterwards.
