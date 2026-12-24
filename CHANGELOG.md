# Changelog

All notable changes to `open-framegen` are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Fixed
- **`Uninstall.ps1` deleted everything in its folder:** It removed the whole install folder, including files that were not OpenFrameGen's. Running it from a ZIP extracted straight into, say, Downloads would have emptied Downloads. It now removes only files OpenFrameGen ships, and folders only when they end up empty. **Affects 0.2.3 and earlier.**
- **Lost game frames on Windows 11 24H2+ (`src/capture/wgc_capture.cpp`):** Windows Graphics Capture limits updates to one per ~16.7 ms by default, which rounds up to whole refreshes. On a 144 Hz display every game above 48 FPS was captured at 48 FPS. The session now requests a 1 ms minimum interval, so a 60 FPS game is captured at 60 FPS and a 90 FPS game at 90 FPS.
- **Uneven output with refresh-rounded input (`src/pacing/frame_pacer.cpp`):**
  - Outputs dropped because the next frame arrived early left a gap in the schedule; `40 -> 120 Hz` on a 144 Hz display hitched about 8 times a second. The slots are now handed back to the pacer.
  - Input rate is averaged without trimming, so 120 FPS on 144 Hz is no longer misread as 144 FPS (which disabled frame generation).
  - Generated phases follow a smoothed source timeline instead of raw arrival times, cutting simulated judder by about 70%.
  - One late cycle no longer pauses frame generation for four input frames; only repeated lateness does.
  - Games with uneven frame times get a small extra buffer that grows with the unevenness, so a slightly late frame no longer leaves a gap. Replaying frame times recorded from a real game (about 39 FPS) on an RTX 2080 at 144 Hz, hitches per 13-second run went from `50-59` to `25-33` and output from about `128` to `135 FPS`. It adds about `5 ms` of delay in such scenes (simulated), and next to none when the game is steady.
- **Overlay (`src/overlay/overlay_window.cpp`):** A frame abandoned after waiting for a swapchain slot keeps that slot, so the next wait cannot block for its full 100 ms timeout.
- **Graphics driver resets (`src/app/live_session.cpp`):** The session rebuilds itself on the same window, up to three times, instead of stopping.
- **`ofg-bench` could hang:** Now and then a GPU timer result never arrives, and the benchmark waited for it forever on a full CPU core. It now gives up after 2 seconds and says so. Live sessions never waited this way.
- **Display changes:** Moving the game to a monitor with another refresh rate, or changing the display mode, now updates the target rate and VRR limit within about a second. Previously the rate was read once at start.
- **Clear errors for unsupported GPUs:** Vulkan enables and checks for `shaderStorageImageExtendedFormats`; Metal checks that kernels accept `16x16` threadgroups.

