# Community Profiles

Bundled profiles in `profiles/community/*.json` are shipped with OpenFrameGen releases so common games and D3D11 targets attach automatically with tuned settings (target rate, quality preset, VRR flags, and HUD/ghosting thresholds).

> Tested profiles for additional GPUs (desktop AMD Radeon, Intel Arc, RTX/GTX cards, handheld APUs, Apple Silicon, and Linux Vulkan setups) are welcome.

---

## Submitting a Community Profile PR

1. Tune and verify your game in OpenFrameGen (or via **Test & Tune...** -> **Apply to Main Settings** -> **Save**).
2. Export your saved profile JSON using the CLI:
   ```powershell
   open-framegen.exe --export-profile "Your Profile Name"
   ```
   (Or copy the matching entry from `%APPDATA%\OpenFrameGen\settings.json`.)
3. Save the file as `profiles/community/<game-slug>.json` (lowercase kebab-case, e.g. `elden-ring.json`). Files starting with `_` (such as `_template.json`) are ignored at runtime.
4. Fill out the fields in `tested_hardware` with the GPU, resolution, and in-game baseline FPS cap you actually tested.
5. Validate locally before opening a PR:
   ```powershell
   pwsh -File .\scripts\validate_profiles.ps1
   ```
6. Open a Pull Request using the **Community Profile** PR template.

---

## JSON Schema (`schema_version: 1`)

| Field | Type | Required | Description |
| :--- | :--- | :--- | :--- |
| `schema_version` | integer | Yes | Must be `1` |
| `name` | string | Yes | Display name in the Profile selector |
| `window_filter` | string | Yes* | Case-insensitive window title substring (`*` at least one of `window_filter` or `exe_name` must be non-empty) |
| `exe_name` | string | No | Exact executable filename (e.g. `eldenring.exe`), matched via OS process table without `OpenProcess` |
| `target_fps_mode` | string | Yes | `"auto"`, `"120"`, `"144"`, `"165"`, `"240"`, `"2x"`, `"3x"`, `"4x"`, or numeric `24..500` / `1.1x..8.0x` |
| `backend` | string | Yes | `"auto"`, `"nvof"`, or `"hlsl"` |
| `quality` | string | Yes | `"auto"`, `"quality"`, `"balanced"`, or `"performance"` |
| `hud_strength` | string | Yes | `"standard"`, `"strong"`, `"off"`, or `"custom"` |
| `vrr_clamp` | boolean | Yes | Enable `-3 Hz` VRR ceiling clamp |
| `allow_tearing` | boolean | Yes | Enable `DXGI_PRESENT_ALLOW_TEARING` |
| `show_fps_overlay` | boolean | No | Default `false` |
| `cut_mad_thresh` | number | No | Range `0.05..0.80` (default `0.22`) |
| `cut_hist_thresh` | number | No | Range `0.10..0.99` (default `0.55`) |
| `occ_thresh` | number | No | Range `0.25..12.0` (default `3.0`) |
| `hud_diff_thresh` | number | No | Range `0.0..0.25` (default `0.015`) |
| `hud_edge_thresh` | number | No | Range `0.01..999.0` (default `0.12`) |
| `min_frame_score` | number | No | Range `0..95` (default `0` = off): repeat the last frame when a generated one scores lower |
| `neural` | boolean | No | Default `false`. Correct NVIDIA's motion with the experimental network (needs `NVOFA`) |
| `notes` | string | No | Recommended in-game frame cap, window mode, or tuning advice |
| `tested_hardware` | array | Yes | At least one `{ "gpu", "resolution", "source_fps" }` record from real testing |
