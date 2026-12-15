# Security Policy

## Scope & Threat Model

`open-framegen` is a local user-mode Windows desktop utility that captures application windows via `Windows.Graphics.Capture` (`WGC`) or `DXGI OutputDuplication` (`IDXGIOutputDuplication`) and renders an independent click-through overlay window.

By design:
- `open-framegen` runs strictly as an unprivileged standard user process (no administrator elevation or UAC manifest required).
- `open-framegen` never touches target process memory, opens target process handles, or injects DLLs.
- `open-framegen` makes zero network connections and stores no telemetry; settings remain locally in `%APPDATA%\OpenFrameGen\settings.json`.
- NVIDIA Optical Flow (`nvofapi64.dll`) is loaded strictly from `System32` via `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` to prevent DLL hijacking.

## Reporting a Vulnerability

If you discover a security issue (such as a DLL search-order vulnerability, unsafe file/settings parsing, or overlay/input-capture bug), please report it privately via GitHub Security Advisories on `tylerbarna/open-framegen` rather than opening a public issue.
