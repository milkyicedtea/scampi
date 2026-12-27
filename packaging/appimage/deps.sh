#!/usr/bin/env bash
# Installs the AppImage toolchain on AlmaLinux 8, whose glibc (2.28) is the
# floor of the AppImage: GCC 14, Qt, Rust, CMake and linuxdeploy. Run it as
# root in a fresh almalinux:8 container, then packaging/appimage/build.sh.
set -euo pipefail

# Qt 6.8 binaries are built on RHEL 8 (glibc 2.28); Qt 6.11's need glibc 2.34.
qt_version=6.8.3
linuxdeploy_tag=1-alpha-20251107-1
plugin_qt_tag=1-alpha-20250213-1

dnf install -y dnf-plugins-core epel-release
dnf config-manager --set-enabled powertools
# Build tools, headers Qt's CMake packages look for, and the runtime libraries
# of the Qt plugins that linuxdeploy bundles (xcb, Wayland).
dnf install -y git curl file gcc-toolset-14-gcc-c++ python3.11-pip pkgconf-pkg-config \
    dbus-devel mesa-libGL-devel mesa-libEGL-devel libxkbcommon-devel \
    libxkbcommon-x11 xcb-util-wm xcb-util-image xcb-util-keysyms \
    xcb-util-renderutil xcb-util-cursor libwayland-client libwayland-cursor \
    libwayland-egl fontconfig freetype glib2 libzstd

# The distribution CMake (3.26) is older than the project's minimum.
python3.11 -m pip install --no-cache-dir aqtinstall cmake ninja
aqt install-qt linux desktop "$qt_version" linux_gcc_64 \
    --archives icu qtbase qtsvg qtwayland --outputdir /opt/qt

if ! command -v cargo >/dev/null; then
    curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal
fi

release=https://github.com/linuxdeploy
curl -fsSLo /usr/local/bin/linuxdeploy-x86_64.AppImage \
    "$release/linuxdeploy/releases/download/$linuxdeploy_tag/linuxdeploy-x86_64.AppImage"
curl -fsSLo /usr/local/bin/linuxdeploy-plugin-qt-x86_64.AppImage \
    "$release/linuxdeploy-plugin-qt/releases/download/$plugin_qt_tag/linuxdeploy-plugin-qt-x86_64.AppImage"
chmod +x /usr/local/bin/linuxdeploy-*.AppImage
