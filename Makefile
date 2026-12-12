CC ?= gcc
PREFIX ?= /usr/local
VERSION ?= 0.1.0

# Try lua5.3 first, then default lua.
LUA_PKG := $(shell pkg-config --exists lua5.3 && echo lua5.3 || echo lua)
LUA_CFLAGS := $(shell pkg-config --cflags $(LUA_PKG))
LUA_LIBS := $(shell pkg-config --libs $(LUA_PKG)) -lm

CAIRO_CFLAGS := $(shell pkg-config --cflags cairo)
CAIRO_LIBS := $(shell pkg-config --libs cairo)
PANGO_CFLAGS := $(shell pkg-config --cflags pangocairo)
PANGO_LIBS := $(shell pkg-config --libs pangocairo)
WAYLAND_CFLAGS := $(shell pkg-config --cflags wayland-client)
WAYLAND_LIBS := $(shell pkg-config --libs wayland-client)

CFLAGS := -Wall -Wextra -O2 -std=c11 -D_GNU_SOURCE \
          $(LUA_CFLAGS) $(CAIRO_CFLAGS) $(PANGO_CFLAGS) $(WAYLAND_CFLAGS) \
          -Isrc
LIBS := $(LUA_LIBS) $(CAIRO_LIBS) $(PANGO_LIBS) $(WAYLAND_LIBS)

SRC := src/main.c src/config.c src/ipc.c src/wayland.c src/render.c src/lua.c \
       src/xdg-popup-stub.c \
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
	install -m644 modules/*.lua $(DESTDIR)$(PREFIX)/share/mangowm-panel/modules/ 2>/dev/null || true

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN)
	rm -rf $(DESTDIR)$(PREFIX)/share/mangowm-panel

# Release tarball used as the package source (see PKGBUILD).
dist: clean
	rm -rf $(BIN)-$(VERSION) $(BIN)-$(VERSION).tar.gz
	mkdir -p $(BIN)-$(VERSION)
	cp -a Makefile README.md LICENSE .gitignore config modules protocols src docs \
		$(BIN)-$(VERSION)/
	tar -czf $(BIN)-$(VERSION).tar.gz $(BIN)-$(VERSION)
	rm -rf $(BIN)-$(VERSION)

# Build the Arch package. makepkg extracts sources into ./src, which would
# collide with this project's own src/ directory, so package in a subdirectory.
pkg: dist
	rm -rf .package
	mkdir -p .package
	cp PKGBUILD $(BIN)-$(VERSION).tar.gz .package/
	cd .package && makepkg -f
	cp .package/*.pkg.tar.zst .

.PHONY: all clean install uninstall dist pkg
