CC ?= gcc
PREFIX ?= /usr/local
VERSION := 0.7.0

PKGS := cairo pangocairo gdk-pixbuf-2.0 wayland-client dbus-1
LUA_PKG := $(shell pkg-config --exists lua5.3 && echo lua5.3 || echo lua)
PKGS += $(LUA_PKG)

CFLAGS := -Wall -Wextra -O2 -g -std=c11 -D_GNU_SOURCE -Isrc \
          $(shell pkg-config --cflags $(PKGS))
LIBS := $(shell pkg-config --libs $(PKGS)) -lm

# `make SANITIZE=1` builds with AddressSanitizer + UndefinedBehaviorSanitizer.
# Used by the GitHub Actions sanitizer job (`make SANITIZE=1 test`).
ifeq ($(SANITIZE),1)
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
LIBS += -fsanitize=address,undefined
endif

SRC := src/main.c src/core/arena.c src/core/bytebuf.c src/core/reactor.c src/core/statebus.c src/core/dbus_glue.c src/core/app.c \
       src/bar.c src/bar_layout.c src/bar_autohide.c src/bar_dropdown.c \
       src/widget.c src/config.c src/ipc.c src/log.c \
       src/render.c src/theme.c src/capture.c src/wayland.c src/icon.c src/notify.c src/toast.c src/tray.c src/tray_icon.c \
       src/dbusmenu.c \
       src/wallpaper.c src/lua_widget.c src/lua_children.c src/widgets/taglist.c src/widgets/taskbar.c \
       src/widgets/tray.c src/widgets/clock.c src/widgets/date.c \
       src/widgets/weather.c src/widgets/sysmon.c \
       src/widgets/notifications.c src/widgets/caffeine.c \
       src/widgets/keyboard.c src/xdg-popup-stub.c \
       src/wlr-layer-shell-unstable-v1-protocol.c \
       src/idle-inhibit-unstable-v1-protocol.c
OBJ := $(SRC:.c=.o)
BIN := mbar

# Unit-test binary: plain assert-style tests, no external framework.
TESTBIN := tests/test_unit
TEST_SRC := src/config.c src/core/arena.c src/core/bytebuf.c src/core/statebus.c src/bar_layout.c src/bar_autohide.c \
            src/icon.c src/ipc.c src/render.c src/theme.c src/log.c
CORETEST := tests/core_selftest
BYTETEST := tests/bytebuf_selftest

# Header dependencies are generated per object (-MMD -MP): editing a header
# rebuilds only the objects/tests that include it, so struct layout edits
# never leave stale objects behind without forcing a full rebuild.
DEPS := $(OBJ:.o=.d) tests/test_unit.d $(CORETEST).d $(BYTETEST).d

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(TESTBIN): tests/test_unit.c $(TEST_SRC)
	$(CC) $(CFLAGS) -MMD -MP -o $@ $^ $(LIBS)

# Standalone checks for the core arena allocator and reactor event loop.
$(CORETEST): tests/core_selftest.c src/core/arena.c src/core/reactor.c
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/core_selftest.c src/core/arena.c src/core/reactor.c $(LIBS)

# Standalone checks for the heap byte buffer (core/bytebuf.c).
$(BYTETEST): tests/bytebuf_selftest.c src/core/bytebuf.c
	$(CC) $(CFLAGS) -MMD -MP -o $@ tests/bytebuf_selftest.c src/core/bytebuf.c $(LIBS)

# Build everything, then run the C unit tests and the Lua module contract
# tests. Idempotent: safe to run twice in a row without a full rebuild.
test: $(BIN) $(TESTBIN) $(CORETEST) $(BYTETEST)
	./$(TESTBIN)
	./$(CORETEST)
	./$(BYTETEST)
	@LUA=$$(command -v lua5.3 || command -v lua); \
	if [ -z "$$LUA" ]; then \
	  echo "make test: no lua5.3/lua interpreter found"; exit 1; \
	fi; \
	"$$LUA" tests/lua/test_modules.lua

