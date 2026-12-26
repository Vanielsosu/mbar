# Credits and third-party licenses

mbar is licensed under **GPL-3.0-or-later**. This page lists every piece of
third-party code or protocol that ships with, or is required by, mbar, together
with its license — plus the compatibility notes behind choosing the GPL.

## Bundled code and protocol definitions

| Component | Files | Copyright | License |
| --- | --- | --- | --- |
| `wlr-layer-shell-unstable-v1` protocol | `protocols/wlr-layer-shell-unstable-v1.xml`, `src/wlr-layer-shell-unstable-v1-protocol.c`, `src/wlr-layer-shell-unstable-v1-client-protocol.h` | © 2017 Drew DeVault | MIT (from [wlr-protocols](https://gitlab.freedesktop.org/wlroots/wlr-protocols)) |
| `idle-inhibit-unstable-v1` protocol | `protocols/idle-inhibit-unstable-v1.xml`, `src/idle-inhibit-unstable-v1-protocol.c`, `src/idle-inhibit-unstable-v1-client-protocol.h` | © 2015 Samsung Electronics Co., Ltd | MIT (from [wayland-protocols](https://gitlab.freedesktop.org/wayland/wayland-protocols)) |
| `cursor-shape-v1` protocol | `protocols/cursor-shape-v1.xml`, `src/cursor-shape-v1-protocol.c`, `src/cursor-shape-v1-client-protocol.h` | © 2018 The Chromium Authors, © 2023 Simon Ser | MIT (from [wayland-protocols](https://gitlab.freedesktop.org/wayland/wayland-protocols)) |
| `ext-foreign-toplevel-list-v1` protocol | `protocols/ext-foreign-toplevel-list-v1.xml`, `src/ext-foreign-toplevel-list-v1-protocol.c`, `src/ext-foreign-toplevel-list-v1-client-protocol.h` | © 2018 Ilia Bozhinov, © 2020 Isaac Freund, © 2022 wb9688, © 2023 i509VCB | HPND (from [wayland-protocols](https://gitlab.freedesktop.org/wayland/wayland-protocols)) |
| `ext-image-capture-source-v1` protocol | `protocols/ext-image-capture-source-v1.xml`, `src/ext-image-capture-source-v1-protocol.c`, `src/ext-image-capture-source-v1-client-protocol.h` | © 2022 Andri Yngvason, © 2024 Simon Ser | Expat/MIT (from [wayland-protocols](https://gitlab.freedesktop.org/wayland/wayland-protocols)) |
| `ext-image-copy-capture-v1` protocol | `protocols/ext-image-copy-capture-v1.xml`, `src/ext-image-copy-capture-v1-protocol.c`, `src/ext-image-copy-capture-v1-client-protocol.h` | © 2021-2023 Andri Yngvason, © 2024 Simon Ser | Expat/MIT (from [wayland-protocols](https://gitlab.freedesktop.org/wayland/wayland-protocols)) |

All six XML files keep their original copyright and permission notices. The C
files are generated from those XMLs with `wayland-scanner` and carry the same
MIT, Expat or HPND permission notice in their headers; they may be redistributed
and modified under those terms. MIT, Expat and HPND are all compatible with the
GPL: their code can be included in a GPL-licensed work as long as the original
notices are preserved (which they are; see `debian/copyright`).

## Build and runtime dependencies

Everything below is linked dynamically at build/run time, except `librsvg`,
which gdk-pixbuf loads at runtime as an optional SVG loader module. None of it
is modified or vendored by mbar.

| Library | Used for | License | GPL-3 compatibility |
| --- | --- | --- | --- |
| Wayland (`libwayland-client`, `libwayland-cursor`) | talking to the compositor and cursor fallback | MIT | yes |
| cairo | drawing | LGPL-2.1 or MPL-1.1 | yes (dynamic linking) |
| pango / pangocairo | text layout | LGPL-2.1 | yes (dynamic linking) |
| gdk-pixbuf | loading icons and wallpapers | LGPL-2.1 | yes (dynamic linking) |
| xkbcommon (`libxkbcommon`) | keyboard-key decoding for the task-manager search box | MIT | yes |
| D-Bus (`libdbus-1`) | notifications, tray, dbusmenu | AFL-2.1 or GPL-2.0-or-later | yes (GPL-2+ may be upgraded to GPL-3) |
| Lua (5.3 preferred, or system `lua`) | Lua widgets | MIT | yes |
| librsvg (optional, via gdk-pixbuf) | SVG icons | LGPL-2.1 | yes (loaded by gdk-pixbuf at runtime) |

## Optional runtime programs (not linked)

mbar can invoke these helpers as separate processes; no code from them is
linked into mbar, so their licenses do not affect mbar's own licensing:

| Program | Used for | License |
| --- | --- | --- |
| `grim` | taskbar window-preview fallback when native `ext-image-copy-capture-v1` is unavailable | GPL-3.0 |
| `pw-play` / `paplay` / `aplay` | optional notification sound playback (detached `execvp` chain) | MIT / LGPL-2.1-or-later / GPL-2.0-or-later |
| `pactl` | volume control in the bundled Lua audio examples | LGPL-2.1 |
| `playerctl` | MPRIS control in the bundled `mpris.lua` media widget (optional) | LGPL-2.1-or-later |
| `gdbus` (GLib) | MPRIS fallback in `mpris.lua` when `playerctl` is absent | LGPL-2.1-or-later |
| `rofi` / `gtk-launch` | application launching in the bundled `launcher.lua` widget | MIT / LGPL-2.1-or-later |
| `loginctl` / `systemctl` | session and power actions in the bundled `power.lua` widget | LGPL-2.1-or-later |
| `curl` | weather widget HTTP requests | curl license |
| `nmcli` (NetworkManager) | network status and connection picker in the bundled `network.lua` widget (optional) | GPL-2.0-or-later |

Running a GPL program as a subprocess (or talking to it over IPC/sockets) is
mere aggregation, not linking, so it does not impose the GPL of `grim`/`pactl`
on mbar. If you redistribute mbar without those programs, the optional features
that need them simply degrade gracefully (e.g. previews fall back to app icons).

## Fonts, images and sounds

mbar does not bundle fonts or third-party icon themes. It uses whatever font
names are configured (`JetBrainsMono Nerd Font`, `Symbols Nerd Font`, …) and
whatever icons are installed in the system icon theme; those keep their own
licenses.

The 23 default icon files in `icons/` (see
[Configuration](Configuration.md#icon-files-icons-path) for the full
alphabetical list) are original artwork for this project licensed under the same
GPL-3.0-or-later as the rest of mbar: 16 icons (including `layout.png`) were
generated locally with Qwen-Image-2.1, and the 7 per-layout pane icons
(`layout-*.png`) were drawn as vector shapes for this project.
The 5 built-in notification sound presets in `sounds/` (`default.wav`,
`pop.wav`, `chime.wav`, `bell.wav`, `alert.wav`) are original synthesized WAV
chimes created for this project and licensed under GPL-3.0-or-later.
`docs/screenshot.png` is a screenshot of mbar itself.

## Why GPL-3.0-or-later

- The project is GPL-3.0-or-later; all bundled protocol files keep their
  original MIT, Expat or HPND licenses, with notices preserved.
- LGPL-2.1 libraries are used strictly through dynamic linking, unmodified —
  allowed, and the LGPL's relinking requirement is satisfied because users can
  replace the shared libraries.
- D-Bus is dual-licensed AFL-2.1 / GPL-2.0-or-later; the GPL-2+ option is
  compatible with (and upgradable to) GPL-3.
- No code has been copied from GPL-incompatible projects. All mbar source
  outside `protocols/` is original, written for this project.

If you package mbar, keep the MIT/Expat/HPND notices in `protocols/` and the
generated protocol files, and ship the GPL-3.0 text (the `LICENSE` file).
