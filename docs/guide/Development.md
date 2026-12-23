# Development

The 0.8.x architecture (Reactor, StateBus, ConfigArena, bar split, Lua host,
static archives, `CompositorBackend` seam) is described in
[Architecture](../ARCHITECTURE.md), with the phased change history in
[SPEC sections 12.16–12.19](../SPEC.md).

## Layout

| Path | Contents |
|---|---|
| `src/main.c` | thin CLI (`-c`, `-p`, `-v`, `--log`); creates the app |
| `src/version.h` | `MBAR_VERSION` |
| `src/core/app.c/.h` | `struct App`: bars/monitors/clients dynamic arrays, notification, toast, tray, wallpaper, StateBus, watcher streams, timers, signalfd; startup, SIGHUP diff-based reload, teardown |
| `src/core/reactor.c/.h` | unified event loop: one poll, signalfd, timerfd + min-heap timers, extra pollfds, `prepare`/`after`/`cancel` hooks, `reactor_now_ms()` |
| `src/core/arena.c/.h` | bump/arena allocator (16-byte aligned, 16 KiB blocks) |
| `src/core/statebus.c/.h` | topic subscription registry (`monitors`, `clients`, `keyboard`, `tray`, `notify`, `theme`, `config`, `all`) and selective publish |
| `src/core/bytebuf.c/.h` | heap-grown byte buffer (doubling from 64; used by `exec_async`) |
| `src/core/dbus_glue.c/.h` | libdbus watch/timeout glue into the Reactor (notify and tray connections) |
| `src/config.c/.h` | TOML-subset parser, validation, arena-backed transactional loading and `config_diff` |
| `src/platform/backend.h` | `CompositorBackend` vtable seam and NULL-safe inline wrappers |
| `src/platform/mango_ipc.c/.h` | MangoWM IPC transport (`mmsg` queries, dispatch, watch streams), `IpcMonitor`/`IpcClient`/`IpcTag` model and parsers, `"mango"` backend |
| `src/wayland.c/.h` | one wl_display, outputs, layer-shell surfaces, popups, shm buffers, pointer/keyboard input, partial damage commits |
| `src/bar.c/.h` + `src/bar_internal.h` | bar coordinator: surface, layout, render, event routing, selective redraw |
| `src/bar_layout.c/.h` | pure layout engine (left/center/right, deterministic center shrink, hit-testing) |
| `src/bar_autohide.c/.h` | pure autohide state machine |
| `src/bar_dropdown.c/.h` | drop-down popup surface lifecycle and grab |
| `src/widget.c/.h` + `src/widgets/` | widget framework (factory, descriptor table, `WidgetOps.topics`, `ops->init`) and built-in widgets |
| `src/render.c/.h`, `src/theme.c/.h` | cairo/pango helpers, colour parsing, image loading, theme |
| `src/icon.c/.h` | icon-theme lookup with cache |
| `src/tray.c/.h` + `src/tray_icon.c` + `src/dbusmenu.c/.h` | StatusNotifierWatcher host / observer, SNI metadata/icon resolution, `com.canonical.dbusmenu` menus |
| `src/capture.c/.h` | screen-region capture for taskbar previews (uses `grim`) |
| `src/notify.c/.h` + `src/toast.c/.h` | notification server, history, popup toasts (self-contained config copies) |
| `src/wallpaper.c/.h` | wallpaper engine |
| `src/lua_widget.c/.h` + `src/lua_widget_internal.h` + `src/lua_children.c` | Lua host: per-widget upvalue context, per-widget environment, dynamic widget registry/drop-down rows/subscriptions, non-blocking child processes (`panel.exec`/`watch`/`exec_async`), `mbar.subscribe`/`publish` |
| `protocols/` | bundled `wlr-layer-shell` and `idle-inhibit` protocol XML (MIT) |
| `docs/SPEC.md` | implementation specification (contracts, requirements) |
| `docs/guide/` | this user guide (also published as the GitHub wiki); includes [Backends](Backends.md) scope |
| `.github/workflows/` | GitHub Actions: CI build/tests + ASan/UBSan job, tag release artifacts |
| `modules/` | bundled Lua widget examples |
| `tests/` | C unit tests (`tests/test_unit.c`), `core_selftest.c` (arena + reactor), `bytebuf_selftest.c`, fixtures (`tests/fixtures/`) and offline Lua module tests (`tests/lua/test_modules.lua`) |

## Build and test

```sh
make                    # build ./mbar from libmbar_*.a archives
make clean && make      # warning-free rebuild
make test               # C unit, core/bytebuf selftests + offline Lua module tests
./mbar -v
./mbar -p -c config/config.toml
```