# `rm -f $(BIN)` guards against a directory with the same name (e.g. a nested
# git clone inside a checkout that is itself called "mbar").
clean:
	rm -f $(OBJ) $(TESTBIN) $(CORETEST) $(BYTETEST) $(DEPS)
	@if [ -f $(BIN) ]; then rm -f $(BIN); fi

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)
	install -Dm644 config/config.toml $(DESTDIR)$(PREFIX)/share/mbar/config.toml
	install -d $(DESTDIR)$(PREFIX)/share/mbar/modules
	install -m644 modules/*.lua $(DESTDIR)$(PREFIX)/share/mbar/modules/
	install -d $(DESTDIR)$(PREFIX)/share/mbar/icons
	install -m644 icons/*.png $(DESTDIR)$(PREFIX)/share/mbar/icons/

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN)
	rm -f $(DESTDIR)$(PREFIX)/share/mbar/config.toml
	rm -rf $(DESTDIR)$(PREFIX)/share/mbar/modules
	rm -rf $(DESTDIR)$(PREFIX)/share/mbar/icons

DISTNAME := $(BIN)-$(VERSION)
DISTFILE := $(DISTNAME).tar.gz

# Reproducible source tarball: fixed ownership, mtimes and entry order, so the
# archive can be checksum-pinned in PKGBUILD and nfpm.yaml.
dist: clean
	rm -rf $(DISTNAME) $(DISTFILE)
	mkdir -p $(DISTNAME)
	cp -a Makefile README.md LICENSE .gitignore .github config icons modules protocols src \
	      tests docs debian rpm packaging $(DISTNAME)/
	# Normalise permissions: a git checkout creates 644/755 files, while a
	# local working tree may be 600/700, and tar records the modes, so the
	# archive would not be reproducible across checkouts.
	chmod -R u+rwX,go+rX,go-w $(DISTNAME)
	# ustar (not gnu) keeps the archive identical across checkouts: GNU tar's
	# own format stores atime/ctime, which differ between a git clone and a
	# working tree, so a checksum pinned in PKGBUILD would not match.
	tar --sort=name --mtime='@0' --owner=0 --group=0 --numeric-owner \
	    --format=ustar -cf - $(DISTNAME) | gzip -9n > $(DISTFILE)
	rm -rf $(DISTNAME)

# `makepkg` extracts sources into ./src (clobbering this project's src/):
# run it from a scratch directory holding only the tarball and PKGBUILD.
#
# PKGBUILD downloads the released tarball, so this target works with the
# local tarball only while its checksum matches (it is reproducible).
pkg: dist
	rm -rf .package
	mkdir -p .package
	cp PKGBUILD $(DISTFILE) .package/
	cd .package && makepkg -f --noconfirm
	cp .package/*.pkg.tar.zst .
	rm -rf .package

# Debian package (needs dpkg-dev: dpkg-buildpackage, debhelper).
deb: dist
	@command -v dpkg-buildpackage >/dev/null 2>&1 || { \
	  echo "make deb: dpkg-buildpackage not found"; \
	  echo "  install dpkg-dev+debhelper, or use: nfpm package -f packaging/nfpm.yaml -p deb"; \
	  exit 1; }
	rm -rf .debbuild && mkdir -p .debbuild
	tar -xzf $(DISTFILE) -C .debbuild
	cd .debbuild/$(DISTNAME) && dpkg-buildpackage -b -uc -us
	cp .debbuild/*.deb .
	rm -rf .debbuild

# RPM package (needs rpm-build: rpmbuild).
rpm: dist
	@command -v rpmbuild >/dev/null 2>&1 || { \
	  echo "make rpm: rpmbuild not found"; \
	  echo "  install rpm-build, or use: nfpm package -f packaging/nfpm.yaml -p rpm"; \
	  exit 1; }
	rm -rf .rpmbuild && mkdir -p .rpmbuild/SOURCES .rpmbuild/SPECS .rpmbuild/BUILD .rpmbuild/RPMS
	cp $(DISTFILE) .rpmbuild/SOURCES/
	cp rpm/mbar.spec .rpmbuild/SPECS/
	rpmbuild --define "_topdir $(CURDIR)/.rpmbuild" -bb .rpmbuild/SPECS/mbar.spec
	cp .rpmbuild/RPMS/*/*.rpm .
	rm -rf .rpmbuild

packages: pkg deb rpm

# Generated header dependencies (missing .d files are silently ignored on a
# fresh checkout; `-MP` adds empty targets so removed headers don't break make).
-include $(DEPS)

.PHONY: all clean install uninstall dist pkg deb rpm packages test
