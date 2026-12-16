# Handheld Gaming PCs & Laptops

Notes on running `open-framegen` on Windows and Linux handhelds, how it compares to **AMD Fluid Motion Frames (AFMF 2 / 2.1)**, and battery, thermal, and memory-bandwidth tradeoffs on portable devices.

---

## 1. Supported Handheld Gaming PCs

All Windows handhelds and most x86 Linux handhelds use integrated UMA (Unified Memory Architecture) APUs where CPU cores and GPU compute units share system memory bandwidth and a tight `10W-30W` total package TDP. `open-framegen` automatically detects `UnifiedMemoryArchitecture` via Direct3D 11 and defaults **Auto** quality to **`Balanced`** at `<= 1080p` (`<= 2,073,600` pixels) and **`Performance`** above `1080p` (such as `1920x1200` or `2560x1600`).

| Device | SoC / GPU | Display | Recommended `open-framegen` Profile | Validation Status |
| :--- | :--- | :--- | :--- | :--- |
| **ASUS ROG Ally X / ROG Ally** | AMD Ryzen Z1 (`Radeon 740M`, 4 CU RDNA3) / Ryzen Z1 Extreme (`Radeon 780M`, RDNA3) | `1920x1080 @ 120 Hz` FreeSync | `720p`/`900p` + `Balanced` (`17W+`), or `Performance` (`13W-15W` / `1080p`; recommended on `Z1`), `--vrr-clamp --allow-tearing` | **Tested** on **AMD Ryzen Z1 Extreme / Radeon 780M** (Windows 11) |
| **ASUS ROG Xbox Ally / Xbox Ally X** | AMD Ryzen Z2 A (`RDNA 2`, Xbox Ally) / Ryzen AI Z2 Extreme (`RDNA 3.5`, Xbox Ally X) | `1920x1080 @ 120 Hz` FreeSync | Same as ROG Ally / Ally X (`40 -> 120 Hz` `3x` or `60 -> 120 Hz` `2x`; `Performance` recommended on `Z2 A`) | Untested (same RDNA2/3.5 HLSL path) |
| **Lenovo Legion Go / Go S / Go 2** | AMD Ryzen Z1 Extreme (`Radeon 780M`, Go) / Ryzen Z2 Go (`RDNA 2`, Go S) / Ryzen Z2 Extreme (`Radeon 890M`, Go 2) | `2560x1600 @ 144 Hz` (Go), `1920x1200 @ 120 Hz` (Go S), `1920x1200 @ 144 Hz` OLED VRR (Go 2) | Render at `800p`/`1080p` integer/RSR; native `1920x1200` and `2560x1600` trigger `Auto` -> `Performance` | Untested (Windows HLSL / SteamOS Vulkan path) |
| **MSI Claw (A1M / Claw 7 AI+ / Claw 8 AI+)** | Intel Core Ultra (Arc Graphics / Arc 140V Xe2) | `1920x1080` (A1M / 7 AI+) or `1920x1200` (8 AI+) `@ 120 Hz` VRR | `Auto` picks `Balanced` at `1080p` and `Performance` at `1200p` (manual `Balanced` optional on Lunar Lake); `Performance` recommended on `A1M` / battery, `--vrr-clamp --allow-tearing` | Untested (Intel lacks AFMF; uses HLSL compute) |
| **Acer Nitro Blaze 7 / 8** | AMD Ryzen 7 8840HS (Radeon 780M) | `1920x1080` (Blaze 7) or `2560x1600` (Blaze 8) `@ 144 Hz` FreeSync | `48 -> 144 Hz` (`3x`) or `72 -> 144 Hz` (`2x`), `Auto` -> `Balanced` (`<=1080p`) / `Performance` (`1600p`), `--vrr-clamp --allow-tearing` | Untested (same RDNA3 UMA HLSL path) |
| **Acer Nitro Blaze 11** | AMD Ryzen 7 8840HS (Radeon 780M) | `2560x1600 @ 120 Hz` | `40 -> 120 Hz` (`3x`) or `60 -> 120 Hz` (`2x`), `Auto` -> `Performance` (`1600p`), `--vrr-clamp --allow-tearing` | Untested (same RDNA3 UMA HLSL path) |
| **Valve Steam Deck (LCD / OLED)** | AMD Custom APU (Van Gogh RDNA2) | `1280x800 @ 60 Hz` (LCD) / `90 Hz` (OLED) | Windows: `40 -> 80 Hz` / `45 -> 90 Hz` (`2x`, `Balanced`/`Performance`); SteamOS/Gamescope bare-metal untested | Untested (see [Linux Roadmap](LINUX_ROADMAP.md) for SteamOS/XWayland status) |
| **Ayaneo (2S / Kun / Flip / 3), GPD (Win 4 / Win Mini / Win Max 2 / Win 5), OneXPlayer, Zotac Zone** | AMD Ryzen 7840U / 8840U (780M) / AI 9 HX 370 (890M) | `1080p` / `1200p` / `1600p` (`60-144 Hz`) | Cap at `40 FPS` (`3x` on `120 Hz`) or `48-60 FPS`, `Balanced` at `<=1080p`, `Performance` above `1080p` | Untested (same RDNA3/3.5 UMA HLSL path) |

