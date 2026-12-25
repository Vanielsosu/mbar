# Maintainer: mbar contributors
pkgname=mbar
pkgver=0.8.4
pkgrel=1
pkgdesc='Lightweight Wayland status bar for MangoWM, written in C'
arch=('x86_64' 'aarch64')
license=('GPL-3.0-or-later')
optdepends=('curl: weather widget' 'librsvg: SVG icons' 'grim: taskbar window previews' 'network-manager: network Lua widget')
depends=('wayland' 'cairo' 'pango' 'gdk-pixbuf2' 'dbus' 'lua')
makedepends=('make' 'gcc' 'pkgconf')
options=(!debug)
# Straight from `git clone`, `makepkg -si` downloads the released tarball and
# checks it against sha256sums below. Working on an unreleased checkout instead?
# Run `make dist`, update sha256sums from `sha256sum mbar-<version>.tar.gz`,
# then `make pkg` (reproducible tarball; the pin tracks the release tag).
source=("$pkgname-$pkgver.tar.gz::https://github.com/Vanielsosu/mbar/releases/download/v$pkgver/$pkgname-$pkgver.tar.gz")
sha256sums=('77e50753bbb1979183f3fa4e85c96725a543e9150a72a9b0792291a53b094524')

build() {
    cd "$pkgname-$pkgver"
    make
}

package() {
    cd "$pkgname-$pkgver"
    make install DESTDIR="$pkgdir" PREFIX=/usr
    install -Dm644 LICENSE "$pkgdir"/usr/share/licenses/$pkgname/LICENSE
}
