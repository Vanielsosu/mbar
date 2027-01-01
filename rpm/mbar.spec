Name:           mbar
Version:        0.10.3
Release:        1%{?dist}
Summary:        Lightweight Wayland status bar for MangoWM
License:        GPL-3.0-or-later
URL:            https://github.com/Vanielsosu/mbar
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  make
BuildRequires:  pkgconfig(wayland-client)
BuildRequires:  pkgconfig(wayland-cursor)
BuildRequires:  pkgconfig(cairo)
BuildRequires:  pkgconfig(pangocairo)
BuildRequires:  pkgconfig(gdk-pixbuf-2.0)
BuildRequires:  pkgconfig(xkbcommon)
BuildRequires:  pkgconfig(dbus-1)
BuildRequires:  lua-devel
Requires:       wayland
Requires:       cairo
Requires:       pango
Requires:       gdk-pixbuf2
Requires:       libxkbcommon
Requires:       dbus-libs
Requires:       lua
Recommends:     grim
Recommends:     librsvg2
Recommends:     webp-pixbuf-loader
Recommends:     NetworkManager
Recommends:     curl
Suggests:       pipewire-utils
Suggests:       pulseaudio-utils
Suggests:       alsa-utils

%description
mbar is a status bar for the MangoWM Wayland compositor, written in C.
It provides widget-based bars (tag list, taskbar with native window previews,
clock with calendar, weather, system monitor, collapsible system tray,
notification centre, custom Lua widgets), rounded panels and container pills,
multiple configurable bars per output, StatusNotifierItem tray support, an
optional notification server with popup toasts and sounds, and a wallpaper
engine.

%prep
%setup -q

%build
%make_build

%install
%make_install PREFIX=/usr

%files
%license LICENSE
/usr/bin/mbar
/usr/share/mbar

%changelog
* Fri Jan 02 2027 mbar contributors <vanielsosu@users.noreply.github.com> - 0.10.3-1
- Starter config presets (minimal, telemetry, dual-monitor) installed in `/usr/share/mbar/presets/` and validated by tests.
- Reload failures surface as local toast notifications: config reload errors and deduplicated Lua widget reload errors, while keeping the previous config.
- Generic wlr-layer-shell mode when no MangoWM IPC socket is available: no backend polling/warning; bundled `lua:ipc_*` widgets support other compositors.
- Docs updated with widget overview, compatibility matrix, presets and reload notices.
- Tests: C 1003, core 108, bytebuf 100, Lua 438; warning-free, ASan/UBSan clean. Packaging, guides and example `config.toml` updated for 0.10.3.

* Tue Dec 29 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.10.2-1
- Wallpaper drag-and-drop from file managers: PNG/JPEG/WebP copied, other convertible formats converted to PNG via ffmpeg, async worker imports with unique atomic names, drag overlay with blurred backdrop/scrim/icon badge and `[wallpaper] drag-n-drop-icon` (global and per-monitor).
- Drop-downs no longer auto-close when the pointer leaves; click- and keyboard-opened popups stay open until dismissed, while hover previews keep `preview-autohide-delay` (`0` disables).
- Fixed drop-worker deadlock by validating magic bytes in the forked child and decoding in the parent.
- Docs updated for drag-and-drop, drop-down behavior and architecture.
- Tests: C 994, core 108, bytebuf 100, Lua 438; warning-free, ASan/UBSan clean. Packaging, guides and example `config.toml` updated for 0.10.2.

* Mon Dec 28 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.10.1-1
- Bar hover tooltips (`tooltip_delay_ms`), universal drop-down keyboard navigation, and opt-in micro-animations (`animations`, `animation_ms`).
- Lua: opt-in Pango markup, inline progress bars/sparklines and sysmon styles; targeted inotify hot-reload (`[lua] hot_reload`, `reload-lua`); shared `_ipc`/`_util` async helpers.
- Runtime control CLI: `mbar --ctl status/reload/reload-lua/bar/dnd/publish/quit`.
- Fixed drop-down flicker/SHM buffer retirement and trimmed oversized black/transparent padding from toplevel previews.
- Wayland protocol sources generated at build time via `wayland-scanner`; sysmon split into store/UI; docs consolidated into Bundled Lua Widgets and CONTRIBUTING added.
- Tests: C 993, core 108, bytebuf 100, Lua 438; warning-free, ASan/UBSan clean. Packaging, guides and example `config.toml` updated for 0.10.1.

* Sat Dec 26 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.10.0-1
- Grouped-card drop-down overhaul with shared palette tokens, sliders, images, action rows, scrolling and hover styling across built-in widgets.
- Sysmon: Overview and Task Manager tabs (search, sorting, grouping, one-second refresh, lazy `/proc` sampling and SIGTERM/SIGKILL actions); up to 256 CPUs with automatic 1–4 core columns.
- Bundled Lua audio/microphone mixers with live sliders, per-stream mute and device routing; MPRIS now-playing cards, artwork cache, seek and controls.
- Declarative Lua drop-down schema and inline bar controls; notification centre, tray, clock and keyboard pickers use the card layout.
- `libxkbcommon` is now an explicit build/runtime dependency in Makefile, packaging metadata, docs and CI.
- Updated build, packaging, guides and example `config.toml` for 0.10.0.

