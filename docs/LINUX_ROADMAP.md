# Linux Porting Roadmap (Future Work)

`open-framegen` currently targets **Windows 10/11 Direct3D 11** (`CMakeLists.txt` enforces `WIN32`). A native Linux version is planned as a future milestone rather than an active release target, particularly for SteamOS / Bazzite / Wayland handhelds (ROG Ally, Steam Deck) and desktop Linux gaming.

## Subsystem Mapping: Windows D3D11 -> Linux

| Subsystem | Windows (Current) | Linux (Planned) | Notes |
| :--- | :--- | :--- | :--- |
| **Frame Capture** | `Windows.Graphics.Capture` / `IDXGIOutputDuplication` | `xdg-desktop-portal` ScreenCast + `PipeWire` (`SPA_DATA_DmaBuf`) | Zero-copy DMA-BUF import into Vulkan (`VK_EXT_external_memory_dma_buf`) |
| **Compute Shaders** | D3D11 `cs_5_0` HLSL (`fxc.exe` / `d3dcompiler_47`) | Vulkan 1.2+ Compute + SPIR-V compiled from existing `.hlsl` via `dxc -spirv` | Existing HLSL math (`pyramid_cut`, `flow_pyramid`, `disocclusion`, `hud_mask`, `warp_composite`) is structured to port cleanly to SPIR-V |
| **Hardware Flow (Optional)** | `nvofapi64.dll` (`NvOFD3D11`) | `libnvidia-opticalflow.so.1` (`NvOFVulkan`) | Same MIT header pattern (`nvOpticalFlowVulkan.h`) with automatic Vulkan compute fallback for AMD `RADV` / Intel `ANV` |
| **Overlay Presentation** | `DirectComposition` + `IDXGISwapChain2` | Wayland `wlr-layer-shell` / transparent click-through input region (`wl_region`), or `gamescope` / X11 `SHAPE` fallback | Click-through (`wl_surface::set_input_region` empty) + VRR (`wp_presentation` / Vulkan `VK_KHR_present_wait`) |
| **High-Res Pacer** | `CreateWaitableTimerExW` + `QueryPerformanceCounter` | `clock_gettime(CLOCK_MONOTONIC)` + `timerfd` / `clock_nanosleep` | Sub-millisecond wakeup pacing |
| **GUI** | Native Win32 + GDI+ | GTK4 / `libadwaita` or lightweight Vulkan/SDL3 UI | Optional tray via `StatusNotifierItem` (`libayatana-appindicator`) |

## Current Status

- Not yet implemented; Windows `v0.2.0` focuses on multi-GPU generalization (AMD RDNA3 / ROG Ally, Intel, broader NVIDIA) and public Windows packaging.
- Contributions or design proposals for a `src/platform/linux/` + Vulkan compute backend are welcome once the core `IInterpolator` / `ICaptureBackend` abstractions are split cleanly from D3D11 headers.
