# Linux packaging

Scampi installs a single binary plus desktop, icon, AppStream, and font-license
files.

## Build and install to `/usr`

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j"$(nproc)"
sudo cmake --install build-release --prefix /usr
```

Icons are sourced directly from `assets/scampi.svg` and `assets/scampi.ico`.
The Qt resource, Windows executable resource, and Linux install all reference those
files, so editing `assets/` is enough; a rebuild picks the change up automatically.

The install target produces:

```text
/usr/bin/scampi
/usr/share/applications/scampi.desktop
/usr/share/metainfo/io.github.milkyicedtea.Scampi.metainfo.xml
/usr/share/icons/hicolor/scalable/apps/scampi.svg
/usr/share/licenses/scampi/OFL-*.txt
```

Runtime dependencies: `qt6-base`, `qt6-svg`, `qcoro`, `dbus`, `glibc`.
QCoro is linked dynamically when the distribution provides it (Arch:
`extra/qcoro`); otherwise CMake builds it from source and links it statically,
so it is then a `makedepends`, not a `depends`.
Optional: `xfreerdp` (RDP), `tmux` (persistent sessions), `bw` (Bitwarden),
`tailscale` (Tailscale network status).

## Arch Linux

```bash
cd packaging/arch
makepkg -si
```

The PKGBUILD builds the release binary from this checkout and installs the same
layout under `/usr`. `xfreerdp`, `tmux`, `bitwarden-cli`, and `tailscale` are
optional dependencies.

## Run

```bash
scampi
```

First run reads the Python Remmona data only through the explicit `scampi-cli
migrate` command; the desktop app itself uses `~/.local/share/Scampi/scampi.db`.
The installed CLI is `scampi-cli`; the GUI is `scampi`.
