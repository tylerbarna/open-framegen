# Architecture & Technical Design

Internal pipeline, frame pacing math, and design constraints for `open-framegen`.

---

## 1. Core Design Invariants

Design constraints:

1. **Zero Process Touch (Out-of-Process Capture & Overlay):**
   - Never opens a handle to the target game process (`OpenProcess`), reads/writes target memory, injects DLLs (`dxgi.dll`, `d3d11.dll`, `Detours`, `SetWindowsHookEx`), or loads kernel drivers.
   - Runs strictly as an unprivileged standard user process.
   - Captures frames externally through Windows Desktop Window Manager (`WGC` or `IDXGIOutputDuplication`) and presents to an independent click-through overlay `HWND`.

2. **100% Open-Source Repository (MIT, Zero Proprietary Binaries):**
   - All baseline motion estimation, scene-cut detection, forward-backward disocclusion masking, 3-frame static-HUD preservation, and warping live in open-source HLSL Compute Shaders (`cs_5_0`).
   - Runs on any Direct3D 11 GPU (AMD Radeon/APU, Intel Arc/Iris/UHD, NVIDIA) as well as Microsoft `WARP` (`D3D_DRIVER_TYPE_WARP`).
   - Optional NVIDIA hardware acceleration dynamically loads driver-resident `C:\Windows\System32\nvofapi64.dll` via `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` using NVIDIA's MIT-licensed headers (`third_party/nvof/`).

3. **Strict VRAM Residency:**
   - Captured frames, luma pyramids, motion vectors, occlusion confidence masks, HUD masks, and swapchain backbuffers remain in GPU VRAM as `ID3D11Texture2D` resources.
   - Zero full-frame `D3D11_USAGE_STAGING` CPU readbacks occur during real-time playback (only a non-blocking `D3D11_MAP_FLAG_DO_NOT_WAIT` 4-byte scalar cut-flag read is used when `NVOFA` is active to reset temporal hints across scene cuts).

---

## 2. Pure Direct3D 11 Pipeline

Every required Windows subsystem operates natively on `ID3D11Texture2D`:

| Subsystem | Native Interface | Shared Resource |
| :--- | :--- | :--- |
| **Window Capture** | `Windows.Graphics.Capture` (`Direct3D11CaptureFramePool`) | `ID3D11Texture2D` |
| **Fallback Capture** | `IDXGIOutputDuplication` (`CreateSharedHandle` / `OpenSharedResource1` for cross-adapter laptops) | `ID3D11Texture2D` |
| **Compute Shaders** | D3D11 Compute (`cs_5_0`, offline `.cso` + `d3dcompiler_47.dll` fallback) | `ID3D11Texture2D` (`SRV` / `UAV`) |
| **Optional Hardware Flow** | `nvofapi64.dll` (`NvOFAPICreateInstanceD3D11`) | `ID3D11Texture2D` (`R8_UNORM` -> `R16G16_SINT`) |
| **Overlay Presentation** | `DirectComposition` or `CreateSwapChainForHwnd` (`ALLOW_TEARING`) + Waitable Flip | `ID3D11Texture2D` |

### VRAM Dataflow

```mermaid
flowchart LR
    WGC["WGC FreeThreaded Pool /<br/>DXGI Dup (ID3D11Texture2D)"] --> RING["3-Frame VRAM Ring Buffer<br/>(F_{t-2}, F_{t-1}, F_t)"]
    RING --> P0["Pass 0: Luma Pyramid &<br/>Scene-Cut Reduction<br/>(pyramid_cut.hlsl)"]
    P0 --> P1A["Pass 1A: HLSL Pyramid Flow<br/>(flow_pyramid.hlsl, Universal)"]
    P0 --> P1B["Pass 1B: NvOFD3D11 NVOFA<br/>(nvof_backend.cpp, Optional)"]
    P1A --> P2["Pass 2: Fwd-Bwd<br/>Disocclusion Check<br/>(disocclusion.hlsl)"]
    P1B --> P2
    RING --> P3["Pass 3: 3-Frame<br/>Static-HUD Mask<br/>(hud_mask.hlsl)"]
    P2 --> P4["Pass 4: Occlusion-Aware<br/>Warp & HUD Composite<br/>(warp_composite.hlsl)"]
    P3 --> P4
    P0 --> P4
    P4 --> PACER["Dual-Deadline Frame Pacer<br/>(WaitableTimerExW + QPC)"]
    RING --> PACER
    PACER --> SC["Waitable Flip SwapChain /<br/>DirectComposition Overlay"]
```

