# NVIDIA Optical Flow SDK Header Boundary

`open-framegen` does **not** redistribute any proprietary NVIDIA binaries (`nvofapi64.dll` or `NvOFFRUC.dll`).

When the optional `NVOFA` motion-vector backend is enabled on Windows:
1. Interface definitions use NVIDIA's MIT-licensed `nvOpticalFlowCommon.h` and `nvOpticalFlowD3D11.h` headers.
2. At runtime, `src/gpu/nvof_probe.cpp` dynamically resolves `C:\Windows\System32\nvofapi64.dll` from the installed NVIDIA display driver via `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)`.
3. If `nvofapi64.dll` is absent or the GPU does not expose `NVOFA` (e.g. non-NVIDIA GPUs or `TU117`), `open-framegen` falls back cleanly to the open-source HLSL `cs_5_0` pyramid flow backend (`shaders/flow_pyramid.hlsl`).