### Changed
- **Interpolation quality (HLSL, Vulkan, Metal):** Bidirectional NVOFA with midpoint resolve, wider candidate search in the shader flow, edge-aware flow selection in the warp, and a stricter static-HUD test. Mean PSNR over the four `ofg-bench --eval-scenes` scenes on an RTX 2080 went from `28.6` to `32.6 dB` (`NVOFA`) and from `28.2` to `31.0 dB` (`HLSL`). `NVOFA` costs about `1.4 ms` more per cycle at `1440p`.
- **Colour-aware motion search (HLSL, Vulkan, Metal):** Shader flow now matches brightness plus a red-blue difference instead of brightness alone, so it no longer loses an object whose brightness matches the background. In `test_disocclusion` the leading edge of a fast object went from `17` to `32 dB`; the evaluation scenes stay level or improve slightly, with no measurable cost on an RTX 2080. `NVOFA` is unaffected.
- **See-through HUD (HLSL, Vulkan, Metal):** Outlines, labels and round buttons that let the scene show through are now recognised by edges that stay put, not only by constant colour, and HUD pixels are no longer pulled into the scenery next to them. On recorded gameplay the HUD area improves by `0.1-1.8 dB`, for about `0.06 ms` per cycle at `1440p` on an RTX 2080. Labels over fast, detailed scenery can still break up.
- **Calmer picture when motion can't be matched (HLSL, Vulkan, Metal):** Spinning characters, flames and flashes used to break into coloured fragments. Those areas now fade between the two real frames, but only where moving the frames made them agree no better than leaving them in place. See-through HUD also mixes both frames instead of taking the nearer one.
- **Better hardware flow at `1440p` and `4K` (NVOFA, `Quality`):** The driver's "medium" level is now chosen by the size the flow runs at (half resolution above `1080p`), not the frame size. It adds about `0.7 ms` at `1440p` and `1.7 ms` at `4K` on an RTX 2080. `Balanced` keeps the faster level.
- Together, on 11 clips of recorded gameplay: whole frame `27.93 -> 28.60 dB` and HUD area `27.64 -> 28.30 dB` with NVOFA, `26.86 -> 27.16 dB` and `26.93 -> 27.61 dB` with shader flow (`Balanced`). Every clip improves.
- **HUD over busy scenery (HLSL, Vulkan, Metal; `Quality` and `Balanced`):** The HUD mask now also averages edges over about 12 frames. HUD stays put and adds up, scenery cancels out, so labels and portraits over fast, detailed scenery are recognised where three frames were not enough. A HUD that disappears is released on the next frame. The HUD area gains `0.14 dB` (NVOFA) and `0.20 dB` (`Balanced`) on average over 11 gameplay clips; a scrolling menu loses `0.2-0.3 dB`. Costs `0.04 ms` per game frame at `1440p` on an RTX 2080 and 4 bytes of VRAM per pixel.
- **Cheaper shader motion search (HLSL, Vulkan, Metal; `Quality`):** It compares 17 points per candidate at the finest level instead of 25 and tries fewer half-pixel steps. On an RTX 2080 at `1440p` with game frames the search went from about `1.34` to `0.81 ms` and the full cycle from `2.74` to `2.25 ms`. Scores on 11 recorded clips are unchanged; a synthetic repeating grid loses about 0.5 dB. `Balanced` is about 4% faster in this pass with identical output.
- `ofg-bench --timing-frames <dir>` times each pass on real frames. The built-in test pattern is easier than a game.
- `ofg-bench --game-load` measures how much a GPU-limited game slows down while frames are generated. NVIDIA flow has longer pass times than shader flow but costs the game less: about `2.0` against `3.3 ms` per game frame (`Quality`, `1440p`, RTX 2080).
- The HUD pass skips screen tiles without any HUD, and `Performance` no longer pays for the edge checks it does not use. Identical output. On an RTX 2080 at `1440p` the pass went from `0.225` to `0.150 ms` in `Performance` and from `0.242` to `0.215 ms` in `Quality` with NVOFA (HLSL).
- The warp pass skips flow candidates that cannot win, with identical output. On Intel Iris Xe at `1080p` `Balanced`, the pass went from `1.78` to `1.32 ms` and the full cycle from `5.89` to `4.97 ms` (0.2.3: `5.13 ms`).
- `CSFlowLevel` compiles in about 2 seconds with `fxc` instead of 43, with identical output on the evaluation scenes. This speeds up builds and start-up when a precompiled shader is missing.
- The GUI explains in plain words why a session stopped and shows the average output FPS.
- CTest tests time out after 120 seconds.