On Linux (`shaders/vulkan/*.comp`, `src/platform/linux/`) and macOS (`shaders/metal/open_framegen.metal`, `src/platform/macos/`), the same 5-pass compute pipeline runs natively on Vulkan 1.2 and Metal respectively, paired with OS-native capture (`XComposite`/`XGetImage` on Linux, `ScreenCaptureKit` on macOS) and `clock_nanosleep(TIMER_ABSTIME)` / `WakeSignal` pacing.

---

## 3. Shader Passes & Quality Presets

All passes share texture contracts so `NVOFA` and the three `HLSL` quality presets are hot-swappable:

- **Pass 0 (`shaders/pyramid_cut.hlsl`):** Generates a 4-level feature pyramid (`1/2`, `1/4`, `1/8`, `1/16`, plus `1/32` on D3D11 for very fast motion; Rec.709 luma in red, `0.5 * (R - B)` in green so the flow search can separate equally bright surfaces) and computes a 64-bin histogram L1 distance + `1/16` MAD cut flag (`CutFlagOut`). On hard cuts, `Pass 4` passes `F_t` through bit-exactly.
- **Pass 1A (`shaders/flow_pyramid.hlsl`):**
  - All presets (D3D11 only so far): `CSFlowWide` searches `25x17` positions at `1/32`, up to 384 px away, where neither standing still nor a near match fits. The positions of one texel are shared out over 64 threads. `1/16` takes such a vector only if it is clearly better and at least 19 of the 25 blocks around report the same motion.
  - `Quality`: Coarse-to-fine `1/16 -> 1/8 -> 1/4` block matching (17 points of a `5x5` patch, half-texel + parabolic sub-pixel refinement). `1/16` searches a `5x5` window, then `13x13` where that finds no good match; a far match has to be clearly better, so repeating patterns do not jump by a period. It then tries the last frame's motion at the same place and 48 px around, which also has to be clearly better. `1/8` also tries vectors from 48 px away + `3x3` vector median filter.
  - `Balanced` (default for UMA/iGPUs such as AMD Radeon 780M & Intel Iris Xe): Full `5x5` search at `1/16` and `1/8`, followed by `CSFlowLevelBalanced` at `1/4` using a `13`-tap checkerboard `5x5` patch and `3x3` local search (~3-4x lower texture bandwidth at level 1 while preserving large-motion tracking).
  - `Performance`: Terminates motion search at `1/8` resolution (`4x` fewer flow/disocclusion threads) and switches `Pass 4` to bilinear warping and `5x5` HUD dilation for low-TDP handhelds.
- **Pass 1B (`src/gpu/nvof_backend.cpp`, `shaders/nvof_convert.hlsl`):** Uses `NV_OF_MODE_OPTICALFLOW` on a `4x4` grid (`S10.5` fixed-point) on supported NVIDIA GPUs (Turing `TU10x` and newer, excluding `TU117`). Probes `nvCreateOpticalFlowD3D11` and `NV_OF_CAPS_SUPPORTED_OUTPUT_GRID_SIZES` directly so GTX 10-series and GTX 1650 GPUs fall back cleanly to HLSL.
  - On D3D11, `CSFlowWide` also runs after the hardware, except where the hardware's motion fits. `CSFlowRescue` (`1/8`) and `CSFlowRescueFine` (`1/4`) refine what it finds and overwrite the hardware's motion only where the new one is over 64 px long, passes the same vote and fits clearly better.
