# Maintainer: mbar contributors
pkgname=mbar
pkgver=0.6.0
pkgrel=1
pkgdesc='Lightweight Wayland status bar for MangoWM, written in C'
arch=('x86_64' 'aarch64')
license=('GPL-3.0-or-later')
optdepends=('curl: weather widget' 'librsvg: SVG icons and wallpapers' 'grim: taskbar window previews' 'network-manager: network Lua widget')
depends=('wayland' 'cairo' 'pango' 'gdk-pixbuf2' 'dbus' 'lua')
makedepends=('make' 'gcc' 'pkgconf')
options=(!debug)
# Straight from `git clone`, `makepkg -si` downloads the released tarball.
# Working on a checkout instead? Use `make pkg`, which builds the tarball
# locally (it is reproducible, so the checksum below matches).
source=("$pkgname-$pkgver.tar.gz::https://github.com/Vanielsosu/mbar/releases/download/v$pkgver/$pkgname-$pkgver.tar.gz")
sha256sums=('0a09face7cadee9635b81707c77cc222fd23b1b726b096e6f0a247e0f74c9971')

build() {
    cd "$pkgname-$pkgver"
    make
}

package() {
    cd "$pkgname-$pkgver"
    make install DESTDIR="$pkgdir" PREFIX=/usr
    install -Dm644 LICENSE "$pkgdir"/usr/share/licenses/$pkgname/LICENSE
}
