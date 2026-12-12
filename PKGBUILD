# Maintainer: mangowm-panel contributors
pkgname=mangowm-panel
pkgver=0.1.0
pkgrel=1
pkgdesc='Lightweight Wayland status bar for MangoWM, written in C with Lua scripting'
arch=('x86_64' 'aarch64')
license=('MIT')
depends=('wayland' 'cairo' 'pango' 'lua53')
makedepends=('make' 'gcc')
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
