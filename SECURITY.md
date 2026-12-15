# Security Policy

## Scope & Threat Model

`open-framegen` is a local user-mode Windows desktop utility that captures application windows via `Windows.Graphics.Capture` (`WGC`) or `DXGI OutputDuplication` (`IDXGIOutputDuplication`) and renders an independent click-through overlay window.

By design:
- `open-framegen` runs strictly as an unprivileged standard user process (no administrator elevation or UAC manifest required).
- `open-framegen` never calls `OpenProcess`, touches target process memory, or injects DLLs; executable names are resolved through read-only OS process table snapshots (`CreateToolhelp32Snapshot`).
- Frame generation and capture store no telemetry and make zero network connections. Settings remain locally in `%APPDATA%\OpenFrameGen\settings.json`.
- Optional update checks (`Updates` button, `--check-update` / `--update`, or opt-in `check_updates_on_startup`) only query `https://api.github.com/repos/tylerbarna/open-framegen/releases/latest` over HTTPS, restrict downloads to trusted GitHub release hosts, and require SHA-256 verification (`bcrypt.dll`) against the release `*-SHA256.txt` manifest before launching any downloaded update.
- NVIDIA Optical Flow (`nvofapi64.dll`) is loaded strictly from `System32` via `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` to prevent DLL hijacking.

## Reporting a Vulnerability

If you discover a security issue (such as a DLL search-order vulnerability, unsafe file/settings parsing, update verification flaw, or overlay/input-capture bug), please report it privately via GitHub Security Advisories on `tylerbarna/open-framegen` rather than opening a public issue.
