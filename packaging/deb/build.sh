#!/usr/bin/env bash
# Builds dist/scampi_<version>-<revision>_<arch>.deb from this checkout.
# Run on the Debian release the package targets: dpkg-shlibdeps derives the
# library dependencies from the libraries installed on the build host.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
build="$root/build-deb"
# dpkg-shlibdeps expects the debian/<package> layout and a debian/control.
work="$build/pkg"
pkgdir="$work/debian/scampi"

version=$(grep -oP 'project\(Scampi VERSION \K[0-9.]+' "$root/CMakeLists.txt")
# One package per release: library package names differ between them.
distro=$(. /etc/os-release && echo "${ID}${VERSION_ID}")   # debian13, ubuntu24.04
revision="${DEB_REVISION:-1}~${distro}"
arch=$(dpkg --print-architecture)
deb="$root/dist/scampi-${version}-${distro}-${arch}.deb"

cmake -S "$root" -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_INSTALL_MESSAGE=NEVER
cmake --build "$build" --target scampi

rm -rf "$work"
DESTDIR="$pkgdir" cmake --install "$build" --strip

install -d "$pkgdir/usr/share/doc/scampi"
cat > "$pkgdir/usr/share/doc/scampi/copyright" <<'EOF'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: scampi
Source: https://github.com/milkyicedtea/scampi

Files: *
Copyright: Scampi contributors
License: GPL-3.0-or-later
 On Debian systems the full text is in /usr/share/common-licenses/GPL-3.
 Bundled fonts and terminal color schemes carry their own licenses, installed
 in /usr/share/licenses/scampi/.
EOF

printf 'Source: scampi\n\nPackage: scampi\nArchitecture: any\n' > "$work/debian/control"
shlibs=$(cd "$work" && dpkg-shlibdeps -O \
    debian/scampi/usr/bin/scampi debian/scampi/usr/bin/scampi-cli)
shlibs="${shlibs#shlibs:Depends=}"
# Qt loads plugins at runtime, so dpkg-shlibdeps cannot see them. Their owner
# differs per release (Ubuntu 24.04 ships the SVG plugins inside libqt6svg6).
plugins=$(dpkg-query -S '*/qt6/plugins/iconengines/libqsvgicon.so' \
    '*/qt6/plugins/platforms/libqxcb.so' | cut -d: -f1 | sort -u | paste -sd,)
size=$(du -sk "$pkgdir" | cut -f1)

install -d "$pkgdir/DEBIAN"
(cd "$pkgdir" && find usr -type f -print0 | sort -z | xargs -0 md5sum) > "$pkgdir/DEBIAN/md5sums"
cat > "$pkgdir/DEBIAN/control" <<EOF
Package: scampi
Version: ${version}-${revision}
Architecture: ${arch}
Maintainer: Cheek <81954613+milkyicedtea@users.noreply.github.com>
Installed-Size: ${size}
Depends: ${shlibs}, ${plugins}, hicolor-icon-theme
Recommends: qt6-wayland
Suggests: freerdp3-x11, tmux
Section: net
Priority: optional
Homepage: https://github.com/milkyicedtea/scampi
Description: SSH/SFTP/RDP connection manager with a native Qt UI and Rust core
 Scampi is a native Qt desktop client for SSH, SFTP, RDP and SSH tunnels.
 It uses a Rust core with alacritty_terminal for the terminal and russh for
 SSH transport.
EOF

install -d "$root/dist"
dpkg-deb --root-owner-group --build "$pkgdir" "$deb"
echo "Built $deb"
