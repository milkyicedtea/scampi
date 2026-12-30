# Windows build

Requirements:

- Visual Studio 2022 (or Build Tools) with the C++ workload
- CMake 3.28+
- Rust stable with the `x86_64-pc-windows-msvc` target
- Qt 6.4+ MSVC 2022 kit, with `windeployqt` on `PATH`
- QCoro 0.13 (not packaged for MSVC): CMake fetches it from source, so the
  first configure needs network access. QCoro needs MSVC 2022's coroutine
  support (`/std:c++20`, already set by the project).
- NSIS 3 (`makensis` on `PATH` or in its default folder)
- NASM on `PATH`, or `AWS_LC_SYS_PREBUILT_NASM=1` in the environment to use the
  assembled objects that `aws-lc-sys` ships

From the repository root:

```powershell
powershell -ExecutionPolicy Bypass -File packaging/windows/build.ps1
```

The script builds a Release, adds the Qt and MSVC runtime libraries, and writes
two packages to `dist/`:

- `scampi-<version>-windows-x64-setup.exe`: per-user installer, no administrator
  rights needed. It installs to `%LOCALAPPDATA%\Programs\Scampi` and adds a Start
  menu entry and an uninstaller, which keeps connections and settings. `/S`
  installs silently.
- `scampi-windows-x64.zip`: portable copy.

Neither is signed, so SmartScreen may warn on first start.

The GUI is `scampi.exe`; the migration CLI is `scampi-cli.exe`.
