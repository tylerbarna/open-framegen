# open-framegen

An open-source (**MIT**), zero-injection real-time frame-generation utility (`60 -> 120 / 144 / 165 / 240 Hz`, arbitrary continuous-phase interpolation, `2x / 3x / 4x` multipliers) for **Windows 10 / 11 (Direct3D 11)**, **macOS (Apple Silicon Metal + ScreenCaptureKit)**, and **Linux (Vulkan 1.2 Compute + X11/XWayland)** borderless and windowed applications.

`open-framegen` runs completely outside the target game process: it captures compositor frames via `Windows.Graphics.Capture` / `IDXGIOutputDuplication` on Windows, `ScreenCaptureKit` (`IOSurface`) on macOS, or `X11`/`XWayland` on Linux, computes optical flow, forward-backward disocclusion masks, and static-HUD preservation strictly on GPU compute, and presents paced frames through a transparent click-through overlay.

> **Testing Status:**
> - **Windows:** Validated on physical **NVIDIA GeForce RTX 2080** hardware (plus Microsoft `WARP` software rendering in CI). Other NVIDIA, AMD Radeon/APU, and Intel GPUs use the universal HLSL `cs_5_0` compute path and remain community-untested.
> - **macOS:** Validated on **Apple M1 Pro** (macOS ARM64) with Metal Compute, ScreenCaptureKit, and Cocoa GUI.
> - **Linux:** Validated using **Vulkan 1.2 Compute** via **Mesa Lavapipe** software Vulkan (`WSLg` XWayland capture/overlay + CI); physical Linux GPUs (`RADV`, `ANV`, NVIDIA proprietary) remain untested. Test reports, bug fixes, and community profiles are welcome.

---

## Key Features

- **Zero Process Touch (Out-of-Process):** Never opens target process handles (`OpenProcess`), never reads/writes target memory, and never injects DLLs or kernel drivers. Executable matching uses read-only OS process table snapshots (`CreateToolhelp32Snapshot`).
- **Broad GPU Support (NVIDIA, AMD, Intel):**
  - **Universal HLSL `cs_5_0` Compute Pipeline** for AMD Radeon / RDNA APUs (ROG Ally, desktop RX series), Intel Arc / Iris Xe, and older NVIDIA cards (GTX 10-series, GTX 1650).
  - **Optional NVIDIA `NVOFA` Hardware Acceleration** dynamically loads driver-resident `nvofapi64.dll` on supported RTX GPUs (`~0.035 ms` flow pass at `1440p` on RTX 2080).
  - **Automatic GPU-Matched Quality Presets** (`Quality`, `Balanced`, `Performance`) + multi-GPU adapter selection for Optimus / hybrid laptops.
- **Zero-Config Auto-Attach & Community Profiles:** Leave **Title Match** blank and enable **Auto-attach** to attach automatically to matching saved/community profiles, Windows-recognized games (`GameConfigStore`), or active borderless-fullscreen apps. Bundled profiles live in `profiles/community/`.
- **Arbitrary Refresh Rates & VRR:** Smooth continuous-phase scheduling for `120`, `144`, `165`, `240 Hz`, `Auto (Display Hz)`, or `2x/3x/4x` multipliers, with optional **VRR Reflex Ceiling (`-3 Hz`)** and **`ALLOW_TEARING`** FreeSync / G-Sync support.
- **Static-HUD Protection & Scene-Cut Guard:** 3-frame temporal stationarity detection keeps minimaps, health bars, and subtitles crisp while panning, and hard scene cuts fall back to bit-exact frame passthrough.
- **Built-in Compatibility Check, Test Viewport & Updater:** Verify display/timer/GPU readiness, tune HUD/ghosting thresholds live against 2D/3D test scenes, and check or apply SHA-256-verified updates directly from GitHub Releases.
- **Safety Guardrails Built In:** Global panic exit hotkey (`Ctrl+Shift+F12`), automatic overlay pause/hide on `Alt+Tab` or minimize, self-capture exclusion (`WDA_EXCLUDEFROMCAPTURE`), and a `3.0 s` render-stall dead-man watchdog.

---

## Installation

### Windows 10 / 11 (x64)
- **OS:** Windows 10 (version 1903+) or Windows 11, 64-bit
- **GPU:** Any Direct3D 11.0+ GPU (AMD, NVIDIA, or Intel)
- **Runtime:** Zero external dependencies (release binaries statically link the MSVC runtime)

