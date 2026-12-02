#!/usr/bin/env bash
# Builds dist/scampi-<version>-<arch>.AppImage and its .zsync from this
# checkout. Run it after packaging/appimage/deps.sh on AlmaLinux 8: glibc and
# libstdc++ come from the host at runtime, so the build fails if anything
# bundled needs more than glibc 2.28 or GCC 8's libstdc++.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
build="$root/build-appimage"
appdir="$build/AppDir"

# GCC 14 from gcc-toolset (its enable script reads unset variables), Rust
# from rustup.
if [ -f /opt/rh/gcc-toolset-14/enable ]; then
    set +u
    . /opt/rh/gcc-toolset-14/enable
    set -u
fi
if [ -f "$HOME/.cargo/env" ]; then
    . "$HOME/.cargo/env"
fi
export CC=gcc CXX=g++

# linuxdeploy-plugin-qt reads QMAKE too.
export QMAKE="${QMAKE:-$(echo /opt/qt/*/gcc_64/bin/qmake)}"
qt_dir=$("$QMAKE" -query QT_INSTALL_PREFIX)

version=$(grep -oP 'project\(Scampi VERSION \K[0-9.]+' "$root/CMakeLists.txt")
arch=$(uname -m)
name="scampi-${version}-${arch}.AppImage"

# QCoro is always built from source and linked statically: a system QCoro is
# built against another Qt.
cmake -S "$root" -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_INSTALL_MESSAGE=NEVER \
    -DCMAKE_PREFIX_PATH="$qt_dir" \
    -DFETCHCONTENT_TRY_FIND_PACKAGE_MODE=NEVER
cmake --build "$build" --target scampi

rm -rf "$appdir"
DESTDIR="$appdir" cmake --install "$build" --strip
install -Dm644 "$root/packaging/appimage/scampi-cli-hook.sh" "$appdir/apprun-hooks/scampi-cli.sh"

export LD_LIBRARY_PATH="$qt_dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export EXTRA_QT_MODULES="waylandcompositor"
# offscreen: headless runs (`QT_QPA_PLATFORM=offscreen`), used by the CI smoke test.
export EXTRA_PLATFORM_PLUGINS="libqwayland-egl.so;libqwayland-generic.so;libqoffscreen.so"
# linuxdeploy is an AppImage itself and containers have no FUSE.
export APPIMAGE_EXTRACT_AND_RUN=1
deploy() {
    linuxdeploy-x86_64.AppImage --appdir "$appdir" --plugin qt \
        --desktop-file "$appdir/usr/share/applications/scampi.desktop" \
        --icon-file "$appdir/usr/share/icons/hicolor/scalable/apps/scampi.svg" "$@"
}
deploy

# Weak symbols are optional (Rust std probes for them), so they do not count.
# usr/bin/qt.conf is linuxdeploy's plugin path file, the one non-ELF there.
symbols=$(find "$appdir/usr" -type f \( -path '*/bin/*' -o -name '*.so*' \) ! -name qt.conf \
    -exec objdump -T {} + | awk '$2 != "w"')
check_floor() {
    local prefix=$1 floor=$2 needed
    needed=$({ grep -oP "\\(${prefix}_\\K[0-9.]+(?=\\))" <<< "$symbols" || true; } | sort -uV | tail -1)
    echo "${prefix}: needs ${needed:-nothing}, floor ${floor}"
    if [ -n "$needed" ] && [ "$(printf '%s\n' "$needed" "$floor" | sort -V | tail -1)" != "$floor" ]; then
        echo "build.sh: a bundled binary needs ${prefix}_${needed}" >&2
        exit 1
    fi
}
check_floor GLIBC 2.28
check_floor GLIBCXX 3.4.25
check_floor CXXABI 1.3.11

install -d "$root/dist"
export LDAI_OUTPUT="$root/dist/$name"
export LINUXDEPLOY_OUTPUT_VERSION="$version"
export LDAI_UPDATE_INFORMATION="gh-releases-zsync|milkyicedtea|scampi|latest|scampi-*-${arch}.AppImage.zsync"
# appimagetool writes the .zsync into the working directory.
(cd "$root/dist" && deploy --output appimage)
echo "Built dist/$name"