* Fri Dec 25 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.9.0-1
- Unified clock widget replacing separate `date` widget (combined `format`, `alt_format`, `calendar` toggle).
- Rounded floating panels (`round`/`radius`, `margin`/`margin_x`/`margin_y`, 4-sided `border`) and `[pill-NAME]` container pills.
- Native Wayland window previews (`ext-foreign-toplevel-list-v1`, `ext-image-capture-source-v1`, `ext-image-copy-capture-v1`) with LRU capture cache and `grim` fallback.
- Collapsible system tray options (`collapsible`, `collapsed`, `pinned`, `collapse_icon`, `expand_icon`, `toggle_position`, `hide_empty`).
- Notification sounds with bundled WAV presets in `/usr/share/mbar/sounds`, per-urgency overrides, volume, cooldown, hint handling and `sound_cmd`.
- Updated build, packaging, copyright notices and example `config.toml` for 0.9.0.

* Wed Dec 23 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.8.4-1
- Transparency controls (opacity/bg_opacity, dropdown opacity, per-widget bg/radius), upright vertical bars (rotate = false).
- Keyboard layout config follows MangoWM includes/globs; 1-based layout cycling.
- Review fixes: clock second ticks, weather unit F, notification history/max_items and markup stripping, caffeine reload persistence, output hotplug, tray SNI owner/path signal matching, child signal masks, capture cleanup, config validation, non-blocking D-Bus, taskbar icon aspect ratio, CLI handling.
- New Custom IPC (Lua) guide; docs and packaging updated for 0.8.4.
- Tests: C 688, core 100, bytebuf 100, Lua 213, all passing; sanitizer clean.

* Mon Dec 21 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.8.3-1
- Panel menu and quick settings: right-click unused bar space for Reload config, Quick settings (autohide, theme, wallpaper, edit config, reload config & Lua) and `[quick_menu] items` commands.
- Keyboard layout picker: `[widget.keyboard] layouts` / `mango_config`, auto-read from MangoWM `xkb_rules_layout`; click/scroll cycling and layout drop-down.
- Cursor shapes via `wp_cursor_shape_v1` with `wl_cursor` fallback; global removal and teardown cleanup.
- Minimal example `config/config.toml` (taglist, taskbar, date, clock, tray, notifications/toasts); docs/wiki updated for panel menu and keyboard picker.
- Hardening and fixes across StateBus, D-Bus glue, tray/SNI validation, notifications, icon cache, clock/weather/sysmon parsing, Lua coercion/cleanup, nmcli fields, audio quoting and capture temp files.
- Tests: C 648, core 100, bytebuf 100, Lua 213, all passing; sanitizer clean.

* Sat Dec 19 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.8.2-1
- Vertical bars (`position = left|right`, optional `width` 8..512) with rotated content, input mapping, damage, autohide and drop-down placement.
- Taglist workspace previews (`preview`, `preview_delay_ms`, `preview-autohide-delay`, `preview_width`): minimap with window rects/icons, tiled/floating/focused state and minimized strip.
- Taskbar preview hover priority, `preview-autohide-delay`, restore minimized; tray menu anchoring, hidden dbusmenu rows skipped, path-form SNI addresses resolved.
- Notifications: correct image-data/icon_data decoding, replacement keeps id, popup expiry fix, icon-cache cleanup; Lua watch/async process-group teardown, redraw-on-change, `tick_ms = 0`; weather pipe + cpu_temp sysfs; lifecycle/leak fixes.
- Docs/wiki de-duplicated; tests C 320, core 100, bytebuf 100, Lua 203, passing; sanitizer clean.

* Fri Dec 18 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.8.1-1
- CI portability fixes for Ubuntu 24.04: guard PANGO_WRAP_NONE for Pango 1.52 (fallback PANGO_WRAP_WORD_CHAR); fix clock/date/keyboard format-truncation warnings.
- Install librsvg2-common in CI/release workflows for SVG icon loading; recommend librsvg2.
- Release workflow verified end-to-end on v0.8.1; no behaviour changes; tests unchanged (C 271, core 100, bytebuf 100, Lua 203).

* Fri Dec 18 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.8.0-1
- Reactor event loop (signalfd, timerfd, min-heap timers, dynamic fds); D-Bus watch/timeout glue.
- Arena-backed ConfigArena with transactional SIGHUP reload and diff-based service updates.
- StateBus topic subscriptions with selective widget redraw and partial Wayland damage.
- Bar split into pure layout engine / autohide state machine / dropdown; headless tests.
- Lua: per-widget upvalue contexts and module environments, scriptable StateBus (mbar.subscribe/publish),
  unified dynamic dropdown items, heap ByteBuf exec_async output, dynamic monitor/client caps.
