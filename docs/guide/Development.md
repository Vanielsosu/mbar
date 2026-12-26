# Development

The 0.9.x architecture (Reactor, StateBus, ConfigArena, bar split, Lua host,
static archives, `CompositorBackend` seam, pill containers, native capture
cache, notification sounds) is described in
[Architecture](../ARCHITECTURE.md), with the phased change history in
[SPEC sections 12.16–12.22](../SPEC.md).

## Layout

High-level directory layout — see [Architecture](../ARCHITECTURE.md#source-tree)
for the complete file-by-file tree and static-archive breakdown:

| Path | Contents |
|---|---|
| `src/main.c`, `src/version.h` | thin CLI entry point (flags documented in [Installation](Installation.md#configuration)) and `MBAR_VERSION` (`0.10.0`) |
| `src/core/` | `app`, `reactor` event loop, `arena` allocator, `statebus`, `bytebuf`, `dbus_glue` |
| `src/platform/` | `CompositorBackend` vtable seam (`backend.h`) and MangoWM IPC socket backend (`mango_ipc.{c,h}`) |
| `src/bar*.c`, `src/widget.{c,h}` | bar coordinator, pure layout/autohide engines, `src/bar_dropdown.c` (declarations in `src/bar_internal.h`), widget factory |
| `src/widgets/` | built-in widgets (`taglist`, `taskbar`, `tray`, `clock`, `pill`, `weather`, `sysmon`, `notifications`, `caffeine`, `keyboard` + `keyboard_parse.c`) |
| `src/lua_*.c` | Lua host, per-widget environments, drop-down rows, StateBus API, child processes (`exec`/`watch`/`exec_async`) |
| `src/` (services & gfx) | `config`, `log`, `wayland`, `render`, `theme`, `icon`, `capture`, `capture_cache`, `notify`, `toast`, `tray`/`dbusmenu`, `wallpaper`, generated Wayland protocols |
| `protocols/` | bundled `wlr-layer-shell-unstable-v1`, `idle-inhibit-unstable-v1`, `cursor-shape-v1` (MIT), `ext-foreign-toplevel-list-v1` (HPND), `ext-image-capture-source-v1` and `ext-image-copy-capture-v1` (Expat/MIT) protocol XMLs |
| `modules/` | shared helpers (`_util.lua`, `_pactl.lua`) and 12 bundled Lua widget modules |
| `icons/`, `sounds/`, `config/` | 23 bundled PNG icons, 5 synthesized notification WAV presets, and the minimal example `config/config.toml` |
| `tests/` | C unit tests (`test_unit.c`), `core_selftest.c`, `bytebuf_selftest.c`, fixtures and offline Lua tests (`lua/test_modules.lua`) |
| `docs/` | implementation specification ([SPEC.md](../SPEC.md)), [Architecture](../ARCHITECTURE.md) and this user guide (`docs/guide/`) |
| `debian/`, `rpm/`, `packaging/`, `PKGBUILD` | Debian, RPM, `nfpm` and Arch Linux packaging metadata |
| `.github/workflows/` | GitHub Actions: CI build/tests + ASan/UBSan job, tag release artifacts |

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
`theme`, `icon`, `capture`, `capture_cache`), `libmbar_wayland.a` (`wayland`,
`mango_ipc`, `xdg-popup-stub`, generated layer-shell, idle-inhibit,
cursor-shape and `ext-*` capture/toplevel protocols), `libmbar_services.a`
(`notify`, `toast`, `tray`, `tray_icon`, `dbusmenu`, `wallpaper`) — and links
the UI objects (`src/main.c`, `bar*`, `widget`, `lua*`, `widgets/*` including
`pill.c`) against them with `-Wl,--start-group … -Wl,--end-group`. `make clean`
removes the archives and object files.

Header dependencies are generated per object with `-MMD -MP` and included with
`-include $(DEPS)`, so editing a header rebuilds only the objects that include
it (the old full-rebuild `HDR` variable is gone). `.gitignore` ignores `*.d` and
`*.a`.

`make test` builds and runs all four suites (`tests/test_unit`,
`tests/core_selftest`, `tests/bytebuf_selftest`, and
`tests/lua/test_modules.lua`); release check counts are recorded in
[README.md](../../README.md) and [SPEC](../SPEC.md).

Live smoke test inside a MangoWM session (`mmsg` below is MangoWM's optional CLI
helper for inspecting compositor state; mbar itself talks to MangoWM over
direct AF_UNIX IPC and never spawns `mmsg`):

```sh
./mbar -c config/config.toml &
mmsg get all-layers                      # should list "mbar" layers
grim -g "0,0 2560x40" bar.png            # screenshot the bar
```

Input can be tested without touching a mouse by injecting pointer events with a
small `wlr_virtual_pointer` client (absolute motion + button), then verify with
MangoWM's `mmsg get focusing-client`, `mmsg get all-monitors` or screenshots.

## Packaging

| Command | Result | Requirements |
|---|---|---|
| `make dist` | reproducible source tarball (`mbar-<version>.tar.gz`) | `tar`, `gzip` |
| `make pkg` | Arch `.pkg.tar.zst` via `makepkg` (isolated in `.package/`) | `base-devel`, `pacman` |
| `make deb` | Debian `.deb` via `dpkg-buildpackage` + `debian/` | `dpkg-dev`, `debhelper` |
| `make rpm` | RPM `.rpm` via `rpmbuild` + `rpm/mbar.spec` | `rpm-build` |
| `make packages` | all three native packages (`pkg`, `deb`, `rpm`) | all of the above |
| `nfpm package -f packaging/nfpm.yaml -p deb` / `-p rpm` | `.deb` / `.rpm` without distro build tools | `nfpm` |

`make pkg` isolates makepkg from the project `src/` directory (makepkg uses
`./src` as its source dir). The tarball is reproducible (fixed ownership,
mtimes, entry order), so its checksum is pinned in `PKGBUILD` for the released
tarball. `make pkg` works from a checkout only while `sha256sums` matches its
own `make dist` output: on unreleased `main`, run `make dist`, update the pin
from `sha256sum mbar-<version>.tar.gz`, then `make pkg`. The release workflow
checks the pin against the tag's tarball. For end-user installation steps, see
[Installation](Installation.md).

Version lives in `Makefile` (`VERSION`), `PKGBUILD` (`pkgver`), `rpm/mbar.spec`
(`Version`), `packaging/nfpm.yaml` (`version`), `debian/changelog`,
`src/version.h` (`MBAR_VERSION`) and the `config/config.toml` header comment
(currently `0.10.0`); release docs (README, Installation, Backends, SPEC
changelog) use the same version in sections and artifact names.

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

Release verification notes and per-release test counts live in
[SPEC sections 12.16–12.22](../SPEC.md) and [README.md](../../README.md).

Runtime diagnostics: see [Installation](Installation.md#configuration) for CLI
flags (`--log FILE`, `-p`, etc.),
[Configuration](Configuration.md#diagnostics-and-file-logging---log) for memory
reports (`SIGUSR1`), and [Configuration](Configuration.md#reloading-sighup) for
live reload (`SIGHUP`).

## Code style

C11, `-Wall -Wextra` clean, no external GUI toolkit. Wayland objects are
destroyed explicitly; shm buffers are double-buffered per surface. Widgets get
`ops` vtable, options via `[widget.<type>]`, colours via `#RRGGBBAA`.
