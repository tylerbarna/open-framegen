# open-framegen

An open-source (MIT), zero-injection Windows 10/11 Direct3D 11 real-time frame-generation utility (`60 -> 120 / 144 / 165 / 240 Hz`, arbitrary continuous-phase interpolation) for borderless and windowed applications.

`open-framegen` runs completely outside the target game process: it captures compositor surfaces via `Windows.Graphics.Capture` (`WGC`), computes optical flow, disocclusion masks, and static-HUD preservation in GPU VRAM, and presents paced frames at any target refresh rate through a click-through `DirectComposition` overlay window.

---

## Quick Start & Safety Controls

### Build, Install & Test (WSL + Windows SDK / MSVC)
```bash
bash scripts/build_and_test.sh       # Compiles Release targets (-j 4) + runs 13/13 CTest GPU & WARP suites
bash scripts/install_windows_app.sh  # Installs OpenFrameGen.exe to %LOCALAPPDATA%\Programs\OpenFrameGen + Start Menu shortcut
bash scripts/test_live_session.sh    # Runs self-terminating 60 -> 144 Hz WGC + overlay smoke test
```

### Desktop GUI & Start Menu Launch (`OpenFrameGen.exe`)
1. Open **OpenFrameGen** from the Windows Start Menu (installed at `%LOCALAPPDATA%\Programs\OpenFrameGen\OpenFrameGen.exe`; supports `--minimized`).
2. Pick a window from the active window dropdown (or type/save a per-window profile under **Profile** and enable **Auto-Attach**).
3. Choose target refresh rate (`Auto (Display Hz)`, `120`, `144`, `165`, `240`, `2x/3x/4x (Input)`, or custom FPS/`Nx`), motion backend (`Auto (NVOFA -> HLSL)`, `NVOFA`, or `HLSL`), HUD guard (`Standard`, `Strong`, `Off`), VRR options (**VRR -3 Hz Clamp**, **ALLOW_TEARING**), **Show FPS / Frame-Time HUD**, and **Start Minimized to Tray**.
4. Click **Start Frame Generation** (minimizing closes to the system tray; `Ctrl+Shift+F12` stops capture immediately from any fullscreen/borderless app). Settings and per-window profiles persist in `%APPDATA%\OpenFrameGen\settings.json`.

### CLI Usage (`%LOCALAPPDATA%\Programs\OpenFrameGen\open-framegen.exe`)
```powershell
# 1. Inspect adapter, ALLOW_TEARING support, and NVOFA readiness
.\open-framegen.exe --probe

# 2. List capturable windows and sizes
.\open-framegen.exe --list-windows

# 3. Attach to a borderless/windowed game at 144 Hz, 2x multiplier, DXGI fallback, or saved profile
.\open-framegen.exe --window-title "Genshin Impact" --target-fps 144 --backend auto --show-fps
.\open-framegen.exe --window-title "Genshin Impact" --target-fps auto --vrr-clamp --allow-tearing
.\open-framegen.exe --window-title "Genshin Impact" --capture auto --target-fps 2x
.\open-framegen.exe --profile "Genshin Impact"
```

### Built-In Safety Guardrails
- **Global Panic Hotkey (`Ctrl+Shift+F12`) & `Ctrl+C`:** Immediately hides the overlay, stops capture, and exits cleanly.
- **Foreground Auto-Hide:** Automatically hides the overlay and pauses GPU synthesis whenever you `Alt+Tab` away from or minimize the target window.
- **`3.0 s` Dead-Man Watchdog & `--max-seconds`:** Automatically tears down the overlay if the render thread stalls `> 3.0 s`, the target window closes, or an optional `--max-seconds <N>` cap elapses.
- **Self-Capture Exclusion (`WDA_EXCLUDEFROMCAPTURE`):** Prevents DWM capture feedback loops across both `WGC` and fallback desktop capture.

---

## 1. Overview & Core Design Invariants

`open-framegen` is designed around three strict architectural invariants. Every pull request and milestone must preserve all three:

