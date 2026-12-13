# Maintainer: mbar contributors
pkgname=mbar
pkgver=0.3.0
pkgrel=1
pkgdesc='Lightweight Wayland status bar for MangoWM, written in C'
arch=('x86_64' 'aarch64')
license=('GPL-3.0-or-later')
optdepends=('curl: weather widget' 'librsvg: SVG icons and wallpapers')
depends=('wayland' 'cairo' 'pango' 'gdk-pixbuf2' 'dbus' 'lua')
makedepends=('make' 'gcc' 'pkgconf')
options=(!debug)
source=("$pkgname-$pkgver.tar.gz")
sha256sums=('SKIP')

build() {
    cd "$pkgname-$pkgver"
    make
}

package() {
    cd "$pkgname-$pkgver"
    make install DESTDIR="$pkgdir" PREFIX=/usr
    install -Dm644 LICENSE "$pkgdir"/usr/share/licenses/$pkgname/LICENSE
}