### Added
- `tests/test_installer.ps1`, run in CI: installs and uninstalls the release package and checks that other files survive.
- `ofg-test-target --lifecycle`, which moves (to a second monitor if there is one), resizes, minimizes, hides, freezes and unfocuses the test window.
- Session statistics for achieved output FPS, pauses, display rate, driver-reset recoveries, hitches, longest present gap, and swapchain latency timeouts. Medians alone hid stalls.
- `ofg-bench --eval-scenes` / `--eval-frames` quality evaluation with diagnostic images.
- `ofg-test-target --jitter-pct` and `--gpu-load` for repeatable uneven-pacing and busy-GPU tests.
- `ofg-test-target --frame-times FILE` replays recorded frame times, and `ofg-bench --eval-csv FILE` writes per-frame scores, for testing against recorded gameplay.
- `ofg-bench` keeps the GPU busy between timed cycles (`--gpu-stress 6` by default). An idle GPU lowers its clocks, which made passes read up to four times too slow at `4K`. `--eval-csv` also records sharpness relative to the real frame.
- Deterministic pacing simulation (`tests/pacer_sim.h`) covering 30-120 FPS sources on 120/144 Hz displays.

## [0.2.3] - 2026-12-15

### Added
- **Handheld Gaming PCs & Laptops Guide (`docs/HANDHELDS.md`, `README.md`):**
  - Tested `open-framegen` on **AMD Ryzen Z1 Extreme / Radeon 780M** (`1920x1080 @ 120 Hz` FreeSync, Windows 11) and hybrid **NVIDIA GeForce RTX 3050 Ti Laptop GPU + Intel Iris Xe Graphics** (`2400x1600`, Windows 11) across `ofg-bench`, GPU compute suites, GUI smoke tests, and live `WGC` sessions, and updated hardware testing tables in `README.md`, `CONTRIBUTING.md`, `profiles/README.md`, and `profiles/community/ofg-test-target.json`.
  - Documented handheld PC compatibility (ROG Ally / Ally X, ROG Xbox Ally / Xbox Ally X, Lenovo Legion Go / Go S / Go 2, MSI Claw / Claw 7 AI+ / Claw 8 AI+, Acer Nitro Blaze 7 / 8 / 11, Steam Deck, Ayaneo, GPD, OneXPlayer, Zotac Zone), direct **AFMF 2 / 2.1** comparison and tandem-use warning, and battery/TDP/thermal notes.
- **Configurable Test Target Resolution (`tools/ofg_test_target/main.cpp`):**
  - Added optional `--width`, `--height`, `--x`, and `--y` flags (defaulting to `320x240` at `48,48`) for multi-resolution live capture benchmarking.

### Changed
- **Release Packaging & Documentation (`CMakeLists.txt`, `scripts/`, `packaging/`, `docs/HANDHELDS.md`, `CONTRIBUTING.md`, `.github/workflows/`):**
  - Bundled `docs/*.md` across all Windows, Linux, and macOS release archives, `Install.ps1`, Inno Setup installer, and CMake/CPack `install(...)` rules.
  - Updated `scripts/generate_release_notes.ps1` with the AMD Radeon 780M and RTX 3050 Ti Laptop / Intel Iris Xe baselines, clarified handheld APU/display/AFMF 2 notes in `docs/HANDHELDS.md`, improved `DxgiDupCapture` adapter/HRESULT error reporting, and aligned CI check references to `build-and-test`.

## [0.2.2] - 2026-12-15

### Fixed
- **macOS (`src/platform/macos/macos_platform.mm`):**
  - Replaced blocking `dispatch_sync` overlay creation and uninterruptible startup waits with interruptible `WakeSignal`-backed async waits so closing the GUI window during shader compilation or ScreenCaptureKit startup never deadlocks with `windowWillClose:`.
- **Linux (`src/platform/linux/linux_platform.cpp`):**
  - Fixed `XSetErrorHandler` ABI signature and saved/restored the previous process-global X11 error handler via a thread-safe RAII guard instead of overwriting GTK3/GDK's handler.
  - Probed `XCompositeNameWindowPixmap` directly when `XCompositeRedirectWindow` returns `BadAccess` (compositing WM already owns redirection), refreshed the backing pixmap on resize, and called `XCompositeUnredirectWindow` on cleanup only when this session performed the redirect.
- **POSIX Updater (`src/app/updater.cpp`):**
  - Replaced deterministic `/tmp` staging paths with private `mkdtemp` directories (`open-framegen-update-XXXXXX` / `open-framegen-fetch-XXXXXX`) cleaned up on all error and completion paths.