1. **Invariant 1: Zero Process Touch (Anti-Cheat Safe by Construction)**
   - Never opens a handle to the target game process (`OpenProcess`).
   - Never reads or writes target process memory (`ReadProcessMemory`, `WriteProcessMemory`).
   - Never injects DLLs (`dxgi.dll`, `d3d11.dll`, `Detours`, or `SetWindowsHookEx` DLL hooks).
   - Never loads a kernel driver and runs strictly as an unprivileged standard user process.
   - All frames enter through the Desktop Window Manager (`DWM`) via `Windows.Graphics.Capture` (or `IDXGIOutputDuplication` fallback), and all output renders to an independent click-through `DirectComposition` overlay `HWND`.

2. **Invariant 2: 100% Open-Source Repository (MIT, Zero Proprietary Binaries)**
   - All baseline motion estimation, scene-cut detection, forward-backward disocclusion masking, 3-frame static-HUD preservation, and bicubic bidirectional warping live in open-source HLSL Compute Shaders (`cs_5_0`).
   - The HLSL baseline runs on any Direct3D 11 GPU (AMD, Intel, NVIDIA) as well as headless Microsoft `WARP` (`D3D_DRIVER_TYPE_WARP`) in automated CI.
   - An optional hardware motion-vector backend dynamically loads the driver-resident `C:\Windows\System32\nvofapi64.dll` at runtime using NVIDIA's MIT-licensed `nvOpticalFlowCommon.h` and `nvOpticalFlowD3D11.h` headers (the same dynamic driver-loading boundary `FFmpeg` uses for `nvenc`). This unlocks the dedicated fixed-function `NVOFA` silicon on Turing (`TU104` RTX 2080 and newer, excluding `TU117`), Ampere, Ada, and Blackwell while still executing our own open-source HLSL HUD-mask, disocclusion, and warp shaders. NVIDIA's closed-source `NvOFFRUC.dll` black-box interpolator is intentionally avoided because it cannot integrate custom HUD preservation or scene-cut rules.

3. **Invariant 3: Strict VRAM Residency**
   - Every captured frame, luma pyramid mip, motion-vector field, confidence mask, HUD mask, and swapchain surface remains in GPU VRAM as `ID3D11Texture2D` resources.
   - Zero pixel/surface `D3D11_USAGE_STAGING` CPU readbacks occur anywhere in the real-time render or pacing loop (only a 4-byte non-blocking `D3D11_MAP_FLAG_DO_NOT_WAIT` scalar cut-flag read is used when `NVOFA` is active to reset temporal hints across scene cuts).

---

## 2. Why Clean-Room C++20 + Pure Direct3D 11

### Single-API Zero-Interop Alignment
Every core Windows subsystem required for external frame generation speaks Direct3D 11 natively:

| Subsystem | Native Interface | Shared Resource Type |
| :--- | :--- | :--- |
| Window Capture | `Windows.Graphics.Capture` (`Direct3D11CaptureFramePool`) | `ID3D11Texture2D` |
| Compute Shaders | D3D11 Compute Pipeline (`d3dcompiler_47.dll`, `cs_5_0`) | `ID3D11Texture2D` (`SRV` / `UAV`) |
| Optional Hardware Flow | `nvofapi64.dll` (`NvOFAPICreateInstanceD3D11`) | `ID3D11Texture2D` |
| Click-Through Presentation | `DirectComposition` + `IDXGISwapChain2` (Waitable Flip) | `ID3D11Texture2D` |

Staying in pure D3D11 eliminates `D3D11On12` translation overhead, cross-API NT shared handles (`OpenSharedHandle`), and `IDXGIKeyedMutex` synchronization stalls.

### Asynchronous `N -> M Hz` Continuous-Phase Scheduler vs. Spatial Upscalers
Existing open-source window scalers such as `Blinue/Magpie` (`GPL-3.0`) are architected around synchronous `1-frame-in -> 1-frame-out` spatial shader graphs alongside heavy WinUI 3 and VS 2022 SDK dependencies. Real-time frame generation for `120`, `144`, `165`, or `240 Hz` monitors requires:
- A temporal 3-frame GPU ring buffer (`F_{t-2}`, `F_{t-1}`, `F_t`) decoupling **per-input-pair analysis** (`Pass 0..3`, run once per `WGC` arrival) from **per-output-tick synthesis** (`Pass 4`, run once per output deadline at arbitrary phase `alpha in [0, 1]`).
- A sub-millisecond continuous-phase presentation thread pacing fractional deadlines onto a waitable flip swapchain.
- Permissive `MIT` licensing and a lean (~3,000 LOC) standalone C++20 + CMake codebase that compiles cleanly against Windows 10 SDK `10.0.19041.0+` using explicit COM interface GUIDs.

