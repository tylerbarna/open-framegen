# open-framegen

An open-source (**MIT**), zero-injection **Windows 10 / 11 Direct3D 11** real-time frame-generation utility (`60 -> 120 / 144 / 165 / 240 Hz`, arbitrary continuous-phase interpolation, `2x / 3x / 4x` multipliers) for borderless and windowed applications.

`open-framegen` runs completely outside the target game process: it captures compositor frames via `Windows.Graphics.Capture` (`WGC`) or `IDXGIOutputDuplication`, computes optical flow, forward-backward disocclusion masks, and static-HUD preservation strictly in GPU VRAM, and presents paced frames through a click-through `DirectComposition` / `ALLOW_TEARING` overlay window.

---

## Key Features

- **Anti-Cheat Safe by Construction:** Never opens target process handles (`OpenProcess`), never reads/writes target memory, and never injects DLLs or kernel drivers.
- **Broad GPU Support (NVIDIA, AMD, Intel):**
  - **Universal HLSL `cs_5_0` Compute Pipeline** works on AMD Radeon / RDNA APUs (**ASUS ROG Ally Z1 / Z1 Extreme**, desktop RX series), Intel Arc / Iris Xe, and older NVIDIA cards (GTX 10-series, GTX 1650).
  - **Optional NVIDIA `NVOFA` Hardware Acceleration** dynamically loads driver-resident `nvofapi64.dll` on supported RTX GPUs (`~0.035 ms` flow pass at `1440p`).
  - **Automatic GPU-Matched Quality Presets** (`Quality`, `Balanced`, `Performance`) + multi-GPU adapter selection for Optimus / hybrid laptops.
- **Arbitrary Refresh Rates & VRR:** Smooth continuous-phase scheduling for `120`, `144`, `165`, `240 Hz`, `Auto (Display Hz)`, or `2x/3x/4x` multipliers, with optional **VRR Reflex Ceiling (`-3 Hz`)** and **`ALLOW_TEARING`** FreeSync / G-Sync support.
- **Static-HUD Protection & Scene-Cut Guard:** 3-frame temporal stationarity detection keeps minimaps, health bars, and subtitles crisp while panning, and hard scene cuts fall back to bit-exact frame passthrough.
- **Safety Guardrails Built In:** Global panic exit hotkey (`Ctrl+Shift+F12`), automatic overlay pause/hide on `Alt+Tab` or minimize, self-capture exclusion (`WDA_EXCLUDEFROMCAPTURE`), and a `3.0 s` render-stall dead-man watchdog.

---

## Installation (Windows 10 / 11 x64)

### Requirements
- **OS:** Windows 10 (version 1903+) or Windows 11, 64-bit
- **GPU:** Any Direct3D 11.0+ GPU (AMD, NVIDIA, or Intel)
- **Runtime:** Zero external dependencies (release binaries statically link the MSVC runtime)

