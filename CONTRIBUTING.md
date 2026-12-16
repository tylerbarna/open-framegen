# Contributing to open-framegen

Thank you for helping improve `open-framegen`!

> **Testing Note:** Physical hardware testing so far covers **NVIDIA GeForce RTX 2080**, **NVIDIA GeForce RTX 3050 Ti Laptop GPU + Intel Iris Xe Graphics** (hybrid Optimus), and **AMD Ryzen Z1 Extreme / Radeon 780M** on Windows 11, plus **Apple M1 Pro** on macOS. Test reports, fixes, and profiles for other AMD Radeon / APU, Intel Arc, NVIDIA, and Linux setups are welcome.

## Core Design Constraints

Design constraints:

1. **Zero Process Touch:** Never call `OpenProcess`, `ReadProcessMemory`, `WriteProcessMemory`, `SetWindowsHookEx` DLL injection, or kernel drivers against target applications. All frame input must enter via OS compositor/display capture (`WGC` / `IDXGIOutputDuplication`), executable identification must use read-only OS snapshots (`CreateToolhelp32Snapshot`), and all output must present via an independent overlay window.
2. **100% Open-Source Repository:** Never commit proprietary SDK binaries (`nvofapi64.dll`, `NvOFFRUC.dll`, etc.). Optional hardware acceleration must load driver-resident libraries dynamically using MIT/open headers only, with clean fallback to HLSL compute shaders.
3. **Strict VRAM Residency:** Real-time frame generation and pacing paths must not perform full-frame `D3D11_USAGE_STAGING` CPU readbacks.

## Prerequisites

- **Windows:** Windows 10 (1903+) or Windows 11 (x64), Visual Studio 2019 or 2022 (`Desktop development with C++` + Windows 10 SDK `10.0.19041.0`+), CMake 3.20+, Ninja (or MSBuild).
- **Linux:** CMake 3.20+, Ninja, C++20 compiler (`g++`/`clang++`), `libvulkan-dev`, `glslang-tools` (`glslangValidator`), and a Vulkan ICD (`mesa-vulkan-drivers` or proprietary NVIDIA Vulkan).
- **macOS:** Apple Silicon macOS with Xcode Command Line Tools (`AppleClang` + `Metal` and `ScreenCaptureKit` SDKs) and CMake 3.20+.

## Building & Testing

### Windows (Developer PowerShell for VS 2022)

```powershell
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -S . -B build
cmake --build build -- -j 4
ctest --test-dir build --output-on-failure
./scripts/validate_profiles.ps1
```

From **WSL2** (cross-invoking MSVC):

```bash
bash scripts/build_and_test.sh
```

### Linux (Vulkan + X11/XWayland)

```bash
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -S . -B build-linux
cmake --build build-linux -j "$(nproc)"
ctest --test-dir build-linux --output-on-failure
```

### macOS (Metal + ScreenCaptureKit)

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S . -B build-macos
cmake --build build-macos -j "$(sysctl -n hw.ncpu)"
ctest --test-dir build-macos --output-on-failure
```

All CTest suites (`15/15` on Windows including `WARP` and `test_gui_smoke`; `7/7` on Linux and macOS) and `scripts/validate_profiles.ps1` must pass before opening a PR.

## Submitting Community Profiles

If you tuned settings for a specific game, you can contribute a profile under [`profiles/community/`](profiles/community/) using the **Community Profile** PR template. See [`profiles/README.md`](profiles/README.md) for the JSON schema and `open-framegen.exe --export-profile` helper.

## Releasing & Branch Protection

Releases are automated via `.github/workflows/auto-tag-release.yml` and `.github/workflows/release.yml`:

- **Manual PR + `tag_current` (works with default `GITHUB_TOKEN`):** Bump `project(open_framegen VERSION X.Y.Z)` in `CMakeLists.txt` and update `CHANGELOG.md` in a normal PR (which triggers required `build-and-test` checks). Merging to `main` automatically creates tag `vX.Y.Z`, generates patch notes via `scripts/generate_release_notes.ps1`, and builds/publishes the release ZIP, Inno Setup installer, and SHA-256 manifest. You can also dispatch `Auto Tag & Release` with `tag_current` on `main`.
- **Automated `bump-pr` (`patch` / `minor` / `major` dispatch):** Because PRs created with `GITHUB_TOKEN` do not trigger `on: pull_request` CI checks under branch protection, add an optional `RELEASE_PAT` repository secret (`Contents` + `Pull requests` write) if you want `bump-pr` to trigger `build-and-test` automatically; otherwise push an empty commit to the generated `release/vX.Y.Z` branch to trigger CI before merging.

## Pull Request Checklist

- Verify `ctest --output-on-failure` passes (`15/15` on Windows, `7/7` on Linux/macOS).
- Verify `pwsh -File ./scripts/validate_profiles.ps1` passes if adding or editing profiles.
- If modifying HLSL shaders, verify `fxc.exe /T cs_5_0 /Ges /WX` compiles with zero warnings (and `glslangValidator` / Metal shader compilation on Linux/macOS).
- Test performance changes with `ofg-bench` and include your GPU model, resolution, and measured timings.
- Use short imperative commit messages (e.g., `Add 8x8 tile optimization to HLSL flow shader`).