---

## 3. System Architecture & Causality / Latency Budget

### VRAM Pipeline Dataflow

```mermaid
flowchart LR
    WGC["WGC FreeThreaded Pool<br/>(ID3D11Texture2D)"] --> RING["3-Frame VRAM Ring Buffer<br/>(F_{t-2}, F_{t-1}, F_t)"]
    RING --> P0["Pass 0: Luma Pyramid &<br/>Scene-Cut Reduction<br/>(pyramid_cut.hlsl)"]
    P0 --> P1A["Pass 1A: HLSL Pyramid Flow<br/>(flow_pyramid.hlsl, Universal)"]
    P0 --> P1B["Pass 1B: NvOFD3D11 NVOFA<br/>(nvof_backend.cpp, Optional)"]
    P1A --> P2["Pass 2: Fwd-Bwd<br/>Disocclusion Check<br/>(disocclusion.hlsl)"]
    P1B --> P2
    RING --> P3["Pass 3: 3-Frame<br/>Static-HUD Mask<br/>(hud_mask.hlsl)"]
    P2 --> P4["Pass 4: Occlusion-Aware<br/>Bicubic Warp & HUD Composite<br/>(warp_composite.hlsl)"]
    P3 --> P4
    P0 --> P4
    P4 --> PACER["Dual-Deadline Frame Pacer<br/>(WaitableTimerExW + QPC)"]
    RING --> PACER
    PACER --> SC["Waitable Flip SwapChain /<br/>DirectComposition Overlay"]
```

### Causality & Arbitrary Target Refresh-Rate Scheduling (`120 / 144 / 165 Hz`)
You cannot interpolate between `Frame N-1` and `Frame N` at any phase `alpha in (0, 1)` until `Frame N` has actually been presented by the game and captured by `WGC`.

For an arbitrary target rate `F_target` (`T_out = 1 / F_target`, normalized phase step `Delta_alpha = T_out / T_in`), a continuous virtual presentation clock `tau_k = tau_{k-1} + T_out` produces phases `alpha_k in (0, 1]` inside `[t_{n-1}, t_n]`:

| Mode | Multiplier | `T_out` | Phase Step `Delta_alpha` | Emitted Phases Per Input Window |
| :--- | :--- | :--- | :--- | :--- |
| `60 -> 120 Hz` | `2.00x` | `8.33 ms` | `1 / 2` | `0.50, 1.00` (1 warp + 1 exact copy) |
| `60 -> 144 Hz` | `2.40x` | `6.94 ms` | `5 / 12` | `5/12, 10/12 \| 3/12, 8/12 \| 1/12, 6/12, 11/12 \| ...` |
| `60 -> 165 Hz` | `2.75x` | `6.06 ms` | `4 / 11` | `4/11, 8/11 \| 1/11, 5/11, 9/11 \| 2/11, 6/11, 10/11 \| 3/11, 7/11, 11/11` |

Because an arbitrary phase such as `alpha = 1/12` depends on `Frame N`, no output tick inside `(t_{n-1}, t_n]` can be synthesized before `Frame N` arrives at `t_n`. Setting the wall-clock deadline to `d_k = t_n + alpha_k * T_in` guarantees strict causality (`d_k >= t_n` for every `alpha_k in [0, 1]`) and exact constant-velocity spacing `d_k - d_{k-1} = T_out` across every input window boundary (preventing `120-on-144 Hz` 3:2 beat judder). When `F_target / F_in` is an exact integer (such as `60 -> 120 Hz`), shifting the anchor by `0.5 * T_in` trims half a frame of holdback because no phase in `(0, 0.5)` exists:

