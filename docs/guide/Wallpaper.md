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
animation_ms = 600          # transition duration, ms (0..10000, default 600)
order = "shuffle"           # shuffle | sequential
mode = "fill"               # fill | fit | stretch
```

- **Supported formats** — directory scanning filters strictly by file extension
  to `.png`, `.jpg`, `.jpeg` and `.webp` (case-insensitive); SVG and other
  formats are skipped. Files dropped through drag-and-drop are also detected by
  magic bytes, and other convertible image formats can be imported via
  `ffmpeg` (see [Drag and drop](#drag-and-drop)).
- **`mode`** — `fill` covers the screen and crops, `fit` fits the whole image
  with letterboxing, `stretch` distorts to the screen aspect.
- **Effects** — `fade` cross-fades, `slide-left` / `slide-up` slide the new
  image in (use `slide-left`, not `slide`, which config validation rejects in
  both `[wallpaper]` and per-monitor `[wallpaper.<MONITOR>]` sections),
  `wipe` sweeps it across, `none` switches instantly.
- **Animation timing** — transitions advance on Wayland frame callbacks, so they
  are synchronised with the display refresh rate instead of a fixed timer.
- **Limits** — up to `512` image files are scanned per monitor folder, and up to
  `8` monitors are supported simultaneously.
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
`mode`, `interval_sec`, `drag-n-drop-icon`.

## Drag and drop

Drop image files from a file manager (or any client offering `text/uri-list`)
onto a wallpaper surface to import and show them:

- PNG, JPEG and WebP files are validated by magic bytes and copied into the
  monitor's wallpaper folder; other convertible image formats are converted to
  PNG with `ffmpeg` when available.
- Imports run in a background worker and use unique, collision-safe names
  (`<stem>.png`, `<stem>-2.png`, …) with atomic temporary files, so the bar
  stays responsive and existing wallpapers are never overwritten.
- Unsupported or unreadable files are ignored with a warning.
- While dragging over the wallpaper, the surface shows a blurred backdrop, a
  scrim and a centered icon badge with a short fade/zoom animation. Set
  `drag-n-drop-icon` under `[wallpaper]` or per monitor to an icon name or image
  path; leave it unset to use the built-in picture badge. The key also accepts
  `drag_n_drop_icon`.
- The dropped image becomes the current wallpaper immediately and is included
  in subsequent folder cycling.

## Notes

- The wallpaper surfaces are on the `background` layer and accept file drops
  from drag-and-drop; other pointer input is ignored.
- If you use another wallpaper daemon (swww, hyprpaper, ...) set
  `[wallpaper] enabled = false` for the relevant monitors to avoid two clients
  painting the same output.
- Images are decoded and scaled before the transition starts, so switching does
  not stall the bar.
