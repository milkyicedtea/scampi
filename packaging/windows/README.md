# Windows build

Requirements:

- Visual Studio 2022 (or Build Tools) with the C++ workload
- CMake 3.28+
- Rust stable with the `x86_64-pc-windows-msvc` target
- Qt 6.4+ MSVC 2022 kit, with `windeployqt` on `PATH`
- QCoro 0.13 (not packaged for MSVC): CMake fetches it from source, so the
  first configure needs network access. QCoro needs MSVC 2022's coroutine
  support (`/std:c++20`, already set by the project).

From the repository root:

```powershell
powershell -ExecutionPolicy Bypass -File packaging/windows/build.ps1
```

The script configures a Release build, runs `cmake --install`, deploys the Qt
runtime with `windeployqt`, and writes `dist/scampi-windows-x64.zip`.

The GUI is `scampi.exe`; the migration CLI is `scampi-cli.exe`.