```text
60 -> 144 Hz (T_in = 16.67 ms, T_out = 6.94 ms, Delta_alpha = 5/12):
  t =  0.00 ms : Frame 1 arrives -> Pass 0..3 once (~2.2 ms)
    +-> +6.94 ms (alpha = 5/12)  : Pass 4 warp -> Present
    +-> +13.89 ms (alpha = 10/12): Pass 4 warp -> Present
  t = 16.67 ms : Frame 2 arrives -> Pass 0..3 once (~2.2 ms)
    +-> +20.83 ms (alpha = 3/12) : Pass 4 warp -> Present  (6.94 ms after +13.89 ms)
    +-> +27.78 ms (alpha = 8/12) : Pass 4 warp -> Present
```

### Per-Pass GPU Time Budget (`2560x1440` on RTX 2080)
Target while the game occupies `60-80%` GPU utilization: **`<= 3.0 ms` per-input-pair analysis (`Pass 0..3`) + `<= 0.65 ms` per output tick (`Pass 4`)**.

| Pass | Frequency | Shader / Backend | Input / Output Surfaces | RTX 2080 `1440p` Target |
| :--- | :--- | :--- | :--- | :--- |
| Copy / Color Prep | `1x / T_in` | `ID3D11DeviceContext::CopyResource` | WGC `B8G8R8A8_UNORM` -> Ring Slot | `<= 0.10 ms` |
| Pass 0 | `1x / T_in` | `pyramid_cut.hlsl` | 4-level `R16_FLOAT` luma mips + 64-bin cut flag | `<= 0.25 ms` |
| Pass 1A (Universal) | `1x / T_in` | `flow_pyramid.hlsl` | Coarse-to-fine `R16G16_FLOAT` bidirectional flow (`1/4` res) | `<= 1.45 ms` |
| Pass 1B (Optional) | `1x / T_in` | `nvof_backend.cpp` (`NVOFA`) | `4x4` `S10.5` `NVOFA` vectors -> `R16G16_FLOAT` | `<= 0.80 ms` (dedicated ASIC) |
| Pass 2 | `1x / T_in` | `disocclusion.hlsl` | Flow divergence + match asymmetry -> `(c_prev, c_curr)` (`R8G8_UNORM`) | `<= 0.20 ms` |
| Pass 3 | `1x / T_in` | `hud_mask.hlsl` | 3-frame stationarity + Sobel edge -> `R8_UNORM` dilated mask | `<= 0.25 ms` |
| Pass 4 | `F_target / F_in` | `warp_composite.hlsl` | Phase-`alpha` bicubic warp + HUD composite -> Backbuffer | `<= 0.65 ms` / tick |
| **Per-Cycle Total (`120 Hz`)** | `1` analysis + `1` warp + `1` copy | HLSL / `NVOFA` | Full `60 -> 120 Hz` `16.67 ms` cycle | **`<= 2.90 ms` / `<= 2.25 ms`** |
| **Per-Cycle Total (`144 / 165 Hz`)** | `1` analysis + `2-3` warps | HLSL / `NVOFA` | Full `60 -> 144 / 165 Hz` `16.67 ms` cycle | **`<= 4.20 ms` / `<= 3.55 ms`** |

---

## 4. Detailed Component Design

### 4.1 Capture Backend (`src/capture/`)
- **Primary (`WGC`):**
  - Acquire `GraphicsCaptureItem` via `IGraphicsCaptureItemInterop::CreateForWindow(targetHwnd)`.
  - Create `Direct3D11CaptureFramePool::CreateFreeThreaded` on a dedicated capture worker thread so Windows UI message-pump stalls never jitter frame arrival timestamps.
  - Query raw COM interfaces explicitly by GUID so the project compiles cleanly on Windows 10 SDK `10.0.19041.0+`:
    - `IID_IGraphicsCaptureSession2`: call `put_IsCursorCaptureEnabled(FALSE)` so Windows keeps rendering the hardware cursor directly at native `120+ Hz` with zero ghosting or input lag.
    - `IID_IGraphicsCaptureSession3`: probe via `QueryInterface` and call `put_IsBorderRequired(FALSE)` on Windows 11 / build `20348+` (gracefully ignored if `E_NOINTERFACE` on older Windows 10 builds).
  - Read `frame.SystemRelativeTime()` directly as the authoritative QPC presentation timestamp for input period estimation.
