# open-framegen

`open-framegen` is an open-source (MIT) out-of-process frame generation utility for **Windows 10/11 (Direct3D 11)**, **macOS (Apple Silicon Metal + ScreenCaptureKit)**, and **Linux (Vulkan 1.2 + X11/XWayland)**. It targets borderless and windowed applications with `2x`, `3x`, `4x`, or custom continuous-phase refresh rates (`120`, `144`, `165`, `240 Hz`, or `Auto`).

It captures frames from the OS compositor (`Windows.Graphics.Capture` / `IDXGIOutputDuplication` on Windows, `ScreenCaptureKit` on macOS, `XComposite`/`XGetImage` on Linux), runs optical flow, disocclusion masking, and static-HUD preservation on GPU compute, and presents paced frames in a transparent click-through overlay without injecting into the game process.

> **Testing Status:**
> - **Windows:** Tested on **NVIDIA GeForce RTX 2080** (`2560x1440`), **NVIDIA GeForce RTX 3050 Ti Laptop GPU + Intel Iris Xe Graphics** (Optimus hybrid, `2400x1600`, Windows 11), and **AMD Ryzen Z1 Extreme / Radeon 780M** (`1920x1080 @ 120 Hz` FreeSync, Windows 11), plus Microsoft `WARP` in CI. Other Windows GPUs use the HLSL `cs_5_0` compute path and have not been tested on hardware.
> - **macOS:** Tested on **Apple M1 Pro** (macOS ARM64) with Metal Compute, ScreenCaptureKit, and Cocoa GUI.
> - **Linux:** Tested with **Vulkan 1.2 Compute** on **Mesa Lavapipe** (`WSLg` XWayland and CI). Bare-metal Linux GPUs (`RADV`, `ANV`, proprietary NVIDIA) have not been tested yet; test reports and fixes are welcome.

---

## Key Features

- **Out-of-process capture and overlay:** No `OpenProcess` calls, memory reads/writes, DLL injection, or kernel drivers. Executable matching reads OS process snapshots (`CreateToolhelp32Snapshot` on Windows).
- **Multi-vendor GPU support:**
  - Universal HLSL `cs_5_0` compute shaders on Windows for AMD Radeon / APUs, Intel Arc / Iris Xe, and older NVIDIA cards (GTX 10-series, GTX 1650).
  - Optional NVIDIA `NVOFA` acceleration loading driver-resident `nvofapi64.dll` on RTX GPUs (bidirectional flow pass at `1440p` on RTX 2080: `~1.8 ms` on a test pattern, `2.4-3.4 ms` on game frames).
  - Automatic `Quality`, `Balanced`, and `Performance` presets based on GPU architecture and resolution, plus adapter selection for hybrid/Optimus laptops.
- **Auto-attach and community profiles:** Leave **Title Match** blank with **Auto-attach** enabled to match saved/community profiles, Windows `GameConfigStore` titles, or active borderless-fullscreen apps. Bundled profiles live in `profiles/community/`.
- **Continuous-phase pacing and VRR:** Supports `120`, `144`, `165`, `240 Hz`, `Auto (Display Hz)`, and arbitrary `1.1x-8.0x` multipliers, with `-3 Hz` VRR Reflex ceiling clamping and `ALLOW_TEARING` FreeSync / G-Sync support.
- **Static-HUD masking and scene-cut passthrough:** 3-frame stationarity detection preserves minimaps, health bars, and subtitles while panning, and hard cuts pass source frames through unmodified.
- **Built-in test scene, compatibility check, and updater:** Check timer/display/GPU readiness, tune HUD and ghosting thresholds live on 2D/3D test scenes, and pull SHA-256-verified updates from GitHub Releases.
- **Safety controls:** Global panic hotkey (`Ctrl+Shift+F12`), automatic overlay pause/hide on `Alt+Tab` or minimize, self-capture exclusion (`WDA_EXCLUDEFROMCAPTURE` / `NSWindowSharingNone`), and a `3.0 s` render-stall watchdog.

---

## Installation

### Windows 10 / 11 (x64)
- **OS:** Windows 10 (version 1903+) or Windows 11, 64-bit
- **GPU:** Any Direct3D 11.0+ GPU (AMD, NVIDIA, or Intel)
- **Runtime:** Zero external dependencies (release binaries statically link the MSVC runtime)

