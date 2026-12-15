# Contributing to open-framegen

Thank you for helping improve `open-framegen`!

> **Hardware Testing Baseline:** Real-hardware testing to date has only been performed on an **NVIDIA GeForce RTX 2080** (plus Microsoft `WARP` in CI). Test reports, fixes, and community game profiles on AMD Radeon / APUs, Intel Arc / Iris Xe, and other NVIDIA GPUs are especially welcome.

## Core Architectural Invariants

Every pull request must preserve the project's three foundational guarantees:

1. **Zero Process Touch:** Never call `OpenProcess`, `ReadProcessMemory`, `WriteProcessMemory`, `SetWindowsHookEx` DLL injection, or kernel drivers against target applications. All frame input must enter via OS compositor/display capture (`WGC` / `IDXGIOutputDuplication`), executable identification must use read-only OS snapshots (`CreateToolhelp32Snapshot`), and all output must present via an independent overlay window.
2. **100% Open-Source Repository:** Never commit proprietary SDK binaries (`nvofapi64.dll`, `NvOFFRUC.dll`, etc.). Optional hardware acceleration must load driver-resident libraries dynamically using MIT/open headers only, with clean fallback to HLSL compute shaders.
3. **Strict VRAM Residency:** Real-time frame generation and pacing paths must not perform full-frame `D3D11_USAGE_STAGING` CPU readbacks.

## Prerequisites

- Windows 10 (1903+) or Windows 11 (x64)
- Visual Studio 2019 or 2022 (Desktop development with C++ + Windows 10 SDK `10.0.19041.0` or newer)
- CMake 3.20+ and Ninja (or MSBuild)

## Building & Testing

From a **Developer PowerShell for VS 2022** (or `x64 Native Tools Command Prompt`):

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

All CTest suites (including hardware GPU and Microsoft `WARP` software adapter runs, plus `test_gui_smoke`) and `scripts/validate_profiles.ps1` must pass before opening a PR.

## Submitting Community Profiles

If you tuned settings for a specific game, you can contribute a profile under [`profiles/community/`](profiles/community/) using the **Community Profile** PR template. See [`profiles/README.md`](profiles/README.md) for the JSON schema and `open-framegen.exe --export-profile` helper.

## Releasing & Branch Protection

Releases are automated via `.github/workflows/auto-tag-release.yml` and `.github/workflows/release.yml`:

- **Manual PR + `tag_current` (works with default `GITHUB_TOKEN`):** Bump `project(open_framegen VERSION X.Y.Z)` in `CMakeLists.txt` and update `CHANGELOG.md` in a normal PR (which triggers required `Windows CI` checks). Merging to `main` automatically creates tag `vX.Y.Z`, generates patch notes via `scripts/generate_release_notes.ps1`, and builds/publishes the release ZIP, Inno Setup installer, and SHA-256 manifest. You can also dispatch `Auto Tag & Release` with `tag_current` on `main`.
- **Automated `bump-pr` (`patch` / `minor` / `major` dispatch):** Because PRs created with `GITHUB_TOKEN` do not trigger `on: pull_request` CI checks under branch protection, add an optional `RELEASE_PAT` repository secret (`Contents` + `Pull requests` write) if you want `bump-pr` to trigger `Windows CI` automatically; otherwise push an empty commit to the generated `release/vX.Y.Z` branch to trigger CI before merging.

## Pull Request Checklist

- Verify `ctest --output-on-failure` passes (`15/15`).
- Verify `pwsh -File ./scripts/validate_profiles.ps1` passes if adding or editing profiles.
- If modifying HLSL shaders, verify `fxc.exe /T cs_5_0 /Ges /WX` compiles with zero warnings.
- Test any performance claims with `ofg-bench.exe` and include your GPU model, resolution, and measured timings.
- Keep commit messages concise, natural imperative sentences (e.g., `Add 8x8 tile optimization to HLSL flow shader`).