## [0.2.1] - 2026-12-15

### Fixed
- **macOS (`src/platform/macos/`):**
  - Fixed a main-thread deadlock when closing the `OpenFrameGen` window while a Metal session is active (`dispatch_async` overlay teardown and `WakeSignal` stop notification).
  - Fixed `open-framegen` CLI live sessions missing an overlay window by running an `NSApplicationActivationPolicyAccessory` main loop, aligned `overlay_win` Y-coordinates to the primary screen (`[NSScreen screens][0]`), pinned `CAMetalLayer.contentsScale = 1.0`, and added window move/resize tracking plus foreground gating.
  - Wired GPU adapter selection, full profile settings, async system checks, and interactive update prompts into the macOS Cocoa GUI.
- **Linux (`src/platform/linux/`):**
  - Added optional `libXcomposite.so.1` offscreen window pixmap capture to prevent overlay self-capture feedback loops, plus overlay move/resize tracking, `_NET_ACTIVE_WINDOW` foreground gating, and `WakeSignal` stop waking.
  - Fixed the GTK3 GUI window list refresh (`gtk_combo_box_text_remove_all`), added async system checks, and surfaced worker exit/error states via `g_idle_add`.
- **POSIX Updater & Clock (`src/app/updater.cpp`, `src/core/clock_posix.cpp`):**
  - Prevented `-macos-universal-SHA256.txt` from overwriting architecture-specific macOS SHA-256 manifests, eliminated zombie helper processes via detached double-fork, unlinked running binaries before `tar -xzf` to avoid `ETXTBSY`, cleaned up failed partial downloads, and supported GUI relaunch on POSIX.
  - Prevented `QpcClock::sleep_until_us_interruptible` from oversleeping by a full `1 ms` `poll()` quantum when `< 1.5 ms` remains before the spin margin.
  - Standardized Windows `-SHA256.txt` output to LF line endings in `scripts/package_release.ps1`.

## [0.2.0] - 2026-12-15

### Added
- **Native Windows GUI (`OpenFrameGen.exe`):**
  - Automatic Windows 10/11 Light & Dark theme synchronization (`AppsUseLightTheme` + live `WM_SETTINGCHANGE` updates, `DWMWA_USE_IMMERSIVE_DARK_MODE`, rounded cards, custom toggle switches, owner-drawn buttons, status indicator, and GPU status badge).
  - Exposed **Quality Preset** (`Auto`, `Quality`, `Balanced`, `Performance`) and **GPU Adapter** (`Auto` or specific enumerated GPU) controls directly in the GUI and CLI (`--quality`, `--adapter`, `--version`).
- **Broad GPU & Handheld APU Support:**
  - Multi-GPU DXGI adapter enumeration (`enumerate_hardware_adapters`) and `IDXGIFactory6` high-performance GPU preference (`DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE`) for Optimus / AMD Advantage laptops.
  - Cross-adapter `IDXGIOutputDuplication` sharing (`IDXGIResource1::CreateSharedHandle` + `ID3D11Device1::OpenSharedResource1`) when the target monitor is attached to a different GPU than the compute adapter.
  - `UnifiedMemoryArchitecture` (UMA) detection and three HLSL quality presets (`Quality`, `Balanced` sparse 5x5 level-1 search, `Performance` 1/8-res flow + bilinear warp) for integrated GPUs and Windows handhelds such as the **ASUS ROG Ally (AMD Z1 / Z1 Extreme / Radeon 780M)**, Steam Deck, and Intel Arc/Iris Xe.
  - Accurate NVIDIA `NVOFA` probing in `nvof_probe.cpp` using `nvCreateOpticalFlowD3D11` and `NV_OF_CAPS_SUPPORTED_OUTPUT_GRID_SIZES` so Pascal (GTX 10-series) and `TU117` (GTX 1650) cards report and transition cleanly to HLSL compute.
