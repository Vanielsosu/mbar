# Maintainer: mbar contributors
pkgname=mbar
pkgver=0.9.0
pkgrel=1
pkgdesc='Lightweight Wayland status bar for MangoWM, written in C'
arch=('x86_64' 'aarch64')
license=('GPL-3.0-or-later')
optdepends=('curl: weather widget' 'librsvg: SVG icons' 'grim: taskbar window previews (fallback)' 'network-manager: network Lua widget' 'pipewire: notification sounds (pw-play)' 'libpulse: notification sounds (paplay)' 'alsa-utils: notification sounds (aplay)')
depends=('wayland' 'cairo' 'pango' 'gdk-pixbuf2' 'dbus' 'lua')
makedepends=('make' 'gcc' 'pkgconf')
options=(!debug)
# Straight from `git clone`, `makepkg -si` downloads the released tarball and
# checks it against sha256sums below. Working on an unreleased checkout instead?
# Run `make dist`, update sha256sums from `sha256sum mbar-<version>.tar.gz`,
# then `make pkg` (reproducible tarball; the pin tracks the release tag).
source=("$pkgname-$pkgver.tar.gz::https://github.com/Vanielsosu/mbar/releases/download/v$pkgver/$pkgname-$pkgver.tar.gz")
sha256sums=('fe4160f017c5e1cdb106fc2dc2e1284dae9032773328952169c29dac039990f1')

build() {
    cd "$pkgname-$pkgver"
    make
}

package() {
    cd "$pkgname-$pkgver"
    make install DESTDIR="$pkgdir" PREFIX=/usr
    install -Dm644 LICENSE "$pkgdir"/usr/share/licenses/$pkgname/LICENSE
}
