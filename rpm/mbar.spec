Name:           mbar
Version:        0.5.2
Release:        1%{?dist}
Summary:        Lightweight Wayland status bar for MangoWM
License:        GPL-3.0-or-later
URL:            https://github.com/Vanielsosu/mbar
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  make
BuildRequires:  pkgconfig(wayland-client)
BuildRequires:  pkgconfig(cairo)
BuildRequires:  pkgconfig(pangocairo)
BuildRequires:  pkgconfig(gdk-pixbuf-2.0)
BuildRequires:  pkgconfig(dbus-1)
BuildRequires:  lua-devel
Requires:       wayland
Requires:       cairo
Requires:       pango
Requires:       gdk-pixbuf2
Requires:       dbus-libs
Requires:       lua
Recommends:     grim
Recommends:     NetworkManager

%description
mbar is a status bar for the MangoWM Wayland compositor, written in C.
It provides widget-based bars (tag list, taskbar, clock with calendar,
date, weather, system monitor, system tray, notification centre, custom
Lua widgets), multiple configurable bars per output, StatusNotifierItem
tray support, an optional notification server with popup toasts, and a
wallpaper engine.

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