- **Versioned Release Packaging, Updater & Community Profiles:**
  - Standalone zero-dependency MSVC static runtime (`/MT`) release builds with embedded `VS_VERSION_INFO` and CMake-configured `app.manifest`.
  - Zero-config **Auto-attach** using read-only Toolhelp32 executable matching (`CreateToolhelp32Snapshot`, zero `OpenProcess`), Windows `GameConfigStore` lookup, and borderless-fullscreen detection.
  - Default **Kernel Anti-Cheat Protection** blocking manual, auto-attach, and CLI attachment to protected games unless explicitly allowed on a per-game basis in **Settings...** after acknowledging the risk warning (or `--allow-anticheat` on CLI for a single run).
  - **Community Profiles** (`profiles/community/*.json`), `--list-profiles` / `--export-profile` CLI commands, schema validation (`scripts/validate_profiles.ps1`), and dedicated PR template.
  - Built-in **Update Checker & SHA-256-Verified Updater** (`Updates` button in GUI, `--check-update` / `--update` in CLI) using WinHTTP and Windows CNG (`bcrypt.dll`).
  - Versioned release packaging scripts (`scripts/package_release.sh`, `scripts/package_release.ps1`), CPack ZIP support, self-contained `Install.ps1` / `Uninstall.ps1`, Inno Setup installer script (`packaging/OpenFrameGen.iss`), release notes generator (`scripts/generate_release_notes.ps1`), and automated tag/release GitHub Actions workflows.
  - Public documentation (`README.md`, `docs/ARCHITECTURE.md`, `docs/LINUX_ROADMAP.md`, `CONTRIBUTING.md`, `SECURITY.md`, PR/issue templates) with explicit hardware and platform testing notices.
- **Linux & macOS Cross-Platform Support:**
  - **Linux (`src/platform/linux/`, `shaders/vulkan/`):** Native Vulkan 1.2+ compute pipeline (11 GLSL 450 compute shaders compiled to SPIR-V), X11/XWayland window enumeration/capture/click-through overlay, `clock_nanosleep(CLOCK_MONOTONIC)` high-resolution pacing, dynamic GTK3 GUI (`OpenFrameGen`), `open-framegen` CLI, `ofg-bench`, Mesa Lavapipe `--software` support, and `scripts/package_linux.sh` (`-linux-x86_64.tar.gz`).
  - **macOS (`src/platform/macos/`, `shaders/metal/`):** Native Apple Silicon Metal compute pipeline (`open_framegen.metal`), zero-copy `ScreenCaptureKit` (`IOSurface`) capture, `CAMetalLayer` click-through overlay (`NSWindowSharingNone`), Cocoa `NSApplication` GUI (`OpenFrameGen`), `open-framegen` CLI, `ofg-bench`, and `scripts/package_macos.sh` (`-macos-arm64.tar.gz`).
  - **Multi-Platform POSIX Support:** Cross-platform user settings/XDG & Application Support paths (`src/app/user_settings.cpp`), POSIX SHA-256-verified `.tar.gz` updater (`src/app/updater.cpp`), and parallel Windows/Linux/macOS CI + Release artifact packaging workflows.

### Changed
- Cleared hardcoded default game filter (`UserSettings::window_filter`) and defaulted Target Rate to `Auto (Display Hz)` for cleaner first-run defaults.
- Updated `CSHudDilate` with an early-out fast path on seed pixels and radius scaling in `Performance` mode.

## [0.1.0] - 2026-12-15

### Added
- Initial Direct3D 11 zero-injection frame-generation pipeline (`WGC` + `DXGI OutputDuplication` fallback, `DirectComposition` / `ALLOW_TEARING` click-through overlay, continuous-phase `FramePacer`, HLSL `cs_5_0` motion/disocclusion/HUD/warp shaders, optional `NVOFA` hardware backend, `OpenFrameGen.exe` GUI, `open-framegen.exe` CLI, `ofg-bench.exe`, and 13 automated CTest suites).