The build produces four internal static archives — `libmbar_core.a`
(`src/core/*`, `src/config.c`, `src/log.c`), `libmbar_gfx.a` (`render`,
`theme`, `icon`, `capture`), `libmbar_wayland.a` (`wayland`, `mango_ipc`,
`xdg-popup-stub`, generated protocols), `libmbar_services.a` (`notify`, `toast`,
`tray`, `tray_icon`, `dbusmenu`, `wallpaper`) — and links the UI objects
(`src/main.c`, `bar*`, `widget`, `lua*`, `widgets/*`) against them with
`-Wl,--start-group … -Wl,--end-group`. `make clean` removes the archives and
object files.

Header dependencies are generated per object with `-MMD -MP` and included with
`-include $(DEPS)`, so editing a header rebuilds only the objects that include
it (the old full-rebuild `HDR` variable is gone). `.gitignore` ignores `*.d` and
`*.a`.

Test inventory: C `tests/test_unit` (320 checks), `tests/core_selftest`
(100 checks), `tests/bytebuf_selftest` (100 checks), and Lua
`tests/lua/test_modules.lua` (203 checks). `make test` runs all of them.

Live smoke test inside a MangoWM session:

```sh
./mbar -c config/config.toml &
mmsg get all-layers                      # should list "mbar" layers
grim -g "0,0 2560x40" bar.png            # screenshot the bar
```

Input can be tested without touching a mouse by injecting pointer events with a
small `wlr_virtual_pointer` client (absolute motion + button), then verify with
`mmsg get focusing-client`, `mmsg get all-monitors` or screenshots.

## Packaging

```sh
make dist      # reproducible source tarball: mbar-<version>.tar.gz
make pkg       # Arch package via makepkg (isolated in .package/)
make deb       # Debian package via dpkg-buildpackage + debian/
make rpm       # RPM via rpmbuild + rpm/mbar.spec
make packages  # all three
```

`make pkg` isolates makepkg from the project `src/` directory (makepkg uses
`./src` as its source dir). The tarball is reproducible (fixed ownership,
mtimes, entry order), so its checksum can be pinned in `PKGBUILD`.

Version lives in `Makefile` (`VERSION`), `PKGBUILD` (`pkgver`), `rpm/mbar.spec`
(`Version`), `packaging/nfpm.yaml` (`version`), `debian/changelog` and
`src/version.h` (`MBAR_VERSION`).

## Continuous integration

GitHub Actions workflows live in `.github/workflows/`:

- `ci.yml` (push to `main`, pull requests, manual): warning-free build,
  `make test` (C, core/bytebuf selftests and Lua module tests),
  `./mbar -v` and `./mbar -p -c config/config.toml`; a second job builds and
  runs the tests with `make SANITIZE=1` (ASan/UBSan). Both jobs run on Ubuntu
  24.04 (Pango 1.52, GCC 13) and install `librsvg2-common` for SVG icon tests.
- `release.yml` (tag push `v*`): checks `VERSION` matches the tag, builds
  `make dist`, `.deb`/`.rpm` (nfpm) and the Arch package (in an
  `archlinux:base-devel` container), writes `SHA256SUMS` and publishes a GitHub
  Release.

Local sanitizer run:

```sh
make SANITIZE=1 clean && make SANITIZE=1
ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
make SANITIZE=1 test
```

The 0.8.1 release passed these runs in CI on Ubuntu 24.04 (Pango 1.52,
GCC 13) and was built locally with the sanitizer clean and a normal
warning-free build; the 0.8.0 refactor was also verified with live bar checks
(taglist/taskbar/keyboard/clock/date, partial-damage redraws, drop-down and
autohide, and Lua modules using custom StateBus topics plus
`panel.watch`/`panel.exec_async`). The 0.8.2 release adds vertical bar and
preview geometry tests (C 320) and was verified locally with a warning-free
build, `make test`, and the ASan/UBSan suite; see [SPEC](../SPEC.md) section
12.18 for the change list. The 0.8.3 release adds panel-menu and keyboard
layout-picker tests (C 648, core 100, bytebuf 100, Lua 213) and was verified
locally with a warning-free build, `make test`, the ASan/UBSan suite, and a
live bar check including the vertical (`left`/`right`) sidebar configuration;
see [SPEC](../SPEC.md) section 12.19 for the change list. The 0.8.4 release
adds transparency controls, upright vertical bars, keyboard-layout includes and
the review fixes (C 688, core 100, bytebuf 100, Lua 213); it was verified with
a warning-free build, `make test` and the ASan/UBSan suite; see [SPEC](../SPEC.md)
section 12.20.

Runtime diagnostics: `--log FILE`, memory reports every 30 min and on
`SIGUSR1` (see [Configuration](Configuration.md#diagnostics-and-file-logging---log));
live reload with `SIGHUP` (see [Configuration](Configuration.md#reloading-sighup)).

## Code style

C11, `-Wall -Wextra` clean, no external GUI toolkit. Wayland objects are
destroyed explicitly; shm buffers are double-buffered per surface. Widgets get
`ops` vtable, options via `[widget.<type>]`, colours via `#RRGGBBAA`.