---

## 2. AMD Ryzen Z1 Extreme / Radeon 780M Benchmarks

Tested on **AMD Ryzen Z1 Extreme / Radeon 780M** (`UMA`, `1920x1080 @ 120 Hz` FreeSync, Windows 11):

- **Correctness & Diagnostics (`open-framegen --check` & CTest):**
  - `CPU`, `Display` (`120.00 Hz`, `DWM=on`, `ALLOW_TEARING=yes`), `GPU` (`WGC=yes`, `HLSL`), and `Engine` all pass.
  - `test_flow_accuracy` (`mean_EPE=0.352 px`, `61.28 dB` Quality/Balanced, `53.42 dB` Performance), `test_hud_mask` (`99 dB`, `0` max error), `test_disocclusion` (`27.40 / 30.44 dB`), `test_scene_cut`, `test_nvof_backend`, `test_diagnostics_and_viewport` (live WGC `TestViewport`), and `OpenFrameGen --self-test-gui` all pass.

### Offline Pipeline Cycle Timings (`ofg-bench.exe`, `60 -> 120 Hz`, `Turbo` Power Plan)

| Resolution | Preset | Pass 1 (Flow) | Pass 3 (HUD) | Pass 4 (Warp) | Median Full Cycle (P99) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `1920x1080` | `Quality` | `3.336 ms` | `0.616 ms` | `0.439 ms` | `4.727 ms` (`8.587 ms`) |
| `1920x1080` | `Balanced` (`Auto`) | `2.084 ms` | `0.616 ms` | `0.525 ms` | `3.587 ms` (`5.675 ms`) |
| `1920x1080` | `Performance` | `1.396 ms` | `0.608 ms` | `0.413 ms` | `2.780 ms` (`3.343 ms`) |
| `1600x900` | `Balanced` | `1.838 ms` | `0.442 ms` | `0.420 ms` | `2.957 ms` (`4.113 ms`) |
| `1600x900` | `Performance` | `1.268 ms` | `0.431 ms` | `0.318 ms` | `2.325 ms` (`2.497 ms`) |
| `1280x720` | `Balanced` | `1.561 ms` | `0.287 ms` | `0.333 ms` | `2.361 ms` (`2.687 ms`) |
| `1280x720` | `Performance` | `0.912 ms` | `0.279 ms` | `0.221 ms` | `1.596 ms` (`1.631 ms`) |

Across Windows power plans at `1920x1080`:
- `Performance` plan: `Balanced` `3.906 ms` (`P99 5.678 ms`), `Performance` `2.998 ms` (`P99 3.706 ms`).
- `Silent` plan: `Balanced` `3.884 ms` (`P99 5.983 ms`), `Performance` `2.935 ms` (`P99 3.346 ms`).

### Live `1920x1080` Session Observations (`ofg-test-target`, `3.5s` WGC + `ALLOW_TEARING`, `117 Hz` VRR)

- **`Balanced` (`60 -> 117 Hz`):** `183` captured, `390` presented (`349` synthesized), `1` dropped, `present_dt p50/p95 = 9.45 / 15.91 ms`.
- **`Performance` (`60 -> 117 Hz`):** `179` captured, `385` presented (`343` synthesized), `1` dropped, `present_dt p50/p95 = 8.87 / 13.43 ms`.
- **Prefer `WGC` (`Auto` default) over `DXGI` Desktop Duplication for windowed/borderless games:** `Windows.Graphics.Capture` isolates the game window's actual `60 FPS` swapchain cadence (`~184` frames in `3.5 s`), whereas `IDXGIOutputDuplication` captures the entire desktop output and can pick up overlay composition ticks (`408` frames in `3.5 s` at `117 Hz`).
- **Avoid `--profile-gpu` during gameplay on UMA APUs:** Synchronous `ID3D11Query` timestamp readbacks stall the shared GPU/CPU pipeline; enabling `--profile-gpu` at `1080p` raised dropped frames from `1` to `13` (`p95 = 28.34 ms`). Keep it off outside diagnostics.

---

## 3. `open-framegen` vs. AMD Fluid Motion Frames (AFMF 2 / 2.1)

On AMD RDNA2/RDNA3 Windows handhelds (`ROG Ally`, `ROG Ally X`, `Legion Go`, `Ayaneo`, `GPD`), AMD Software: Adrenalin Edition provides driver-level **AFMF 2 / 2.1**.

### Never Run AFMF and `open-framegen` Together

