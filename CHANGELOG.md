# Changelog

All notable changes to `open-framegen` are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added
- **Repeat the last frame instead of showing a bad one (Windows, off by default):** Every generated frame gets a score from 0 to 100, the share of the picture whose motion can be trusted. Set a minimum with the **Min. Score** slider in **Test & Tune...** (Advanced), `"min_frame_score"` in `settings.json` or a profile, or `--min-score`. Frames below it are replaced by a repeat of the last real frame. The lab shows the current score and how many frames were repeated, and the FPS overlay shows the score while a minimum is set. Scoring costs about `0.01 ms` per game frame.
- **Sharper motion with a small neural network (Windows with NVIDIA flow, experimental, off by default):** **Neural Motion** in **Test & Tune...** (Advanced), `--neural`, or `"neural": true` in `settings.json` or a profile. The network corrects NVIDIA's motion and never paints pixels itself. On 11 clips from the same recording as the training footage (other parts of it) the picture gains `0.31 dB` and tearing drops by a fifth, for about `1.7 ms` more per game frame for `60 -> 120 FPS` at `1440p` on an RTX 2080 (`2.6 ms` when the game already uses the whole GPU, `6.6 ms` for `60 -> 240 FPS`). It was trained on a recording of a single game and has not been tested in a live game session. The training tools are in `tools/neural`.

### Changed
- **Much sharper fast motion without NVIDIA flow (HLSL, Vulkan, Metal):** The shader motion search now looks up to `96 px` further out at its coarsest step and compares larger patches there. Quick camera turns that came out as a blurry double image are now mostly sharp. On 11 recorded clips `Quality` gains `0.46 dB`, `Balanced` `0.45` and `Performance` `0.42`, a bit over a third of the distance to NVIDIA flow. It adds about `0.15 ms` of pass time per game frame at `1440p` on an RTX 2080. Together with the icon fix below, frame generation cost a GPU-limited game about `3.2 ms` per frame in `Quality` and `Balanced` and `2.0` in `Performance`, against `2.6`, `2.5` and `1.4` before. The wider search below adds about `0.2 ms`. In `Performance` the HUD score drops by `0.06 dB`.
- **Very fast camera turns stay sharp (Windows only so far):** Motion of more than about `96 px` per frame was out of reach, so whole frames came out as a double image. A new search on a `1/32` size copy reaches `384 px` sideways and `256 px` up and down. It is trusted only where most of the surrounding blocks report the same motion. On the recorded clips the worst frames gain up to `2.8 dB`, the average `0.10` to `0.13 dB`. It adds about `0.1 ms` of pass time. With NVIDIA flow, which follows most fast turns by itself but loses the fastest, the new search repairs only the places where the hardware's result fits clearly worse. That costs a game about `0.2 ms` per frame.
- **The motion search remembers (HLSL, Vulkan, Metal):** The shader search now also tries the motion of the last frame. Continuous motion such as scrolling text shows fewer double images. On 11 recorded clips the picture gains `0.10 dB` and the HUD `0.05 dB` in all three presets, for about `0.02 ms` per game frame.
- **Faster coarse motion search (HLSL):** The coarsest level now tests many positions at once instead of one after another. Same picture, `0.04 ms` less per game frame.
- **HUD icons stay whole (HLSL, Vulkan, Metal):** Moving scenery no longer eats into the solid inside of icons and key caps. It costs about `0.03 ms` per generated frame. Thin text and bars over fast, detailed scenery can still break up.
- **No more ghost icons (all backends):** Where no motion fits, the scenery beside a HUD icon could show a shifted copy of it. Samples from the solid inside of an icon are now left out.
- **Cleaner scrolling text (all backends):** When a page started to scroll, some of its letters were taken for fixed HUD and held in place, which left specks around the text. The HUD detection now checks whether the surroundings move along with a pixel. On a recorded menu the specks drop by more than a third and the picture gains `0.7 dB`. It costs up to `0.08 ms` per game frame, together with the next change. Letters that slide in from under a border still tear there.
- **Grey HUD holds in camera turns (all backends, `Quality` and `Balanced`):** Crosshairs, scales and numbers in a colour close to the scenery came apart while the camera turned. Every pixel now remembers how much movement it has withstood, and after about `32 px` and at least four frames it is safe. In artificial scenes with grey marks, `2.5%` of their pixels break later in a turn, down from `18%`, and `13%` in its first eight frames, down from `17%`.
- **Fewer ghosts of bars and numbers (all backends):** In fast motion near the screen edge, pieces of a health bar or its numbers could show up a second time in the scenery. Still HUD is now left out there too. Most of these copies are gone; a few faint flecks and small labels can remain. It costs about `0.01 ms` per generated frame.

## [0.3.0] - 2026-12-24