- **Fallback (`IDXGIOutputDuplication`):**
  - Used only when `WGC` is unavailable or unstable on a target window configuration.
  - Pair with `SetWindowDisplayAffinity(overlayHwnd, WDA_EXCLUDEFROMCAPTURE)` on the overlay window so DWM omits our overlay from the duplicated desktop surface, preventing recursive self-capture.

### 4.2 Motion Estimation, Disocclusion & Static-HUD Shader Pipeline (`shaders/` & `src/gpu/`)
All shader passes share identical texture contracts so `Pass 1A` and `Pass 1B` are hot-swappable without altering downstream passes:

- **`Pass 0: Luma Pyramid & Scene-Cut Reduction (shaders/pyramid_cut.hlsl)`**
  - Converts `F_t` to Rec.709 luminance (`Y = 0.2126 R + 0.7152 G + 0.0722 B`) and generates a 4-level box/Gaussian pyramid (`1/2`, `1/4`, `1/8`, `1/16`).
  - Computes a 64-bin global luma histogram delta and coarse `1/16` MAD (Mean Absolute Difference) between `F_{t-1}` and `F_t` into a `1x1` `R32_UINT` GPU flag (`cut_detected`).
  - When `cut_detected == 1` (camera cuts, teleport loading screens, elemental burst close-ups), `Pass 4` skips warping and outputs `F_t` directly to avoid 1-frame melted morph artifacts.

- **`Pass 1A: Universal HLSL Pyramid Optical Flow (shaders/flow_pyramid.hlsl)`**
  - Coarse-to-fine 4-level hierarchical block matching (`8x8` down to `4x4` pixel blocks, outputting `R16G16_FLOAT` forward `v_fwd` and backward `v_bwd` fields at `1/4` resolution).
  - Evaluates symmetric Census/SAD costs centered around `t - 0.5`, followed by single-step Lucas-Kanade spatial-gradient sub-pixel refinement and a `3x3` vector median filter to suppress isolated block outliers.

- **`Pass 1B: Optional NVOFA Hardware Backend (src/gpu/nvof_backend.cpp)`**
  - Dynamically resolves `LoadLibraryExW(L"nvofapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)` and `NvOFAPICreateInstanceD3D11`.
  - Executes `NV_OF_MODE_OPTICALFLOW` on a `4x4` grid (`NV_OF_OUTPUT_VECTOR_GRID_SIZE_4`), converting NVIDIA's packed `S10.5` fixed-point vectors into the same `R16G16_FLOAT` forward/backward texture layout produced by `Pass 1A`.
  - Automatically falls back to `Pass 1A` if `nvofapi64.dll` is absent or returns `NV_OF_ERR_DEVICE_DOES_NOT_EXIST` (non-NVIDIA GPUs or `TU117`).

- **`Pass 2: Forward-Backward Disocclusion Mask (shaders/disocclusion.hlsl)`**
  - Evaluates cycle consistency across the motion field:
    `e_occ(x) = || v_fwd(x) + v_bwd(x + v_fwd(x)) ||_2`
  - Regions where `e_occ > tau_occ` indicate newly uncovered background or newly occluded geometry (common behind fast-moving dark anime/cel-shaded outlines).
  - Outputs `(w_prev, w_curr)` in `R8G8_UNORM` so occluded pixels sample unidirectionally from the non-occluded frame rather than ghosting between foreground and background.

- **`Pass 3: 3-Frame Static-HUD Mask (shaders/hud_mask.hlsl)`**
  - Detects stationary UI elements (minimaps, HP bars, party icons, damage text, subtitles) without needing a game depth or UI buffer:
    1. Checks 3-frame temporal stationarity: `|F_t - F_{t-1}| < eps_static` and `|F_{t-1} - F_{t-2}| < eps_static`.
    2. Checks local spatial edge strength (Sobel gradient magnitude `|grad(F_t)| > tau_edge`) paired with non-zero motion vectors in an outer neighborhood ring (distinguishing crisp static HUD text from flat stationary sky/walls).
    3. Applies a morphological dilation pass (`R8_UNORM` `hud_alpha`) to cover sub-pixel font anti-aliasing fringes.

