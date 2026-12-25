# Security Policy

## Scope & Threat Model

`open-framegen` is a local user-mode desktop utility that captures application windows via OS compositor APIs (`Windows.Graphics.Capture` / `IDXGIOutputDuplication` on Windows, `ScreenCaptureKit` on macOS, `XComposite` / `XGetImage` on Linux) and renders an independent click-through overlay window.

By design:
- `open-framegen` runs as an unprivileged standard user process (no administrator elevation, root privileges, or UAC manifest required).
- `open-framegen` never calls `OpenProcess`, touches target process memory, or injects DLLs; executable names on Windows are resolved through read-only OS process table snapshots (`CreateToolhelp32Snapshot`).
- Frame generation and capture store no telemetry and make zero network connections. Settings are stored locally in `%APPDATA%\OpenFrameGen\settings.json` (Windows), `~/Library/Application Support/OpenFrameGen/settings.json` (macOS), or `$XDG_CONFIG_HOME/open-framegen/settings.json` (Linux).
- Optional update checks (`Updates` button, `--check-update` / `--update`, or the automatic checks and installs in Settings, both off by default) only query `https://api.github.com/repos/tylerbarna/open-framegen/releases/latest` over HTTPS, enforce a strict GitHub host/path redirect allowlist, and verify SHA-256 digests against the release `*-SHA256.txt` manifest before launching any downloaded update (using WinHTTP + CNG `bcrypt.dll` on Windows, or `curl` + `shasum`/`sha256sum` staged in a private `mkdtemp` directory on macOS/Linux).
- On Windows, all binaries call `SetDllDirectoryW(L"")` at startup, and NVIDIA Optical Flow (`nvofapi64.dll`) is loaded strictly from `System32` via `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` to prevent DLL hijacking.

## Reporting a Vulnerability

If you discover a security issue (such as a DLL search-order vulnerability, unsafe file/settings parsing, update verification flaw, or overlay/input-capture bug), please report it privately via GitHub Security Advisories on `tylerbarna/open-framegen` rather than opening a public issue.
