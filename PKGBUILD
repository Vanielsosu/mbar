# Maintainer: mbar contributors
pkgname=mbar
pkgver=0.10.2
pkgrel=1
pkgdesc='Lightweight Wayland status bar for MangoWM, written in C'
arch=('x86_64' 'aarch64')
license=('GPL-3.0-or-later')
optdepends=('curl: weather widget and remote MPRIS artwork' 'librsvg: SVG icons' 'webp-pixbuf-loader: WebP media thumbnails' 'grim: taskbar window previews (fallback)' 'network-manager: network Lua widget' 'pipewire: notification sounds (pw-play)' 'libpulse: notification sounds (paplay)' 'alsa-utils: notification sounds (aplay)')
depends=('wayland' 'cairo' 'pango' 'gdk-pixbuf2' 'libxkbcommon' 'dbus' 'lua')
makedepends=('make' 'gcc' 'pkgconf')
options=(!debug)
# Straight from `git clone`, `makepkg -si` downloads the released tarball and
# checks it against sha256sums below. Working on an unreleased checkout instead?
# Run `make dist`, update sha256sums from `sha256sum mbar-<version>.tar.gz`,
# then `make pkg` (reproducible tarball; the pin tracks the release tag).
source=("$pkgname-$pkgver.tar.gz::https://github.com/Vanielsosu/mbar/releases/download/v$pkgver/$pkgname-$pkgver.tar.gz")
sha256sums=('d92e7997eeb5078c4e54d1f21c7f818842d9f6ea7589a0c6a86772dbf5d2f089')

build() {
    cd "$pkgname-$pkgver"
    make
}

package() {
    cd "$pkgname-$pkgver"
    make install DESTDIR="$pkgdir" PREFIX=/usr
    install -Dm644 LICENSE "$pkgdir"/usr/share/licenses/$pkgname/LICENSE
}