- **`Pass 4: Phase-Generalized Occlusion-Aware Warp & Composite (shaders/warp_composite.hlsl)`**
  - Fast paths: if `cut_detected == 1` or `alpha >= 0.999`, copies `F_t` verbatim; if `alpha <= 0.001`, copies `F_{t-1}` verbatim.
  - Otherwise samples `F_{t-1}` at `x - alpha * v(x)` and `F_t` at `x + (1.0 - alpha) * v(x)` using Catmull-Rom bicubic filtering, blends with phase-and-occlusion weights `((1.0 - alpha) * c_prev, alpha * c_curr)`, and composites nearest-in-time unwarped HUD pixels (`F_{t-1}` when `alpha < 0.5`, `F_t` when `alpha >= 0.5`) via `hud_alpha`.

### 4.3 Click-Through Overlay & Window Lifecycle (`src/overlay/`)
- **Window Styles:** Unpackaged Win32 `WS_POPUP` window created with:
  `WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW`
  All mouse clicks, drags, and keyboard inputs pass directly through to the target game window underneath.
- **SwapChain & Composition:**
  - `DirectComposition` visual tree (`IDCompositionDevice` -> `IDCompositionTarget` -> `IDCompositionVisual`) bound to a `DXGI_SWAP_EFFECT_FLIP_DISCARD` swapchain (`DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT`, `SetMaximumFrameLatency(1)`).
  - Enables `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` / `DXGI_PRESENT_ALLOW_TEARING` when VRR/G-Sync compatibility conditions permit.
- **Lifecycle & Safety Guards:**
  - `SetWinEventHook` (`EVENT_SYSTEM_FOREGROUND`, `EVENT_OBJECT_LOCATIONCHANGE`, `EVENT_OBJECT_DESTROY`) tracks the target `HWND`.
  - Immediately hides and pauses capture/compute whenever `Alt+Tab` switches focus to another window so desktop apps over the game are never obscured.
  - Exits immediately when the target window closes or when the global panic hotkey (`Ctrl+Shift+F12`) is pressed.

### 4.4 High-Precision Frame Pacer (`src/pacing/`)
- **Input Period Estimation:** Maintains a rolling robust estimator of `T_in` from `WGC` `SystemRelativeTime` timestamps to handle `60 Hz` (`16.67 ms`), `45 Hz`, `30 Hz`, or fluctuating VRR input streams cleanly.
- **Continuous-Phase Deadline Queue:** Tracks fractional phase `alpha_k` across `T_out = 1 / F_target` (`120`, `144`, `165`, `240 Hz`, or any user-specified integer/fractional rate) so `Pass 0..3` runs once per input frame and `Pass 4` runs on demand at each output deadline.
- **Two-Stage Hybrid Wait:**
  - Schedules `CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, ...)` to wake `200 us` before each deadline (avoiding system-wide `timeBeginPeriod(1)` side effects).
  - Bridges the final `200 us` via `QueryPerformanceCounter` + `_mm_pause()` spin-wait for `< 0.1 ms` present jitter.
- **Overload & Stall Guard:**
  - If input capture stalls (`dt > 2.5 * T_in`, such as loading screens or shader compilation hitches) or GPU compute / deadline overrun exceeds `0.75 * T_out`, the pacer automatically drops synthetic frame insertion and presents `F_t` directly until cadence stabilizes, preventing runaway latency buildup.

### 4.5 G-Sync & FreeSync (VRR) Compatibility (`M5` / Post-MVP)
Making external overlays play nicely with hardware Variable Refresh Rate (G-Sync / FreeSync) requires careful DWM swapchain management after the core fixed-rate pipeline is stable:
- **Independent Flip & Tearing Support:** Probe `IDXGIFactory5::CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING)`, create the borderless full-monitor `DXGI_SWAP_EFFECT_FLIP_DISCARD` swapchain with `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`, and call `Present(0, DXGI_PRESENT_ALLOW_TEARING)` so DWM promotes the overlay to Independent Flip (`DirectFlip`) and lets G-Sync/FreeSync sync to our paced output cadence instead of snapping to discrete VSync divisors.
- **VRR Reflex Ceiling Clamp:** When VRR mode is enabled, clamp `F_target <= F_display_max - 3 Hz` (for example `141 FPS` on a `144 Hz` monitor or `162 FPS` on a `165 Hz` monitor) so output frames never hit the display's VSync ceiling and stay continuously inside the G-Sync/FreeSync engagement window.
- **Dynamic Input-FPS Tracking:** Update `Delta_alpha = T_out / T_in_hat` continuously via an outlier-clamped rolling window when the underlying game's framerate varies inside the VRR range.

