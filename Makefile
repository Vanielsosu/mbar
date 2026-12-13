CC ?= gcc
PREFIX ?= /usr/local
VERSION := 0.2.2

PKGS := cairo pangocairo gdk-pixbuf-2.0 wayland-client dbus-1
LUA_PKG := $(shell pkg-config --exists lua5.3 && echo lua5.3 || echo lua)
PKGS += $(LUA_PKG)

CFLAGS := -Wall -Wextra -O2 -g -std=c11 -D_GNU_SOURCE -Isrc \
          $(shell pkg-config --cflags $(PKGS))
LIBS := $(shell pkg-config --libs $(PKGS)) -lm

SRC := src/main.c src/bar.c src/widget.c src/config.c src/ipc.c \
       src/render.c src/wayland.c src/icon.c src/notify.c src/toast.c src/tray.c \
       src/wallpaper.c src/lua_widget.c src/widgets/taglist.c src/widgets/taskbar.c \
       src/widgets/tray.c src/widgets/clock.c src/widgets/date.c \
       src/widgets/weather.c src/widgets/sysmon.c \
       src/widgets/notifications.c src/xdg-popup-stub.c \
       src/wlr-layer-shell-unstable-v1-protocol.c
OBJ := $(SRC:.c=.o)
BIN := mangowm-panel

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJ) $(BIN)

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)
	install -Dm644 config/config.toml $(DESTDIR)$(PREFIX)/share/mangowm-panel/config.toml
	install -d $(DESTDIR)$(PREFIX)/share/mangowm-panel/modules
	install -m644 modules/*.lua $(DESTDIR)$(PREFIX)/share/mangowm-panel/modules/

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN)
	rm -f $(DESTDIR)$(PREFIX)/share/mangowm-panel/config.toml
	rm -rf $(DESTDIR)$(PREFIX)/share/mangowm-panel/modules

DISTNAME := $(BIN)-$(VERSION)
DISTFILE := $(DISTNAME).tar.gz

dist: clean
	rm -rf $(DISTNAME) $(DISTFILE)
	mkdir -p $(DISTNAME)
	cp -a Makefile README.md LICENSE .gitignore PKGBUILD config modules protocols src docs $(DISTNAME)/ 2>/dev/null || true
	tar -czf $(DISTFILE) $(DISTNAME)
	rm -rf $(DISTNAME)

# makepkg extracts sources into ./src, which would clobber this project's src/;
# run it from a scratch directory that only holds the tarball and PKGBUILD.
pkg: dist
	rm -rf .package
	mkdir -p .package
	cp PKGBUILD $(DISTFILE) .package/
	cd .package && makepkg -f --noconfirm
	cp .package/*.pkg.tar.zst .
	rm -rf .package

.PHONY: all clean install uninstall dist pkg
