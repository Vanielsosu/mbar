# Development

## Layout

| Path | Contents |
|---|---|
| `src/main.c` | CLI, init/shutdown, event loop |
| `src/wayland.c/.h` | one wl_display, outputs, layer-shell surfaces, popups, shm buffers, pointer/keyboard input |
| `src/bar.c/.h` | a bar: widget layout, cairo surface, drop-down management, autohide |
| `src/widget.c/.h` + `src/widgets/` | widget framework and built-in widgets |
| `src/config.c/.h` | TOML-subset parser and validation |
| `src/ipc.c/.h` | MangoWM IPC: queries, dispatch, live watch streams |
| `src/render.c/.h` | cairo/pango helpers, colour parsing, image loading |
| `src/icon.c/.h` | icon-theme lookup with cache |
| `src/tray.c/.h` + `src/tray_icon.c` + `src/dbusmenu.c/.h` | StatusNotifierWatcher host / observer, SNI metadata/icon resolution, `com.canonical.dbusmenu` menus |
| `src/capture.c/.h` | screen-region capture for taskbar previews (uses `grim`) |
| `src/notify.c/.h` + `src/toast.c/.h` | notification server, history, popup toasts |
| `src/wallpaper.c/.h` | wallpaper engine |
| `src/lua_widget.c/.h` + `src/lua_children.c` | custom Lua widgets: lifecycle/styling/drop-down and non-blocking child processes (`panel.exec`/`watch`/`exec_async`) |
| `protocols/` | bundled `wlr-layer-shell` and `idle-inhibit` protocol XML (MIT) |
| `docs/SPEC.md` | implementation specification (contracts, requirements) |
| `docs/guide/` | this user guide (also published as the GitHub wiki); includes [Backends](Backends.md) scope |
| `.github/workflows/` | GitHub Actions: CI build/tests + ASan/UBSan job, tag release artifacts |
| `modules/` | bundled Lua widget examples |
| `tests/` | C unit tests (`tests/test_unit.c`) and offline Lua module tests (`tests/lua/test_modules.lua`) |

## Build and test

```sh
make                    # build ./mbar
make clean && make      # warning-free rebuild
make test               # C unit tests + offline Lua module tests
./mbar -v
./mbar -p -c config/config.toml
```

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
`src/main.c` (`VERSION`).

## Continuous integration

GitHub Actions workflows live in `.github/workflows/`:

- `ci.yml` (push to `main`, pull requests, manual): warning-free build,
  `make test`, `./mbar -v` and `./mbar -p -c config/config.toml`; a second job
  builds and runs the tests with `make SANITIZE=1` (ASan/UBSan).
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

Runtime diagnostics: `--log FILE`, memory reports every 30 min and on
`SIGUSR1` (see [Configuration](Configuration.md#diagnostics-and-file-logging---log));
live reload with `SIGHUP` (see [Configuration](Configuration.md#reloading-sighup)).

## Code style

C11, `-Wall -Wextra` clean, no external GUI toolkit. Wayland objects are
destroyed explicitly; shm buffers are double-buffered per surface. Widgets get
`ops` vtable, options via `[widget.<type>]`, colours via `#RRGGBBAA`.