Better looking generated frames, steadier output, and a fix for an uninstaller that could delete your own files. On seven clips of recorded action gameplay the generated frames average `25.2 dB` with NVIDIA flow, up from `22.7 dB` in 0.2.3 (PSNR against the real frame, RTX 2080). Not yet tested in a live game session.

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
- **Updating from PowerShell 7:** `--update` failed to unpack the portable ZIP when the app was started from PowerShell 7. **Affects 0.2.3 and earlier:** if it fails, start the update from the app or `cmd`.

### Changed
Figures are for an RTX 2080 at `1440p` unless noted, on game frames.

- **Better motion (HLSL, Vulkan, Metal):** Bidirectional NVOFA with midpoint resolve, wider candidate search in the shader flow, and edge-aware flow selection in the warp.
- **Colour-aware motion search (HLSL, Vulkan, Metal):** Shader flow matches brightness plus a red-blue difference, so it no longer loses an object whose brightness matches the background. In `test_disocclusion` the leading edge of a fast object went from `17` to `32 dB`.
- **No more shards in fast action (HLSL, Vulkan, Metal):** Where the motion of a whole area is noise (spinning characters, flames, flashes), the picture used to break into hard-edged fragments. Such areas now mix the two real frames, moved along with their surroundings where that fits better. On 11 recorded clips this alone leaves about half as many torn blocks. The effect itself shows as a soft double image, and a few coloured flecks can appear next to HUD elements.
- **See-through HUD (HLSL, Vulkan, Metal):** Outlines, labels and round buttons that let the scene show through are recognised by edges that stay put, not only by constant colour, and HUD pixels are no longer pulled into the scenery next to them.
- **HUD over busy scenery (HLSL, Vulkan, Metal; `Quality` and `Balanced`):** The HUD mask also averages edges over about 12 frames, so labels and portraits over fast, detailed scenery are recognised. It uses 4 bytes of VRAM per pixel. The faintest labels can still break up, and scrolling menus lose `0.2-0.3 dB`.
- **Better hardware flow at `1440p` and `4K` (NVOFA, `Quality`):** The driver's "medium" level is chosen by the size the flow runs at, not the frame size. It adds about `0.7 ms` at `1440p` and `1.7 ms` at `4K`. `Balanced` keeps the faster level.
- **Cheaper shader motion search and warp (HLSL, Vulkan, Metal):** With practically the same scores, the `Quality` search went from about `1.34` to `0.55 ms` during development and the warp from `0.41` to about `0.33 ms` per generated frame. A full cycle takes about `3.7 ms` with NVOFA, `1.7 ms` in `Quality`, `1.6 ms` in `Balanced` and `0.9 ms` in `Performance`.
- **Cheaper HUD pass (HLSL):** It skips screen tiles without any HUD, and `Performance` no longer pays for edge checks it does not use.
- `CSFlowLevel` compiles in about 2 seconds with `fxc` instead of 43. This speeds up builds and start-up when a precompiled shader is missing.
- The GUI explains in plain words why a session stopped and shows the average output FPS.
- CTest tests time out after 120 seconds.

### Added
- **Automatic updates (Windows):** Settings and the tray menu have two new switches, both off by default. One checks GitHub Releases at startup and once a day and shows a notification. The other also installs the update when no session or command-line tool is running, then restarts the app where it was. A version is tried only once this way, so a failing update cannot loop.
- Portable updates put the old version back if a file cannot be replaced, and the app restarts after a failed update.
- `tests/test_installer.ps1`, run in CI: installs and uninstalls the release package and checks that other files survive.
- `ofg-test-target --lifecycle`, which moves (to a second monitor if there is one), resizes, minimizes, hides, freezes and unfocuses the test window.
- Session statistics for achieved output FPS, pauses, display rate, driver-reset recoveries, hitches, longest present gap, and swapchain latency timeouts. Medians alone hid stalls.
- `ofg-bench --eval-scenes` / `--eval-frames` quality evaluation with diagnostic images. `--eval-step N` tests moments other than the midpoint.
- `ofg-bench --game-load` measures how much a GPU-limited game slows down while frames are generated: about `2.1 ms` per game frame with NVOFA, `2.6` in `Quality`, `2.5` in `Balanced` and `1.4` in `Performance`. Repeats differ by up to about `0.8 ms`.
- `ofg-bench --timing-frames <dir>` times each pass on real frames. The built-in test pattern is easier than a game.
- `ofg-test-target --jitter-pct` and `--gpu-load` for repeatable uneven-pacing and busy-GPU tests.
- `ofg-test-target --frame-times FILE` replays recorded frame times, and `ofg-bench --eval-csv FILE` writes per-frame scores, for testing against recorded gameplay.
- `ofg-bench` keeps the GPU busy between timed cycles (`--gpu-stress 6` by default). An idle GPU lowers its clocks, which made passes read up to four times too slow at `4K`. `--eval-csv` also records sharpness relative to the real frame and the share of torn blocks.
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