**Option A: Windows Installer (`OpenFrameGen-v0.3.0-win64-Setup.exe`)**
1. Download `OpenFrameGen-v0.3.0-win64-Setup.exe` from the [Releases](https://github.com/tylerbarna/open-framegen/releases) page.
2. Run the installer (installs per-user to `%LOCALAPPDATA%\Programs\OpenFrameGen` without requiring administrator privileges).
3. Launch **OpenFrameGen** from the Start Menu.

**Option B: Portable ZIP Archive (`open-framegen-v0.3.0-win64.zip`)**
1. Download and extract `open-framegen-v0.3.0-win64.zip` to any folder.
2. Run `OpenFrameGen.exe` directly for portable use, **or** run `Install.ps1` in PowerShell to install to `%LOCALAPPDATA%\Programs\OpenFrameGen`, add a Start Menu shortcut, and add `open-framegen.exe` to your user `PATH`:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\Install.ps1
   ```
   To uninstall later, run `Uninstall.ps1` in the install folder (or remove via **Windows Settings -> Installed apps**).

### macOS (`open-framegen-v0.3.0-macos-arm64.tar.gz`)
- **Requirements:** Apple Silicon macOS with Metal + ScreenCaptureKit (grant **Screen & System Audio Recording** in System Settings when capturing windows) and `curl`/`tar` for updates.
- Extract the archive and run `./OpenFrameGen` (Cocoa GUI) or `./open-framegen --check` (CLI). Settings live in `~/Library/Application Support/OpenFrameGen/settings.json`.

### Linux (`open-framegen-v0.3.0-linux-x86_64.tar.gz`)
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
   - On FreeSync / G-Sync displays, enable **VRR Reflex Ceiling (-3 Hz)** and **Allow Tearing**. This was the smoothest mode in our tests: a 5-minute `60 -> 141 Hz` session on an RTX 2080 averaged `138.6 FPS` with about one hitch every 6 seconds. Without VRR, output also depends on the Windows compositor, which on the same PC paused for about `20 ms` several times in 10 seconds even with no overlay running.
   - Click **Test & Tune...** to verify monitor refresh rate, VRR tearing, GPU/CPU timing, and tune HUD/ghosting thresholds against built-in 2D/3D test scenes.
   - Click **Settings...** to configure game auto-detection, automatic updates, tray startup, and per-game kernel anti-cheat allowlist overrides (if desired at your own risk).
   - Click **Updates** (or **Check for Updates...** in the tray menu) to check for newer releases and install SHA-256-verified updates.
   - On Windows, OpenFrameGen can keep itself up to date. **Settings...** and the tray menu have two switches, both off by default: **check automatically** (at startup and daily, with a notification) and **install automatically**, which waits until no session is running, restarts the app, and restores the old version if copying the portable ZIP files fails.
3. Click **Start Frame Generation** (or enable **Auto-attach** + **Start Minimized to Tray**).
4. Press **`Ctrl+Shift+F12`** at any time to immediately stop frame generation and remove the overlay.

#### Skipping bad frames
Fast fights and full-screen effects can tear generated frames. With a minimum score, OpenFrameGen repeats the last real frame instead: no tearing, but motion is less smooth while it lasts. It is off by default and currently works on Windows only.

Set it with the **Min. Score** slider in **Test & Tune...** > **Advanced**, or with `--min-score`. Turn on the FPS overlay to see the score in your game (`REP` = repeating). Scores depend on the engine, so start from these values, measured on 11 clips with mostly action scenes:

| Engine | Start with | Frames repeated | Tearing removed |
| :--- | :--- | :--- | :--- |
| `NVOFA` (`Quality`) | `60` | `13%` | `43%` |
| `HLSL` (`Quality`) | `40` | `13%` | `44%` |
| `HLSL` (`Performance`) | `60` | `11%` | `35%` |

#### Sharper motion with a small network (experimental, NVIDIA only)
**Neural Motion** in **Test & Tune...** (Advanced), `--neural`, or `"neural": true` in `settings.json` or a profile, corrects NVIDIA's motion with a small neural network that runs on the graphics card. Nothing is downloaded or sent. It is off by default. Quit OpenFrameGen (also from the tray) before editing `settings.json`, because it writes the file when it closes. The FPS overlay shows `NVOFA+NN` while the network is running.

- **Better:** fast scenery, roads and signs are less often doubled. On 11 test clips the picture gains `0.31 dB`; 83 of 180 frames are clearly better, 6 worse. That is for doubling a 60 FPS game. With longer gaps between real frames the gain shrinks to less than `0.1 dB`. The clips are other parts of the recording that the network was trained on, so expect less in other games.
- **Costs:** at `1440p` on an RTX 2080, `1.7 ms` more per game frame for `60 -> 120 FPS`, `2.3 ms` for `60 -> 144` and `6.6 ms` for `60 -> 240`, because the network runs for every generated frame that is not close to a real one. Best kept to doubling. When the game already uses the whole GPU, each game frame takes about `2.6 ms` longer at `60 -> 120` and generated frames are ready about `4.8 ms` later.
- **Limits:** it has only seen one game and may even make others worse. People and effects in fast fights still break up. Not yet tested in a live game session. It needs the `NVOFA` engine and does nothing with `HLSL`.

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

> Untested entries below reflect implemented code paths; please share results via a [GPU Compatibility Report](.github/ISSUE_TEMPLATE/gpu_compatibility.md).

| Hardware Class | Motion Engine | Default `Auto` Quality | Verification Status |
| :--- | :--- | :--- | :--- |
| **NVIDIA RTX 2080** (Turing) | `NVOFA` (hardware ASIC) | `Quality` | **Tested** (`2560x1440`, WGC & DXGI) |
| **NVIDIA RTX 3050 Ti Laptop** (Ampere, Optimus hybrid) | `NVOFA` (hardware ASIC) | `Quality` | **Tested** (`1280x720` live WGC, `1080p` / `2400x1600` bench) |
| **Intel Iris Xe** (hybrid laptop iGPU) | `HLSL Compute` | `Balanced` (`<=1080p`) / `Performance` (`>1080p`) | **Tested** (`1280x720` live WGC, `720p` / `1080p` bench; Intel Arc dGPU untested) |
| **AMD Ryzen Z1 Extreme / Radeon 780M** | `HLSL Compute` | `Balanced` (`<=1080p`) / `Performance` (`>1080p`) | **Tested** (`1920x1080 @ 120 Hz` FreeSync, WGC & DXGI) |
| **NVIDIA RTX 20 / 30 / 40 / 50** (other models) | `NVOFA` (hardware ASIC) | `Quality` | Untested (community reports welcome) |
| **NVIDIA GTX 10-series & GTX 1650 (`TU117`)** | `HLSL Compute` | `Quality` | Untested (NVOFA fallback probed via `nvCreateOpticalFlowD3D11`) |
| **AMD Radeon RX 5000 / 6000 / 7000 / 9000** | `HLSL Compute` | `Quality` | Untested (community reports welcome) |
| **Other AMD RDNA3 / RDNA2 Handhelds (ROG Ally, Legion Go, Nitro Blaze, Ayaneo, GPD, Steam Deck Windows)** | `HLSL Compute` | `Balanced` (`<=1080p`) / `Performance` (`>1080p`) | Untested (same UMA heuristic; see [Handheld Guide](docs/HANDHELDS.md)) |
| **Intel Arc (dGPU & Core Ultra / MSI Claw)** | `HLSL Compute` | `Balanced` (iGPU) / `Quality` (Arc dGPU) | Untested (hybrid `IDXGIFactory6` preference implemented) |

### Measured `2560x1440` (`60 -> 144 Hz`) Cycle Timings (`ofg-bench.exe`, NVIDIA RTX 2080)

| Mode | Pass 1 (Motion Flow) | Pass 4 (Warp / Frame) | Median Full Cycle (P99) | Full Cycle on Game Frames | Cost to the Game |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `NVOFA` (`Quality`) | `1.88 ms` | `0.31 ms` | `2.87 ms` (`3.89 ms`) | `4.0 ms` | `2.4 ms` |
| `HLSL` (`Quality`) | `0.72 ms` | `0.32 ms` | `1.73 ms` (`2.21 ms`) | `2.0 ms` | `3.5 ms` |
| `HLSL` (`Balanced`) | `0.60 ms` | `0.32 ms` | `1.70 ms` (`2.07 ms`) | `1.9 ms` | `3.5 ms` |
| `HLSL` (`Performance`) | `0.40 ms` | `0.21 ms` | `1.11 ms` (`1.45 ms`) | `1.2 ms` | `2.2 ms` |

- **Pass times and full cycle** use a smooth test pattern.
- **Full cycle on game frames** is the mean over three recorded scenes (`ofg-bench --timing-frames`).
- **Cost to the game** is how much longer each game frame takes when the GPU is the limit, in the same scenes (`ofg-bench --game-load`; repeats differ by up to about 0.8 ms). With `NVOFA` it is lower than the cycle time, because the flow runs on a separate unit while the game keeps rendering.
- With the GPU full, the generated frames are ready about 8, 6, 5 and 3 ms after a game frame arrives (same order as the table), because they share the GPU with the game.

Measured with other GPU work queued between cycles, as in a game, so the GPU runs at full clocks. The tables below were taken without it, so they may read high.

### Measured `1080p` / `2400x1600` (`60 -> 120 Hz`) Cycle Timings (`ofg-bench.exe`, RTX 3050 Ti Laptop & Intel Iris Xe, v0.2.3)

| Adapter | Resolution | Mode | Pass 1 (Motion Flow) | Pass 4 (Warp / Frame) | Median Full Cycle (P99) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `RTX 3050 Ti Laptop` | `1920x1080` | `NVOFA` (`Quality`) | `0.665 ms` | `0.333 ms` | `1.465 ms` (`3.062 ms`) |
| `RTX 3050 Ti Laptop` | `1920x1080` | `HLSL` (`Quality`) | `3.125 ms` | `0.323 ms` | `3.845 ms` (`5.195 ms`) |
| `RTX 3050 Ti Laptop` | `1920x1080` | `HLSL` (`Balanced`) | `1.862 ms` | `0.398 ms` | `2.697 ms` (`3.906 ms`) |
| `RTX 3050 Ti Laptop` | `1920x1080` | `HLSL` (`Performance`) | `0.714 ms` | `0.153 ms` | `1.234 ms` (`2.009 ms`) |
| `RTX 3050 Ti Laptop` | `2400x1600` | `NVOFA` (`Quality`) | `0.784 ms` | `0.583 ms` | `2.537 ms` (`3.143 ms`) |
| `RTX 3050 Ti Laptop` | `2400x1600` | `HLSL` (`Balanced`) | `2.660 ms` | `0.586 ms` | `3.921 ms` (`4.997 ms`) |
| `RTX 3050 Ti Laptop` | `2400x1600` | `HLSL` (`Performance`) | `1.667 ms` | `0.321 ms` | `2.688 ms` (`3.387 ms`) |
| `Intel Iris Xe` | `1920x1080` | `HLSL` (`Balanced`) | `2.655 ms` | `0.737 ms` | `4.287 ms` (`4.460 ms`) |
| `Intel Iris Xe` | `1920x1080` | `HLSL` (`Performance`) | `1.306 ms` | `0.344 ms` | `2.445 ms` (`2.573 ms`) |
| `Intel Iris Xe` | `1280x720` | `HLSL` (`Performance`) | `0.651 ms` | `0.149 ms` | `1.156 ms` (`1.233 ms`) |

### Measured `1080p` / `900p` / `720p` (`60 -> 120 Hz`) Cycle Timings (`ofg-bench.exe`, AMD Radeon 780M, v0.2.3)

| Resolution | Preset | Pass 1 (Motion Flow) | Pass 4 (Warp / Frame) | Median Full Cycle (P99) |
| :--- | :--- | :--- | :--- | :--- |
| `1920x1080` | `HLSL` (`Quality`) | `3.336 ms` | `0.439 ms` | `4.727 ms` (`8.587 ms`) |
| `1920x1080` | `HLSL` (`Balanced`, `Auto`) | `2.084 ms` | `0.525 ms` | `3.587 ms` (`5.675 ms`) |
| `1920x1080` | `HLSL` (`Performance`) | `1.396 ms` | `0.413 ms` | `2.780 ms` (`3.343 ms`) |
| `1600x900` | `HLSL` (`Balanced`) | `1.838 ms` | `0.420 ms` | `2.957 ms` (`4.113 ms`) |
| `1280x720` | `HLSL` (`Performance`) | `0.912 ms` | `0.221 ms` | `1.596 ms` (`1.631 ms`) |

### Handheld Gaming PCs, AFMF Comparison & Laptops

See the [**Handheld Gaming PCs & Laptops Guide**](docs/HANDHELDS.md) for device coverage (**ASUS ROG Ally / Ally X / Xbox Ally**, **Lenovo Legion Go / Go S / Go 2**, **MSI Claw / Claw 8 AI+**, **Acer Nitro Blaze**, **Steam Deck**, **Ayaneo**, **GPD**, **OneXPlayer**, **Zotac Zone**) and power/latency notes:

- **Handheld Setup:** Run games in **Borderless Windowed** at `720p` or `900p` (or `1080p` with `Performance`) and cap at **`40 FPS`** (`3x` / `120 Hz`) or **`60 FPS`** (`2x` / `120 Hz`) with **VRR Reflex Ceiling (-3 Hz)** and **Allow Tearing**. Leave `--profile-gpu` off during gameplay on UMA APUs to avoid timestamp-readback stalls.
- **vs. AMD Fluid Motion Frames (AFMF 2 / 2.1):**
  - **Do not run AFMF and `open-framegen` together** (disable AFMF/HYPR-RX in Adrenalin for any game using `open-framegen`). Double interpolation compounds artifacts, causes erratic cadence when AFMF toggles off during fast camera sweeps, wastes shared UMA bandwidth, and stacks latency.
  - **AFMF 2 / 2.1** is usually the better fit on AMD RDNA2/RDNA3 Windows handhelds for standard `2x` play due to lower driver-level latency (with Anti-Lag) and lower TDP overhead.
  - **`open-framegen`** is useful for `3x`/`4x` or fractional refresh rates (`40 -> 120 Hz`, `60 -> 144 Hz`), windowed apps or emulators where AFMF does not engage, continuous interpolation without fast-pan drop-outs, tunable static-HUD masking, or non-AMD GPUs (Intel Core Ultra / MSI Claw, NVIDIA, macOS, Linux).
- **Laptops & Battery:** On battery-powered laptops and handhelds, continuous GPU compute and `120+ Hz` overlay presentation raise SoC power draw, shorten battery runtime, and share TDP and memory bandwidth with the game. Use `720p`/`900p` and **`Performance`** when unplugged.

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

- [**Handheld Gaming PCs & Laptops Guide**](docs/HANDHELDS.md): Supported handhelds, AMD Radeon 780M benchmarks, AFMF 2 comparison, and battery/TDP notes.
- [**Architecture & Pipeline Design**](docs/ARCHITECTURE.md): VRAM ring buffer, HLSL/NVOFA contracts, disocclusion, static-HUD masking, and continuous-phase pacer math.
- [**Community Profiles Guide**](profiles/README.md): JSON schema and Pull Request submission guide.
- [**Linux Architecture & Wayland Roadmap**](docs/LINUX_ROADMAP.md): Current Vulkan 1.2 + X11/XWayland implementation and planned pure-Wayland Portal/PipeWire/`wlr-layer-shell` path.
- [**Changelog**](CHANGELOG.md): Versioned release notes.
- [**Contributing**](CONTRIBUTING.md) & [**Security Policy**](SECURITY.md).

## Anti-Cheat Compatibility & Disclaimer

### Kernel Anti-Cheat & Competitive Multiplayer Games
Although `open-framegen` operates entirely out-of-process (`Windows.Graphics.Capture` / `IDXGIOutputDuplication`) without `OpenProcess`, memory modification, or DLL injection, **kernel-level anti-cheat drivers operate at the OS level and can still flag, block, or penalize unsigned topmost transparent overlays (`WS_EX_TOPMOST | WS_EX_TRANSPARENT`) and continuous screen capture**. Generated frames also add display latency and may violate competitive fair-play rules.

**By default, `open-framegen` refuses to attach to games detected as using kernel anti-cheat** (both manually and via **Auto-attach**). This includes known protected titles as well as games whose install folders or active session helpers indicate:
- **Riot Vanguard** (*Valorant*, *League of Legends*)
- **FACEIT Anti-Cheat / ESEA** (*Counter-Strike 2* third-party competitive clients)
- **RICOCHET** (*Call of Duty*)
- **EA Javelin** (*Apex Legends*, *Battlefield*, *EA Sports FC*)
- **BattlEye** (*Rainbow Six Siege*, *Escape from Tarkov*, *Destiny 2*)
- **Easy Anti-Cheat** (*Fortnite*, *Rust*)
- **Zakynthos** (*PUBG: Battlegrounds*)
- **nProtect GameGuard** / **Anti-Cheat Expert (ACE)** / **HoYoProtect** (*Genshin Impact*, *Honkai: Star Rail*, *Zenless Zone Zero*)

Using frame generation on protected multiplayer titles is not recommended. If you choose to override this block anyway, open **Settings...**, add the specific game executable to the **per-game kernel anti-cheat allowlist**, and acknowledge the risk warning (or pass `--allow-anticheat` on the CLI for a single run). Check each game's Terms of Service first.

### Disclaimer (Use at Your Own Risk)
`open-framegen` is provided **"as is"**, without warranty of any kind, express or implied, as set forth in the [MIT License](LICENSE). **You use this software solely at your own risk.** The authors, maintainers, and contributors assume no responsibility or liability for any hardware, GPU, display, driver, or system issues or damage, data loss, Terms of Service violations, or account restrictions, suspensions, or bans resulting from your use of `open-framegen`.

## License

Licensed under the [MIT License](LICENSE). Optional `NVOFA` interface headers in [`third_party/nvof/`](third_party/nvof/README.md) are MIT-licensed by NVIDIA Corporation; no proprietary NVIDIA binaries are redistributed.
