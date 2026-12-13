# Maintainer: mbar contributors
pkgname=mbar
pkgver=0.4.0
pkgrel=1
pkgdesc='Lightweight Wayland status bar for MangoWM, written in C'
arch=('x86_64' 'aarch64')
license=('GPL-3.0-or-later')
optdepends=('curl: weather widget' 'librsvg: SVG icons and wallpapers' 'grim: taskbar window previews')
depends=('wayland' 'cairo' 'pango' 'gdk-pixbuf2' 'dbus' 'lua')
makedepends=('make' 'gcc' 'pkgconf')
options=(!debug)
# Straight from `git clone`, `makepkg -si` downloads the released tarball.
# Working on a checkout instead? Use `make pkg`, which builds the tarball
# locally (it is reproducible, so the checksum below matches).
source=("$pkgname-$pkgver.tar.gz::https://github.com/Vanielsosu/mbar/releases/download/v$pkgver/$pkgname-$pkgver.tar.gz")
sha256sums=('5b642d51d7ab479c5ff2e386fa179cd143d8579caad15bee32cd8c7e1ab61545')

build() {
    cd "$pkgname-$pkgver"
    make
}

package() {
    cd "$pkgname-$pkgver"
    make install DESTDIR="$pkgdir" PREFIX=/usr
    install -Dm644 LICENSE "$pkgdir"/usr/share/licenses/$pkgname/LICENSE
}