**Do not enable AFMF and `open-framegen` on the same game at the same time.**
- **Compounded artifacts and erratic pacing:** When AFMF is active on a game, it injects driver-interpolated frames and drops out during fast camera pans, feeding uneven intervals (`T_in`) and pre-warped frames into `open-framegen`'s optical flow.
- **Stacked latency:** Game render latency + AFMF driver queue + `open-framegen` 1-frame holdback + overlay present produces sluggish input feel.
- **Shared memory bandwidth contention:** Both engines compete with the game for shared LPDDR5/LPDDR5X bandwidth and TDP headroom.
- **How to keep them separate:** Disable **AMD Fluid Motion Frames** (and **HYPR-RX** auto-enablement) in the Adrenalin per-game profile for any title running with `open-framegen`. If AFMF is enabled globally, add an Adrenalin profile for `OpenFrameGen.exe` / `open-framegen.exe` with AFMF turned off.

### Which Should You Use?

| Scenario | Better Option | Why |
| :--- | :--- | :--- |
| **Standard `2x` (`60 -> 120 Hz` or `45 -> 90 Hz`) in DX11/DX12/Vulkan/OpenGL games on AMD RDNA 3+ (fullscreen/borderless) or RDNA 2 (Exclusive Fullscreen only)** | **AFMF 2 / 2.1** | Built into the AMD driver, pairs directly with **AMD Anti-Lag** for lower latency, consumes less TDP/memory bandwidth on `15W-17W` battery profiles, and supports Exclusive Fullscreen (borderless fullscreen AFMF 2 requires RDNA 3+; RDNA 2 supports Exclusive Fullscreen only). |
| **`3x` / `4x` multipliers (`30 -> 90/120 Hz`, `40 -> 120 Hz`) or fractional external monitor rates (`60 -> 144 / 165 Hz`)** | **`open-framegen`** | AFMF is strictly `2x`. `open-framegen` supports arbitrary continuous-phase multipliers and `-3 Hz` VRR clamping. |
| **Windowed games, console emulators, 2D/DX9/GDI/software-rendered apps** | **`open-framegen`** | Driver-level AFMF often refuses to engage in windowed apps or legacy/software renderers; `WGC` captures any DWM window cleanly. |
| **Fast-camera panning without frame-gen drop-outs** | **`open-framegen`** | AFMF 2 disables generation during rapid camera sweeps (`120 -> 60 -> 120 FPS` judder). `open-framegen` interpolates continuously with tunable static-HUD masking and scene-cut passthrough. |
| **Non-AMD handhelds & laptops (Intel Core Ultra / MSI Claw, NVIDIA, Apple Silicon, Linux)** | **`open-framegen`** | AFMF does not exist on Intel, NVIDIA, macOS, or Linux. |
| **Strict process isolation / open-source auditability** | **`open-framegen`** | Zero swapchain hooking or driver injection; 100% open-source MIT compute shaders. |

---

## 4. Battery Life, Thermals & Laptops

- **Higher battery draw and heat:** Continuous GPU compute (`HLSL cs_5_0` / `Metal` / `Vulkan`), compositor capture, and `120+ Hz` overlay presentation keep the GPU/SoC active between rendered game frames, shortening unplugged runtime and increasing fan noise.
- **TDP and UMA bandwidth contention:** On `13W-17W` handheld battery profiles or thin-and-light laptops, `open-framegen` shares the power envelope and LPDDR5 memory bus with the game. If the game is already pegged at `99%` GPU utilization, adding external frame generation can drop the game's base framerate and hurt pacing.
- **Hybrid / Optimus laptops:** Set **GPU Adapter** (`--adapter`) to the high-performance GPU (`Auto` uses `DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE`). On tested Optimus hardware (**NVIDIA GeForce RTX 3050 Ti Laptop GPU** + **Intel Iris Xe Graphics**, Windows 11), `Auto` selects the discrete GPU (`NVOFA` `1.465 ms` at `1080p`, `2.537 ms` at `2400x1600`) and default `WGC` captures cleanly across the iGPU-driven display (`1280x720 -> 120 Hz` verified on both adapters). Splitting capture and compute across adapters adds copy overhead and wakes a dGPU that might otherwise power-gate on battery.
- **Recommended battery settings:**
  1. Lower in-game resolution to **`720p` or `900p`** (with FSR / RSR / XeSS) before enabling frame generation so total GPU load stays below `~75-80%`.
  2. Use **`Performance`** on battery (`1.60 ms` at `720p`, `2.33 ms` at `900p`, `2.94 ms` at `1080p` on Radeon 780M) and **`Balanced`** when plugged in.
  3. Cap base framerate cleanly (`40 FPS` -> `120 Hz` `3x`, or `30 FPS` -> `90 Hz` `3x`) and enable **VRR Reflex Ceiling (`-3 Hz`)** + **Allow Tearing**.
  4. When battery runtime on an AMD handheld matters more than `3x` pacing or HUD/windowed support, use driver-level **AFMF 2** (or in-game FSR/DLSS frame generation when available).
