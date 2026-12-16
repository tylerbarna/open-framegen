# Linux Implementation & Wayland Roadmap

`open-framegen` builds natively on Linux (`src/platform/linux/`) with a **Vulkan 1.2+ Compute** motion/disocclusion/HUD/warp pipeline (`shaders/vulkan/*.comp` compiled to SPIR-V via `glslangValidator`), **X11 / XWayland** capture (`XCompositeNameWindowPixmap` offscreen pixmap capture with `XGetImage` fallback), click-through shaped overlay presentation (`XShapeCombineRectangles` + `XPutImage`), `clock_nanosleep(CLOCK_MONOTONIC)` frame pacing, a dynamically loaded **GTK3** GUI (`OpenFrameGen`), and a headless-capable CLI (`open-framegen`).

## Subsystem Status

| Subsystem | Implemented (Current) | Planned (Pure Wayland / Zero-Copy) |
| :--- | :--- | :--- |
| **Frame Capture** | X11 / XWayland (`XCompositeNameWindowPixmap` offscreen capture + `XGetImage` fallback, recursive `_NET_CLIENT_LIST` / `XQueryTree` window enumeration) | `xdg-desktop-portal` ScreenCast + `PipeWire` (`SPA_DATA_DmaBuf`) -> `VK_EXT_external_memory_dma_buf` |
| **Compute Shaders** | Vulkan 1.2+ GLSL 450 compute shaders compiled to SPIR-V (`Quality`, `Balanced`, `Performance`) | Optional `VK_KHR_swapchain` direct presentation + `VK_KHR_present_wait` VRR pacing |
| **Hardware Flow (Optional)** | Universal Vulkan compute (with Mesa Lavapipe fallback via `--software` / `OFG_FORCE_WARP=1`) | Optional `libnvidia-opticalflow.so.1` (`NvOFVulkan`) for RTX GPUs |
| **Overlay Presentation** | Transparent click-through X11 overlay (`XShapeCombineRectangles` empty input region) | Native Wayland `wlr-layer-shell` / `wp_presentation` + `gamescope` integration |
| **High-Res Pacer** | `clock_gettime(CLOCK_MONOTONIC)` + `clock_nanosleep(TIMER_ABSTIME)` (`src/core/clock_posix.cpp`) | Same |
| **GUI & Updates** | Dynamic `dlopen("libgtk-3.so.0")` GUI + POSIX SHA-256-verified `.tar.gz` updater (`curl` + `tar`) | Optional `StatusNotifierItem` tray integration |

## Testing Status

- Automated Vulkan compute unit tests, live WSLg XWayland window capture/overlay session runs, and Mesa Lavapipe CI checks pass (`ctest` 7/7).
- Physical Linux GPUs (`AMD RADV`, `Intel ANV`, `NVIDIA proprietary`) and SteamOS / Gamescope compositors remain untested on bare metal and are targeted for community testing and follow-up zero-copy DMA-BUF/PipeWire work.