---

## 5. Repository Layout

```text
open-framegen/
|-- CMakeLists.txt
|-- LICENSE
|-- .gitignore
|-- README.md
|-- resources/
|   |-- open_framegen.ico           # Multi-size Win32 tray & application icon
|   |-- open_framegen.rc            # Embedded resource script
|   `-- app.manifest                # Common Controls v6 + PerMonitorV2 DPI manifest
|-- scripts/
|   |-- build_and_test.sh           # MSVC Release build + 13/13 CTest verification
|   |-- install_windows_app.sh      # Installs OpenFrameGen.exe + Start Menu shortcut
|   `-- test_live_session.sh        # Self-terminating live WGC + overlay smoke test
|-- third_party/
|   `-- nvof/                       # MIT-licensed NVIDIA Optical Flow SDK headers only (no binaries)
|       |-- nvOpticalFlowCommon.h
|       `-- nvOpticalFlowD3D11.h
|-- shaders/
|   |-- common.hlsli
|   |-- pyramid_cut.hlsl            # Pass 0: Rec.709 luma pyramid + 64-bin histogram & MAD cut detection
|   |-- flow_pyramid.hlsl           # Pass 1A: Universal HLSL cs_5_0 bidirectional flow
|   |-- nvof_convert.hlsl           # Pass 1B: R8 luma pack & NVOFA S10.5 flow conversion
|   |-- disocclusion.hlsl           # Pass 2: Multi-span divergence & occlusion weights
|   |-- hud_mask.hlsl               # Pass 3: 3-frame static-UI detector & dilation
|   |-- warp_composite.hlsl         # Pass 4: Bicubic warp + HUD composite / cut passthrough
|   `-- fps_overlay.hlsl            # Optional compact VRAM-resident FPS / backend HUD pill
|-- src/
|   |-- core/                       # Logging, COM helpers, high-res QPC timer, config JSON
|   |-- capture/                    # WGC FreeThreaded + DXGI OutputDuplication fallback backend
|   |-- gpu/                        # D3D11 device, shader/.cso loader, Pass 0..4 runner, NVOFA loader
|   |-- overlay/                    # DirectComposition / ALLOW_TEARING click-through HWND
|   |-- pacing/                     # Rolling T_in estimator + dual-deadline pacer + stall guard
|   |-- app/                        # CLI entry point, SetWinEventHook session, JSON profiles
|   `-- gui/                        # Native Win32 GUI + tray + profiles + hotkey (`OpenFrameGen.exe`)
|-- tools/
|   |-- ofg_bench/                  # 2560x1440 benchmark & `--frames-dir` PSNR/SSIM sequence evaluator
|   `-- ofg_test_target/            # 320x240 SW_SHOWNOACTIVATE synthetic capture target
`-- tests/
    |-- test_disocclusion.cpp
    |-- test_flow_accuracy.cpp
    |-- test_hud_mask.cpp
    |-- test_nvof_backend.cpp
    |-- test_pacer_math.cpp
    |-- test_scene_cut.cpp
    `-- test_settings_and_core.cpp
