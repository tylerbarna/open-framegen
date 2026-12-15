# Changelog

All notable changes to `open-framegen` are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.2.0] - 2026-12-15

### Added
- **Modern Theme-Aware Native GUI (`OpenFrameGen.exe`):**
  - Automatic Windows 10/11 Light & Dark theme synchronization (`AppsUseLightTheme` + live `WM_SETTINGCHANGE` updates, `DWMWA_USE_IMMERSIVE_DARK_MODE`, rounded cards, crisp Fluent toggle switches, owner-drawn buttons, live status indicator dot, and hardware capability pill).
  - Exposed **Quality Preset** (`Auto`, `Quality`, `Balanced`, `Performance`) and **GPU Adapter** (`Auto` or specific enumerated GPU) controls directly in the GUI and CLI (`--quality`, `--adapter`, `--version`).
- **Broad GPU & Handheld APU Support:**
  - Multi-GPU DXGI adapter enumeration (`enumerate_hardware_adapters`) and `IDXGIFactory6` high-performance GPU preference (`DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE`) for Optimus / AMD Advantage laptops.
  - Cross-adapter `IDXGIOutputDuplication` sharing (`IDXGIResource1::CreateSharedHandle` + `ID3D11Device1::OpenSharedResource1`) when the target monitor is attached to a different GPU than the compute adapter.
  - `UnifiedMemoryArchitecture` (UMA) detection and three HLSL quality presets (`Quality`, `Balanced` sparse 5x5 level-1 search, `Performance` 1/8-res flow + bilinear warp) tailored for integrated GPUs and Windows handhelds such as the **ASUS ROG Ally (AMD Z1 / Z1 Extreme / Radeon 780M)**, Steam Deck, and Intel Arc/Iris Xe.
  - Accurate NVIDIA `NVOFA` probing in `nvof_probe.cpp` using `nvCreateOpticalFlowD3D11` and `NV_OF_CAPS_SUPPORTED_OUTPUT_GRID_SIZES` so Pascal (GTX 10-series) and `TU117` (GTX 1650) cards report and transition cleanly to HLSL compute.
- **Versioned Release Packaging, Updater & Community Ecosystem:**
  - Standalone zero-dependency MSVC static runtime (`/MT`) release builds with embedded `VS_VERSION_INFO` and CMake-configured `app.manifest`.
  - Zero-config **Auto-attach** using read-only Toolhelp32 executable matching (`CreateToolhelp32Snapshot`, zero `OpenProcess`), Windows `GameConfigStore` lookup, and borderless-fullscreen detection.
  - Default **Kernel Anti-Cheat Protection** blocking manual, auto-attach, and CLI attachment to protected games unless explicitly allowed on a per-game basis in **Settings...** after acknowledging the risk warning (or `--allow-anticheat` on CLI for a single run).
  - **Community Profiles** (`profiles/community/*.json`), `--list-profiles` / `--export-profile` CLI commands, schema validation (`scripts/validate_profiles.ps1`), and dedicated PR template.
  - Built-in **Update Checker & SHA-256-Verified Updater** (`Updates` button in GUI, `--check-update` / `--update` in CLI) using WinHTTP and Windows CNG (`bcrypt.dll`).
  - Versioned release packaging scripts (`scripts/package_release.sh`, `scripts/package_release.ps1`), CPack ZIP support, self-contained `Install.ps1` / `Uninstall.ps1`, Inno Setup installer script (`packaging/OpenFrameGen.iss`), programmatic release notes generator (`scripts/generate_release_notes.ps1`), and automated tag/release GitHub Actions workflows.
  - Public documentation (`README.md`, `docs/ARCHITECTURE.md`, `docs/LINUX_ROADMAP.md`, `CONTRIBUTING.md`, `SECURITY.md`, PR/issue templates) with explicit RTX 2080 hardware testing notice.

### Changed
- Cleared hardcoded default game filter (`UserSettings::window_filter`) and defaulted Target Rate to `Auto (Display Hz)` for clean first-run public experience.
- Updated `CSHudDilate` with an early-out fast path on seed pixels and radius scaling in `Performance` mode.

## [0.1.0] - 2026-12-15

### Added
- Initial Direct3D 11 zero-injection frame-generation pipeline (`WGC` + `DXGI OutputDuplication` fallback, `DirectComposition` / `ALLOW_TEARING` click-through overlay, continuous-phase `FramePacer`, HLSL `cs_5_0` motion/disocclusion/HUD/warp shaders, optional `NVOFA` hardware backend, `OpenFrameGen.exe` GUI, `open-framegen.exe` CLI, `ofg-bench.exe`, and 13 automated CTest suites).