- **Pass 2 (`shaders/disocclusion.hlsl`):** Multi-span flow divergence and warp-asymmetry check producing directional occlusion weights `(c_prev, c_curr)`. `CSMotionCells` and `CSMotionRegions` then rate the motion in `16x16` px cells and mark areas where it is noise; Pass 4 mixes both frames there, moved along with the surrounding motion where that fits better. `CSFrameScore` (Windows) turns the average into a 0 to 100 score. Below `min_frame_score` it sets a flag on the GPU and Pass 4 outputs the last real frame, so nothing waits for a readback.
- **Pass 3 (`shaders/hud_mask.hlsl`):** 3-frame temporal stationarity (constant colour, or for see-through HUD a constant edge) + running edge average over about 12 frames for HUD over busy scenery + Sobel/ridge edge detector + neighborhood motion check (a pixel that follows the motion together with its surroundings is scrolling content if places nearby in its colour have changed) + a count of how far things have moved while a pixel kept its colour although moving along would have changed it (three bits next to the edge average; after about 32 px and at least four frames the edge and motion checks above no longer apply to it, only constant colour and motion nearby; not in `Performance`) + morphological dilation with seed early-out.
- **Pass 4 (`shaders/warp_composite.hlsl`):** Phase-`alpha` Catmull-Rom 5-tap bicubic (or bilinear in `Performance`) warp with occlusion weighting and nearest-in-time static HUD compositing (the unchanged inside of an icon counts as HUD when mask pixels surround it), plus optional VRAM-resident `fps_overlay.hlsl` telemetry pill.
  - With `--neural` (NVOFA only, off by default), a small network (`src/gpu/neural_flow.cpp`, `shaders/neural`) corrects the motion for each generated frame between 0.21 and 0.79 of the way: where to look in each of the two frames and how much each one counts, per `4x4` px. It never outputs colors. It was trained on moments from 1/3 to 2/3 and is only asked about those; closer to a real frame its motion is shortened in proportion. If its shaders cannot be loaded, the app goes on without it. `CSNeuralDoubt` rates per `16x16` px how well its motion and the hardware's fit. `CSNeuralComposite` goes back to the hardware's motion where that fits far better and is not noise, and mixes both frames in place where it is noise and the network's does not fit either. The HUD is handled as usual. The shaders are generated by `tools/neural/export.py` with the weights as plain numbers.

---

## 4. Causality & Continuous-Phase Pacing (`src/pacing/`)

You cannot interpolate between `Frame N-1` and `Frame N` at phase `alpha in (0, 1)` before `Frame N` arrives from the game.

Given mean input period `T_in` (last 24 frames, excluding only true outliers: compositor timestamps are rounded to whole refreshes, so a trimmed mean misreads rates such as 120 FPS on 144 Hz) and target output period `T_out = 1 / F_target` (`Delta_alpha = T_out / T_in`), a continuous virtual clock generates phases `alpha_k in (0, 1]` inside each input window:

| Mode | Multiplier | `T_out` | Phase Step `Delta_alpha` | Emitted Phases Per Input Window |
| :--- | :--- | :--- | :--- | :--- |
| `60 -> 120 Hz` | `2.00x` | `8.33 ms` | `1 / 2` | `0.50, 1.00` (exact 2x half-frame holdback optimization) |
| `60 -> 144 Hz` | `2.40x` | `6.94 ms` | `5 / 12` | `5/12, 10/12 \| 3/12, 8/12 \| 1/12, 6/12, 11/12 \| ...` |
| `60 -> 165 Hz` | `2.75x` | `6.06 ms` | `4 / 11` | `4/11, 8/11 \| 1/11, 5/11, 9/11 \| 2/11, 6/11, 10/11 \| ...` |
| `40 -> 120 Hz` | `3.00x` | `8.33 ms` | `1 / 3` | `1/3, 2/3, 1.00` |

Outside exact `2x`, phases are computed against a smoothed source timeline (predict `last + T_in`, correct 20% of the error) rather than raw arrivals, so refresh rounding does not turn into judder. Every slot the virtual clock passes is either presented or returned with `FramePacer::abandon_from`. `tests/pacer_sim.h` models this loop and guards output rate, hitches, and judder.

Two-stage timing uses `CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, ...)` to wake `~200 us` before each deadline and bridges the final interval via `QueryPerformanceCounter` + `_mm_pause()`, interrupting immediately if a new frame or stop signal arrives.
