# Building Grain Studio on Windows

Portable C++20 + Qt 6; all dependencies come from vcpkg. Tested toolchain:
Visual Studio 2022 (Community is fine) with the "Desktop development with
C++" workload.

```bat
:: 1. Get vcpkg (once)
git clone https://github.com/microsoft/vcpkg
vcpkg\bootstrap-vcpkg.bat

:: 2. Configure + build (from this project folder; vcpkg.json drives deps —
::    the first configure compiles Qt & friends, expect ~1 hour once)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_TOOLCHAIN_FILE=%CD%\vcpkg\scripts\buildsystems\vcpkg.cmake
cmake --build build --config Release

:: 3. Sanity
build\Release\grain_tests.exe

:: 4. Make it double-clickable anywhere (bundles Qt DLLs)
mkdir dist & copy build\Release\GrainStudio.exe dist\
vcpkg\installed\x64-windows\tools\Qt6\bin\windeployqt.exe dist\GrainStudio.exe
```

`dist\` is then a self-contained folder you can zip and share.
The `graingen.exe` CLI builds alongside and needs no deployment step.

Untested caveat: this project is developed on macOS; the code is written
portably and CI-ready, but this recipe hasn't been exercised on a real
Windows box yet. Expect at most small toolchain wrinkles — the engine has
no platform-specific code.