**Option A — Windows Installer (`OpenFrameGen-v0.2.2-win64-Setup.exe`):**
1. Download `OpenFrameGen-v0.2.2-win64-Setup.exe` from the [Releases](https://github.com/tylerbarna/open-framegen/releases) page.
2. Run the installer (installs per-user to `%LOCALAPPDATA%\Programs\OpenFrameGen` without requiring administrator privileges).
3. Launch **OpenFrameGen** from the Start Menu.

**Option B — Portable ZIP Archive (`open-framegen-v0.2.2-win64.zip`):**
1. Download and extract `open-framegen-v0.2.2-win64.zip` to any folder.
2. Run `OpenFrameGen.exe` directly for portable use, **or** run `Install.ps1` in PowerShell to install to `%LOCALAPPDATA%\Programs\OpenFrameGen`, add a Start Menu shortcut, and add `open-framegen.exe` to your user `PATH`:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\Install.ps1
   ```
   To uninstall later, run `Uninstall.ps1` in the install folder (or remove via **Windows Settings -> Installed apps**).

### macOS (`open-framegen-v0.2.2-macos-arm64.tar.gz`)
- **Requirements:** Apple Silicon macOS with Metal + ScreenCaptureKit (grant **Screen & System Audio Recording** in System Settings when capturing windows) and `curl`/`tar` for updates.
- Extract the archive and run `./OpenFrameGen` (Cocoa GUI) or `./open-framegen --check` (CLI). Settings live in `~/Library/Application Support/OpenFrameGen/settings.json`.

### Linux (`open-framegen-v0.2.2-linux-x86_64.tar.gz`)
- **Requirements:** Vulkan 1.2+ driver (`vulkan-icd-loader`), X11 or XWayland session (`libX11`, `libXext`, `libXrandr`, optional `libXcomposite` for offscreen window capture), and GTK3 (`libgtk-3-0`) for the desktop GUI (`open-framegen` CLI runs headless or without GTK3).
- Extract the archive and run `./OpenFrameGen` (GTK3 GUI) or `./open-framegen --check` (CLI). Settings live in `$XDG_CONFIG_HOME/open-framegen/settings.json` (`~/.config/open-framegen/settings.json`).

---

## Quick Start

### Desktop GUI (`OpenFrameGen.exe`)
1. Launch your game in **Borderless Windowed** or **Windowed** mode and cap its in-game framerate to a stable baseline (for example `60 FPS` on a `120/144/165 Hz` monitor, or `40 FPS` on a `120 Hz` handheld).
2. Open **OpenFrameGen** from the Start Menu:
   - Select a running app from **Window**, pick a saved or `[Community]` **Profile**, or leave **Title Match** blank with **Auto-attach** enabled to detect active games automatically.
   - Choose **Target Rate** (`Auto (Display Hz)`, `120`, `144`, `165`, `240`, `2x`, `3x`, `4x`, or a custom number).
   - Leave **Engine** and **Quality** on `Auto` (or pick `Balanced` / `Performance` on integrated GPUs & handhelds).
   - On FreeSync / G-Sync displays, enable **VRR Reflex Ceiling (-3 Hz)** and **Allow Tearing**.
   - Click **Test & Tune...** to verify monitor refresh rate, VRR tearing, GPU/CPU timing, and tune HUD/ghosting thresholds against built-in 2D/3D test scenes.
   - Click **Settings...** to configure game auto-detection, startup update checks, tray startup, and per-game kernel anti-cheat allowlist overrides (if desired at your own risk).
   - Click **Updates** (or **Check for Updates...** in the tray menu) to check for newer releases and install SHA-256-verified updates.
3. Click **Start Frame Generation** (or enable **Auto-attach** + **Start Minimized to Tray**).
4. Press **`Ctrl+Shift+F12`** at any time to immediately stop frame generation and remove the overlay.

Settings and per-window profiles are saved locally in `%APPDATA%\OpenFrameGen\settings.json`.

### CLI (`open-framegen.exe`)
```powershell
# Inspect all detected GPUs, UMA/iGPU status, ALLOW_TEARING, and NVOFA readiness
open-framegen.exe --probe

# Run CPU, timer, display, GPU, and pipeline timing compatibility checks
open-framegen.exe --check

# List visible capturable windows and their executables
open-framegen.exe --list-windows

# List saved user profiles and bundled community profiles
open-framegen.exe --list-profiles

# Export a saved profile in Community Profile PR JSON format
open-framegen.exe --export-profile "My Game"

# Check for a newer release or download + verify + apply an update
open-framegen.exe --check-update
open-framegen.exe --update

# Attach to a game by title or executable at 144 Hz with VRR clamp and FPS HUD
open-framegen.exe --window-title "Elden Ring" --target-fps 144 --vrr-clamp --allow-tearing --show-fps

# Run on a handheld / iGPU using 3x multiplier and Performance preset
open-framegen.exe --window-title "My Game" --target-fps 3x --quality performance --vrr-clamp --allow-tearing

# Select a specific GPU adapter on hybrid laptops and load a saved or community profile
open-framegen.exe --profile "OFG Test Target (Reference)" --adapter 0
```

Run `open-framegen.exe --help` for the complete list of flags.

---

## GPU & Handheld Compatibility

> **Note:** Only **NVIDIA GeForce RTX 2080** (plus CI `WARP`) has been verified on physical hardware so far. Other entries below reflect implemented code paths awaiting community verification; please share test results via a [GPU Compatibility Report](.github/ISSUE_TEMPLATE/gpu_compatibility.md).

| Hardware Class | Motion Engine | Default `Auto` Quality | Verification Status |
| :--- | :--- | :--- | :--- |
| **NVIDIA RTX 2080** (Turing) | `NVOFA` (hardware ASIC) | `Quality` | **Tested** (`2560x1440`, WGC & DXGI) |
| **NVIDIA RTX 20 / 30 / 40 / 50** (other models) | `NVOFA` (hardware ASIC) | `Quality` | Untested (community reports welcome) |
| **NVIDIA GTX 10-series & GTX 1650 (`TU117`)** | `HLSL Compute` | `Quality` | Untested (NVOFA fallback probed via `nvCreateOpticalFlowD3D11`) |
| **AMD Radeon RX 5000 / 6000 / 7000 / 9000** | `HLSL Compute` | `Quality` | Untested (community reports welcome) |
| **AMD RDNA3 / RDNA2 APUs (ROG Ally, 780M, Steam Deck Windows)** | `HLSL Compute` | `Balanced` (`1080p`) / `Performance` (`>1080p`) | Untested (UMA heuristic implemented) |
| **Intel Arc & Iris Xe** | `HLSL Compute` | `Balanced` (iGPU) / `Quality` (Arc dGPU) | Untested (hybrid `IDXGIFactory6` preference implemented) |

### Measured `2560x1440` (`60 -> 144 Hz`) Cycle Timings (`ofg-bench.exe`, NVIDIA RTX 2080)

| Mode | Pass 1 (Motion Flow) | Pass 4 (Warp / Frame) | Median Full Cycle (P99) |
| :--- | :--- | :--- | :--- |
| `NVOFA` (`Quality`) | `0.035 ms` | `0.280 ms` | `1.031 ms` (`1.314 ms`) |
| `HLSL` (`Quality`) | `2.343 ms` | `0.256 ms` | `3.208 ms` (`3.545 ms`) |
| `HLSL` (`Balanced`) | `1.042 ms` | `0.270 ms` | `1.968 ms` (`2.890 ms`) |
| `HLSL` (`Performance`) | `0.543 ms` | `0.154 ms` | `1.197 ms` (`1.360 ms`) |

### Tips for Windows Handhelds & iGPUs
- Set the game to **Borderless Windowed** at `900p` or `1080p` and cap the game to **`40 FPS`** (with **Target Rate** `3x` or `120`) or **`60 FPS`** (`2x` / `120`).
- Enable **VRR Reflex Ceiling (-3 Hz)** + **Allow Tearing** to stay inside the panel's FreeSync window (`117 Hz` on a `120 Hz` display).
- Try **Quality: `Balanced`** on higher TDP modes or **`Performance`** on `15W` battery mode to reduce shader bandwidth.

---

## Community Profiles

Optimized per-game profiles live in [`profiles/community/`](profiles/community/) and are bundled in every release. See [`profiles/README.md`](profiles/README.md) for the schema and instructions on submitting a tuned profile via Pull Request.

---

## Building from Source

### Windows (Developer PowerShell for VS)
- Prerequisites: Visual Studio 2019/2022 (`Desktop development with C++` + Windows 10 SDK `10.0.19041.0`+), CMake 3.20+, Ninja.
```powershell
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -S . -B build
cmake --build build -- -j 4
ctest --test-dir build --output-on-failure

# Optional: validate community profiles and create release ZIP (+ Inno Setup installer if ISCC.exe is installed)
./scripts/validate_profiles.ps1
./scripts/package_release.ps1 -BuildDir "$PWD\build" -OutDir "$PWD\dist"
```

### WSL2 (Cross-Invoking Windows MSVC)
```bash
bash scripts/build_and_test.sh       # Builds Release targets + runs GPU & WARP CTests
bash scripts/package_release.sh      # Stages versioned Windows ZIP + SHA256 checksums in dist/
bash scripts/install_windows_app.sh  # Installs locally to %LOCALAPPDATA%\Programs\OpenFrameGen
bash scripts/test_live_session.sh    # Runs self-terminating live WGC + overlay smoke test
```

### Linux (Native Vulkan Compute + X11/XWayland)
- Prerequisites: `cmake`, `ninja-build`, C++20 compiler (`g++`/`clang++`), `libvulkan-dev`, `glslang-tools` (`glslangValidator`), and a Vulkan ICD (`mesa-vulkan-drivers` for Lavapipe/RADV/ANV or proprietary NVIDIA Vulkan).
```bash
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -S . -B build-linux
cmake --build build-linux -j "$(nproc)"
ctest --test-dir build-linux --output-on-failure
bash scripts/package_linux.sh --build-dir build-linux --out-dir dist
```

### macOS (Apple Silicon / Metal + ScreenCaptureKit)
- Prerequisites: Xcode Command Line Tools (`AppleClang` + macOS SDK with `Metal` and `ScreenCaptureKit`), `cmake` 3.20+.
```bash
cmake -DCMAKE_BUILD_TYPE=Release -S . -B build-macos
cmake --build build-macos -j "$(sysctl -n hw.ncpu)"
ctest --test-dir build-macos --output-on-failure
bash scripts/package_macos.sh --build-dir build-macos --out-dir dist
```

---

## Documentation & Roadmap

- [**Architecture & Pipeline Design**](docs/ARCHITECTURE.md): VRAM ring buffer, HLSL/NVOFA contracts, disocclusion, static-HUD masking, and continuous-phase pacer math.
- [**Community Profiles Guide**](profiles/README.md): JSON schema and Pull Request submission guide.
- [**Linux Architecture & Wayland Roadmap**](docs/LINUX_ROADMAP.md): Current Vulkan 1.2 + X11/XWayland implementation and planned pure-Wayland Portal/PipeWire/`wlr-layer-shell` path.
- [**Changelog**](CHANGELOG.md): Versioned release notes.
- [**Contributing**](CONTRIBUTING.md) & [**Security Policy**](SECURITY.md).

## Anti-Cheat Compatibility & Disclaimer

### Kernel Anti-Cheat & Competitive Multiplayer Games
Although `open-framegen` operates entirely out-of-process (`Windows.Graphics.Capture` / `IDXGIOutputDuplication`) without `OpenProcess`, memory modification, or DLL injection, **kernel-level anti-cheat drivers operate at the OS level and can still flag, block, or penalize unsigned topmost transparent overlays (`WS_EX_TOPMOST | WS_EX_TRANSPARENT`) and continuous screen capture**. Furthermore, generated frames add display latency and can be prohibited under competitive fair-play rules.

**By default, `open-framegen` refuses to attach to games detected as using kernel anti-cheat** (both manually and via **Auto-attach**). This includes known protected titles as well as games whose install folders or active session helpers indicate:
- **Riot Vanguard** (*Valorant*, *League of Legends*)
- **FACEIT Anti-Cheat / ESEA** (*Counter-Strike 2* third-party competitive clients)
- **RICOCHET** (*Call of Duty*)
- **EA Javelin** (*Apex Legends*, *Battlefield*, *EA Sports FC*)
- **BattlEye** (*Rainbow Six Siege*, *Escape from Tarkov*, *Destiny 2*)
- **Easy Anti-Cheat** (*Fortnite*, *Rust*)
- **Zakynthos** (*PUBG: Battlegrounds*)
- **nProtect GameGuard** / **Anti-Cheat Expert (ACE)** / **HoYoProtect** (*Genshin Impact*, *Honkai: Star Rail*, *Zenless Zone Zero*)

We advise **against** enabling frame generation for protected multiplayer titles. If you choose to override this safeguard anyway, you must explicitly open **Settings...**, add the specific game executable to the **per-game kernel anti-cheat allowlist**, and acknowledge the risk warning (or pass `--allow-anticheat` on the CLI for a single run). Review each game's Terms of Service before doing so.

### Disclaimer (Use at Your Own Risk)
`open-framegen` is provided **"as is"**, without warranty of any kind, express or implied, as set forth in the [MIT License](LICENSE). **You use this software solely at your own risk.** The authors, maintainers, and contributors assume no responsibility or liability for any hardware, GPU, display, driver, or system issues or damage, data loss, Terms of Service violations, or account restrictions, suspensions, or bans resulting from your use of `open-framegen`.

## License

Licensed under the [MIT License](LICENSE). Optional `NVOFA` interface headers in [`third_party/nvof/`](third_party/nvof/README.md) are MIT-licensed by NVIDIA Corporation; no proprietary NVIDIA binaries are redistributed.