- Internal static archives (core/gfx/wayland/services) and CompositorBackend seam (MangoWM backend).
- Normalize pointer wheel direction: Wayland positive-down axis maps to the documented delta > 0 = scroll up convention (scroll down lowers volume).
- Tests: 271 C checks, 100 core checks, 100 bytebuf checks, 203 Lua checks; sanitizer clean.

* Fri Dec 18 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.7.0-1
- Dynamic Lua text styling via `M.text` tables (`fg`, `bg`, pill options
  `bg_radius`, `bg_margin_x`, `bg_margin_y`).
- Recoverable Lua errors: placeholder `!<name>`, exponential retry backoff
  (1 s..30 s) with module reload from disk.
- `SIGHUP` reloads the config file and Lua modules in place (bars recreated;
  compositor state, tray, notifications and wallpaper kept).
- `panel.exec_async(cmd, cb)` non-blocking shell commands; dynamic widget
  lists, Lua registry, watch/exec arrays, poll fds and tray items.
- Split `tray_icon.c` and `lua_children.c` out of `tray.c`/`lua_widget.c`.
- New Backends guide page (MangoWM IPC + Wayland-standard scope); GitHub
  Actions CI and tag release workflows; docs/tests updated.
* Tue Dec 16 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.6.1-1
- Event-driven Lua widgets: `panel.watch(cmd, callback)` helper watches (max 8
  per widget, respawn 2 s after exit, polling remains as fallback); audio
  modules watch `pactl subscribe`, network watches `nmcli monitor`, MPRIS
  watches `playerctl -F status`.
- Audio/microphone widgets change the default sink/source volume by ±5% on
  scroll; MPRIS picks the best active player (Playing > Paused, respects
  `player` and the drop-down switch); launcher precedence `cmd` > `launcher`
  (+ `launcher_args`) > `rofi -show drun`; hello drop-down; timestamp-based
  pomodoro timer.
- Toasts draw notification icons at 32 px (circular raw `image-data` avatars);
  the notification centre draws 28 px avatars and wraps the body to two lines.
- Bar `hover_margin_x`/`hover_margin_y` and `pill_margin_x`/`pill_margin_y`
  (0..32), plus per-widget pill margins for taglist, taskbar and caffeine.
- `--log FILE` / `--log=FILE` timestamped `[WARN]`/`[INFO]`/`[MEM]` logging:
  startup/shutdown, memory every 30 minutes and on `SIGUSR1`, icon-cache/Lua
  memory line, 2 MiB rotation to `<file>.1`.
- 11 per-module wiki pages, updated Lua/Configuration/Widgets/Notifications/
  Toasts docs, `--log` docs and guide; version 0.6.1.
* Tue Dec 16 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.6.0-1
- Taskbar and tray icon sizing/centring fixes; icon files are rendered at the
  requested size, tray SNI pixmaps are scaled, premultiplied and centred.
- Event-driven compositor state via mmsg watch streams (all-monitors,
  all-clients, keyboardlayout); polling stays as a fallback.
- Bar hover pill (`hover`, `hover_bg`, `hover_radius`) and optional inner edge
  borders (`border_top`, `border_bottom`, `border_color`, `border_width`).
- Taglist and taskbar underlines, taglist borders, tray item hover highlight,
  Lua drop-down row hover (`hover_bg`); scroll goes only to the widget under
  the pointer; autohide bars stay visible while a drop-down is open; the
  centered section no longer overlaps the side sections.
- New Lua modules: mpris.lua (MPRIS media widget), launcher.lua (application
  launcher), power.lua (session/power menu); four new default icons (play,
  pause, launcher, power).
- Keyboard widget updates arrive from the watch stream and the clock ticks on
  wall-clock minute boundaries.
* Tue Dec 15 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.5.2-1
- Custom icon files: `[general] icons-path` and `icon = "name"` per widget.
- Default icon set (caffeine, keyboard, wifi, ethernet, offline, bell, volume,
  mute, mic, mic_mute, app) installed to /usr/share/mbar/icons.
- Lua widgets can return an icon file name via M.icon(); audio and network
  examples use the default icons.
- Notifications widget renders the bell icon file with an unread counter.
- Tests cover named icons, icons-path parsing and module icon names.

* Sun Dec 13 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.5.1-1
- Keyboard layout indicator widget.
- NetworkManager Lua module (network.lua) with connection drop-down.
- Test suite: C unit tests and offline Lua module tests (make test).
- Docs and wiki updated for 0.5.1.

* Sun Dec 13 2026 mbar contributors <vanielsosu@users.noreply.github.com> - 0.5.0-1
- Taskbar hover previews and compact menu when no preview is available
- Application icons via .desktop entries and Steam library artwork
- Fix clock wall time, wallpaper shift on autohide, drop-down Pango layout
- Caffeine widget, audio Lua widgets, docs/ARCHITECTURE.md
