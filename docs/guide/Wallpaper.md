# Wallpaper

mbar can paint the desktop background itself: it creates a full-screen
`layer-shell` surface on the `background` layer for each monitor and cycles
through images from a folder.

```toml
[wallpaper]
enabled = true
folder = "~/Pictures/Wallpapers"
interval_sec = 300          # 0 = never switch, 300 = every 5 minutes
effect = "fade"             # fade | slide-left | slide-up | wipe | none
animation_ms = 800          # transition duration
order = "shuffle"           # shuffle | sequential
mode = "fill"               # fill | fit | stretch
```

- Supported formats: PNG, JPEG, WebP (whatever gdk-pixbuf can decode; SVG needs
  `librsvg`).
- **`mode`** — `fill` covers the screen and crops, `fit` fits the whole image
  with letterboxing, `stretch` distorts to the screen aspect.
- **Effects** — `fade` cross-fades, `slide-left` / `slide-up` slide the new
  image in, `wipe` sweeps it across, `none` switches instantly.
- **Animation timing** — transitions advance on Wayland frame callbacks, so they
  are synchronised with the display refresh rate instead of a fixed timer.
- **Single image** — a folder with one image is shown statically: no cycling
  timer and no animation.
- **Missing folder / no images** — a dark background is painted and a warning is
  printed once; the rest of the bar is unaffected.

## Per-monitor configuration

Global settings can be overridden per monitor with `[wallpaper.<MONITOR>]`:

```toml
[wallpaper]
enabled = true
folder = "~/Pictures/Wallpapers"
effect = "fade"

[wallpaper.DP-1]
folder = "~/Pictures/Wallpapers/wide"
effect = "slide-left"
interval_sec = 120

[wallpaper.DP-2]
enabled = false            # leave DP-2 to another wallpaper daemon
```

Overridable keys: `enabled`, `folder`, `effect`, `animation_ms`, `order`,
`mode`, `interval_sec`.

## Notes

- The wallpaper surfaces are on the `background` layer and never receive input.
- If you use another wallpaper daemon (swww, hyprpaper, ...) set
  `[wallpaper] enabled = false` for the relevant monitors to avoid two clients
  painting the same output.
- Images are decoded and scaled before the transition starts, so switching does
  not stall the bar.