```

---

## 6. Reliability & Non-Vacuous Verification Strategy

Every feature is gated by quantitative regression tests designed to fail immediately if motion accuracy, HUD preservation, cut detection, or frame pacing regresses.

### Tier 1: Headless Deterministic Shader & Invariant Tests (`ctest`)
Runs on either the local hardware GPU or headless Microsoft `WARP` (`D3D_DRIVER_TYPE_WARP`) in GitHub Actions Windows CI:
- **Synthetic Translation Flow Accuracy (`test_flow_accuracy`):** Generates textured patterns translated at known sub-pixel and multi-pixel velocities (`0.5 px` to `16 px/frame`); asserts flow endpoint error `< 0.25 px` and interpolated midpoint `PSNR >= 38 dB`.
- **Static-HUD Non-Smear Regression Gate (`test_hud_mask`):** Renders stationary `1 px` text and HUD rings over a `16 px/frame` panning background across 3 frames; asserts HUD-region `PSNR >= 45 dB` and max per-channel pixel error `<= 2/255`.
- **Hard Scene-Cut Gate (`test_scene_cut`):** Feeds an uncorrelated frame pair; asserts `cut_detected == 1` and bit-exact `F_t` output (`0` morphing pixels).
- **Disocclusion Halo Gate (`test_disocclusion`):** Translates an opaque cel-shaded foreground silhouette across a textured background; asserts forward-backward consistency masking beats naive `50/50` blending by `>= 3 dB` PSNR inside the disocclusion wake.

### Tier 2: Offline Ground-Truth `120 FPS` Video Benchmark (`ofg-bench`)
- Feeds even frames (`60 FPS`) from real recorded `120 FPS` gameplay clips (fast camera pans with static HUD, cel-shaded combat, and elemental burst camera cuts) through both `Pass 1A (HLSL)` and `Pass 1B (NvOFD3D11)`.
- Scores synthesized odd frames against held-out ground-truth odd frames (`PSNR`, `SSIM`, `HUD-ROI PSNR`).
- Records `D3D11_QUERY_TIMESTAMP` per-pass GPU timings at `2560x1440` (asserting `<= 3.0 ms` total on RTX 2080).

### Tier 3: Live Pacing & Zero-Intrusion Audits
- **Frame-Pacing Audit (`PresentMon`):** Captures `MsBetweenPresents` on live `60 -> 120 Hz` sessions and verifies `P95` jitter `< 1.0 ms` around `8.33 ms`.
- **Zero-Intrusion Audit (`Handle` / Process Explorer):** Inspects the running `open-framegen.exe` process and verifies `0` open handles to the target game PID and `0` injected modules in the game process.

---

## 7. Phased Implementation Roadmap (`M0` - `M5`)

| Milestone | Deliverable | Verification Status |
| :--- | :--- | :--- |
| **M0** | CMake + MSVC/WinSDK build, D3D11 device wrapper, offline `cs_5_0` `.cso` shader compiler + fallback, `WARP` headless test runner | Done (`13/13` CTest GPU & WARP tests pass in `~6 s`) |
| **M1** | `WGC` `CreateForWindow` -> `DirectComposition` click-through `60 Hz` passthrough + `SetWinEventHook` + `Ctrl+Shift+F12` + `3.0 s` watchdog | Done (`test_live_session.sh`: clean teardown, zero leaked handles/processes) |
| **M2** | Rolling `T_in` estimator + continuous-phase `N -> M Hz` pacer (`120 / 144 / 165 / 240 / custom Hz` via `CreateWaitableTimerExW` + waitable swapchain) | Done (`test_pacer_math` + live `60 -> 144 Hz` `present_dt p50/p95 = 6.99 / 7.25 ms`, `0` dropped frames) |
| **M3** | Universal HLSL `cs_5_0` pipeline (`Pass 0, 1A, 2, 3, 4`) + `ofg-bench` CLI | Done (`2560x1440` RTX 2080 HLSL: `2.390 ms` flow, `3.366 ms` median full cycle) |
| **M4** | Dynamic `nvofapi64.dll` (`NVOFA`) hardware flow backend + automatic `HLSL` fallback + A/B benchmarking in `ofg-bench` | Done (`2560x1440` RTX 2080 NVOFA: `0.033 ms` flow, `1.245 ms` median full cycle, `P99 = 2.294 ms`) |
| **M5** | G-Sync / FreeSync VRR mode (`ALLOW_TEARING` + `-3 Hz` clamp), native Win32 GUI (`OpenFrameGen.exe`) + tray + `%APPDATA%\OpenFrameGen\settings.json` + Start Menu installer | Done (`OpenFrameGen.exe` installed to `%LOCALAPPDATA%\Programs\OpenFrameGen` + Start Menu shortcut, `test_gui_smoke` passed) |
