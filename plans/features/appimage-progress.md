# AppImage — progress

## 2026-12-02

- Floor: glibc 2.28 (AlmaLinux 8). Nothing in Scampi needs more: on the Arch
  build every symbol above 2.28 is either weak (Rust std probes `pidfd_spawnp`,
  `gettid`, …) or a newer version tag of an older function.
- Qt 6.8.3 from aqtinstall: its libraries need glibc 2.28 and GLIBCXX 3.4.21.
  Qt 6.11.3 needs glibc 2.34 and GLIBCXX 3.4.29 (checked with `objdump -T`).
- linuxdeploy does not bundle libstdc++, so the host's is used. gcc-toolset-14
  links libstdc++ symbols newer than GCC 8 statically, which keeps the
  requirement at EL8's GLIBCXX 3.4.25. `build.sh` checks the floor for every
  bundled ELF file.
- The crash reporter starts the dialog through `$APPIMAGE`, and the dialog's
  restart does the same: the executable on the FUSE mount disappears when the
  crashed process exits. `APPIMAGE` is used only when this executable lives
  under `APPDIR`, so a value inherited from an unrelated AppImage is ignored.
- Verified on Arch (not the release floor): `build.sh` deploys the xcb,
  Wayland and offscreen plugins and fails the floor gate (glibc 2.43, as
  expected). Packaging that AppDir by hand gave an AppImage with embedded
  update information and a `.zsync` file. `--version` (offscreen) and
  `scampi-cli --help` through a link both work. A `SIGSEGV` started the crash
  dialog from the AppImage file. The first CI run on AlmaLinux 8 is still
  pending.