### Option A: Windows Installer (`OpenFrameGen-v0.2.0-win64-Setup.exe`)
1. Download `OpenFrameGen-v0.2.0-win64-Setup.exe` from the [Releases](https://github.com/tylerbarna/open-framegen/releases) page.
2. Run the installer (installs per-user to `%LOCALAPPDATA%\Programs\OpenFrameGen` without requiring administrator privileges).
3. Launch **OpenFrameGen** from the Start Menu.

### Option B: Portable ZIP Archive (`open-framegen-v0.2.0-win64.zip`)
1. Download and extract `open-framegen-v0.2.0-win64.zip` to any folder.
2. Run `OpenFrameGen.exe` directly for portable use, **or** right-click `Install.ps1` -> **Run with PowerShell** (or run in PowerShell) to install to `%LOCALAPPDATA%\Programs\OpenFrameGen`, add a Start Menu shortcut, and add `open-framegen.exe` to your user `PATH`:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\Install.ps1
   ```
   To uninstall later, run `Uninstall.ps1` in the install folder (or remove via **Windows Settings -> Installed apps**).

---

## Quick Start

### Desktop GUI (`OpenFrameGen.exe`)
1. Launch your game in **Borderless Windowed** or **Windowed** mode and cap its in-game framerate to a stable baseline (for example `60 FPS` on a `120/144/165 Hz` monitor, or `40 FPS` on a `120 Hz` handheld).
2. Open **OpenFrameGen** from the Start Menu:
   - Select your game from **Window** (or enter a **Title Match** substring and click **Save** to create a per-game profile).
   - Choose **Target Rate** (`Auto (Display Hz)`, `120`, `144`, `165`, `240`, `2x`, `3x`, `4x`, or a custom number).
   - Leave **Engine** and **Quality** on `Auto` (or pick `Balanced` / `Performance` on integrated GPUs & handhelds).
   - On FreeSync / G-Sync displays, enable **VRR Reflex Ceiling (-3 Hz)** and **Allow Tearing**.
   - Click **Test & Tune...** to verify monitor refresh rate, VRR tearing, GPU/CPU timing, and tune HUD/ghosting thresholds against built-in 2D/3D test scenes.
3. Click **Start Frame Generation** (or enable **Auto-attach** + **Start Minimized to Tray**).
4. Press **`Ctrl+Shift+F12`** at any time to immediately stop frame generation and remove the overlay.

Settings and per-window profiles are saved locally in `%APPDATA%\OpenFrameGen\settings.json`.

### CLI (`open-framegen.exe`)
```powershell
# Inspect all detected GPUs, UMA/iGPU status, ALLOW_TEARING, and NVOFA readiness
open-framegen.exe --probe

# Run CPU, timer, display, GPU, and pipeline timing compatibility checks
open-framegen.exe --check

# List visible capturable windows
open-framegen.exe --list-windows

# Attach to a game at 144 Hz with VRR clamp and FPS HUD
open-framegen.exe --window-title "Elden Ring" --target-fps 144 --vrr-clamp --allow-tearing --show-fps

# Run on a handheld / iGPU using 3x multiplier and Performance preset
open-framegen.exe --window-title "My Game" --target-fps 3x --quality performance --vrr-clamp --allow-tearing

# Select a specific GPU adapter on hybrid laptops and load a saved profile
open-framegen.exe --profile "Elden Ring" --adapter 0
```

Run `open-framegen.exe --help` for the complete list of flags.

---

## GPU & Handheld Compatibility

| Hardware Class | Motion Engine | Default `Auto` Quality | Notes |
| :--- | :--- | :--- | :--- |
| **NVIDIA RTX 20 / 30 / 40 / 50** (Turing `TU10x`+, Ampere, Ada, Blackwell) | `NVOFA` (hardware ASIC) | `Quality` | Uses driver `System32\nvofapi64.dll` automatically |
| **NVIDIA GTX 10-series & GTX 1650 (`TU117`)** | `HLSL Compute` | `Quality` | Hardware lacks NVOFA; automatically uses HLSL |
| **AMD Radeon RX 5000 / 6000 / 7000 / 9000** | `HLSL Compute` | `Quality` | Full FreeSync / `ALLOW_TEARING` support |
| **AMD RDNA3 / RDNA2 APUs (ASUS ROG Ally Z1 / Z1 Extreme, Radeon 780M, Steam Deck Windows)** | `HLSL Compute` | `Balanced` (`1080p`) / `Performance` (`>1080p`) | Detected via D3D11 `UnifiedMemoryArchitecture`; try `Performance` at 15W TDP |
| **Intel Arc & Iris Xe** | `HLSL Compute` | `Balanced` (iGPU) / `Quality` (Arc dGPU) | Supports hybrid multi-GPU laptops via `DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE` |

### Measured `2560x1440` (`60 -> 144 Hz`) Cycle Timings (`ofg-bench.exe`, NVIDIA RTX 2080)

| Mode | Pass 1 (Motion Flow) | Pass 4 (Warp / Frame) | Median Full Cycle (P99) |
| :--- | :--- | :--- | :--- |
| `NVOFA` (`Quality`) | `0.035 ms` | `0.280 ms` | `1.031 ms` (`1.314 ms`) |
| `HLSL` (`Quality`) | `2.343 ms` | `0.256 ms` | `3.208 ms` (`3.545 ms`) |
| `HLSL` (`Balanced`) | `1.042 ms` | `0.270 ms` | `1.968 ms` (`2.890 ms`) |
| `HLSL` (`Performance`) | `0.543 ms` | `0.154 ms` | `1.197 ms` (`1.360 ms`) |

### Tips for ASUS ROG Ally & Windows Handhelds
- Set the game to **Borderless Windowed** at `900p` or `1080p` and cap the game to **`40 FPS`** (with **Target Rate** `3x` or `120`) or **`60 FPS`** (`2x` / `120`).
- Enable **VRR Reflex Ceiling (-3 Hz)** + **Allow Tearing** to stay inside the Ally's `48-120 Hz` FreeSync window (`117 Hz` target).
- Use **Quality: `Balanced`** on `25W/30W Turbo`, or **`Performance`** on `15W` battery mode to minimize APU contention.

---

## Building from Source

### Prerequisites
- Windows 10/11 (x64)
- Visual Studio 2019 or 2022 (`Desktop development with C++` + Windows 10 SDK `10.0.19041.0` or newer)
- CMake 3.20+ and Ninja

### Native Windows (Developer PowerShell for VS)
```powershell
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -S . -B build
cmake --build build -- -j 4
ctest --test-dir build --output-on-failure

# Optional: create versioned portable ZIP (+ Inno Setup installer if ISCC.exe is installed)
./scripts/package_release.ps1 -BuildDir "$PWD\build" -OutDir "$PWD\dist"
```

### WSL2 (Cross-Invoking MSVC)
```bash
bash scripts/build_and_test.sh       # Builds Release targets + runs 13/13 GPU & WARP CTests
bash scripts/package_release.sh      # Stages versioned ZIP + SHA256 checksums in dist/
bash scripts/install_windows_app.sh  # Installs locally to %LOCALAPPDATA%\Programs\OpenFrameGen
bash scripts/test_live_session.sh    # Runs self-terminating live WGC + overlay smoke test
```

---

## Documentation & Roadmap

- [**Architecture & Pipeline Design**](docs/ARCHITECTURE.md): VRAM ring buffer, HLSL/NVOFA contracts, disocclusion, static-HUD masking, and continuous-phase pacer math.
- [**Linux Porting Roadmap**](docs/LINUX_ROADMAP.md): Planned PipeWire + Vulkan compute + Wayland/Gamescope architecture (`open-framegen` currently targets Windows 10/11 D3D11).
- [**Changelog**](CHANGELOG.md): Versioned release notes.
- [**Contributing**](CONTRIBUTING.md) & [**Security Policy**](SECURITY.md).

## License

Licensed under the [MIT License](LICENSE). Optional `NVOFA` interface headers in [`third_party/nvof/`](third_party/nvof/README.md) are MIT-licensed by NVIDIA Corporation; no proprietary NVIDIA binaries are redistributed.
