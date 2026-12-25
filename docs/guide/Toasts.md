# Toasts

When the built-in notification server receives a notification, mbar shows a
transient popup (a "toast") on a `layer-shell` overlay surface, and keeps the
notification in the bell drop-down history at the same time.

```toml
[toast]
enabled = true
position = "top-right"     # top-left | top-center | top-right
                           # bottom-left | bottom-center | bottom-right
monitor = ""               # "" = follow the focused window, or "DP-1" etc.
margin = 8                 # distance from the screen edge, px (0..128)
width = 360                # popup width, px (160..800; card height is fixed at 88 px)
max_visible = 4            # stack limit (1..8)
# opacity = 100            # whole-toast opacity (0..100; inherits [general])
# bg_opacity = 90          # toast card background opacity (0..100; inherits [general])
```

- **Position** — six anchors: the popup sticks to the chosen screen corner/edge.
- **Size and limits** — each toast card has a fixed height of `88 px`,
  configurable `width` (`160..800`, default `360`), screen-edge `margin`
  (`0..128`, default `8`) and stack limit `max_visible` (`1..8`, default `4`).
- **Monitor** — empty string follows the monitor of the focused window; set a
  monitor name (e.g. `"DP-1"`) to pin all popups to one output.
- **Icons** — when the notification has an icon (an `image-data` hint or an
  application icon), it is drawn at 32×32 px to the left of the text and the
  text column is indented. Raw `image-data` icons (avatars) are clipped to a
  circle; application icons are drawn as-is. Toasts without an icon use the
  full width.
- **Interaction** — left click on a popup dismisses that notification (closing
  the popup and removing it from the notification-centre history); any other
  button (e.g., right or middle click) hides the popup only while keeping the
  history entry.
- **Expiry** — the client-provided `expire_timeout` is respected; `-1` uses the
  server default (5 s) and `0` keeps the popup until dismissed.
- Toasts are only shown by the built-in notification server. If you run
  dunst/mako/swaync, disable mbar notifications (see
  [Notifications](Notifications.md)) and configure popups there.
