# AppImage

## Done

- [x] `packaging/appimage/deps.sh`: AlmaLinux 8 toolchain (gcc-toolset-14,
      Qt 6.8.3 via aqtinstall, rustup, CMake/Ninja from pip, pinned linuxdeploy
      and linuxdeploy-plugin-qt).
- [x] `packaging/appimage/build.sh`: CMake install into an AppDir, linuxdeploy
      with the xcb, Wayland and offscreen platform plugins, floor gate
      (glibc 2.28, GLIBCXX 3.4.25, CXXABI 1.3.11), AppImage plus `.zsync` with
      GitHub release update information.
- [x] `scampi-cli` through a link to the AppImage (AppRun hook on `ARGV0`).
- [x] Crash dialog and its restart start the AppImage file (`APPIMAGE`), not
      the binary on the FUSE mount that disappears with the crashed process.
- [x] `appimage.yml`: build on `almalinux:8`; start `--version` and
      `scampi-cli --help` on AlmaLinux 8, Ubuntu 20.04 and Arch. Called by
      `release.yml`, which attaches the AppImage and `.zsync` to the release.

## Open

- [ ] First CI run (pull request): fix package lists if linuxdeploy or the
      smoke test reports a missing library.
- [ ] Desktop check: X11 and Wayland sessions, SFTP «open terminal», RDP,
      keyring, crash dialog restart, AppImageUpdate/Gear Lever update.
