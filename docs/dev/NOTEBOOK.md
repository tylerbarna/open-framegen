# Research notebook

Working notes for getting `open-framegen` to production quality. Newest entries last. Measured results only; say how each was measured. Not shipped in release archives (`docs/*.md` does not match this folder).

## Method rules (learned the hard way)

- Never build and measure on the same machine at once. A concurrent compile once made 0.2.3 look like it presented 40 FPS.
- Repeat live runs and alternate versions before concluding anything. One run is an anecdote.
- Medians hide stalls. Compare achieved output FPS with the target, and count hitches (gaps over 2.5 output periods).
- Judge shaders on `ofg-bench --eval-scenes` as well as unit tests. A variant that won every synthetic test scored 18 dB on the repeating grid.
- Check the instrument: the first pacing simulator scored against rounded arrivals and rewarded copying the rounding error.

## Tried and rejected

| Idea | Result |
| :--- | :--- |
| MMCSS, high process priority, GPU thread priority 7 | No measurable change with CPU at 80-90% or GPU at 99%. Removed. |
| Fallback to a plain blend where flow looks unreliable | Cost 8-10 dB in object wakes, neutral on scenes. Removed. |
| Occlusion trigger on flow discontinuity alone | Cost 5-9 dB on plain motion, neutral on scenes. Removed. |
| 0.2.3 flow search with the new median | Best on synthetic tests, 18 dB on the repeating grid. Rejected. |
| 0.2.3 flow search at one or two levels only | Each mix trades one weakness for another. Rejected. |
| Locking output slots to DWM's refresh clock | No fewer skips on hardware, more delay. Removed. |
| Dropping NVOFA hints when the cut flag is late | Fails `test_nvof_backend` every time. Reverted. |

## Log

### 2026-12-23: recovery and pacing

- WGC on Windows 11 24H2+ throttles to ~16.7 ms by default, i.e. 48 FPS on 144 Hz. Fixed with `IGraphicsCaptureSession5::put_MinUpdateInterval` (1 ms).
- Pacer: slots handed back when abandoned, untrimmed period average, smoothed source timeline (gain 0.2), overload needs three strikes. Total simulated judder over 17 cases 31.9 -> 9.7 ms.
- RTX 2080, 1440p, 60 FPS source, 4 s runs: VRR mode 0 hitches (2 runs). Composited 144 on 144 Hz slips a refresh 5-8 times per run.
- Scene PSNR: NVOFA 28.6 -> 32.6 dB, HLSL 28.2 -> 30.7 dB.

## Open questions

- [ ] Linux (low priority, Windows comes first): shaders compile, C++ not compiled, nothing run. CI will build it on push.
- [ ] Leading edges with shader flow: 17 dB vs 33 dB in 0.2.3 (`test_disocclusion`).
- [ ] No real game tested. (5-minute soak: no leak.)
- [ ] Lifecycle untested: a real driver reset (only simulated) and a display mode change on one monitor.
- [ ] `Install.ps1` and the Inno Setup installer not run.

### 2026-12-23: production pass, part 1

- `ofg-test-target --lifecycle` (move, resize, drag-resize, minimize, hide, freeze, close on a 12 s cycle): session survives two full cycles, exits `target_window_closed`, handles 476-481, threads 34-35.
- **Display-locked pacing: built, measured, removed.** The simulator predicted ~6 skipped refreshes per second from clock drift (assuming a 143.97 Hz display) and 0 with outputs locked to DWM's clock. On hardware (RTX 2080, 1440p, 60 and 40 FPS sources, 2 x 9 s each, alternating, first second excluded): the real clock is 144.03-144.08 Hz, i.e. one skip per 12-30 s; the lock put deadlines at phase 0.5 as designed but did not reduce skips and presented later (p90 10.5 ms).
- **The 20 ms stalls are the Windows compositor.** `DwmFlush` timing, 7 s per condition, 2 rounds: slow intervals (>17 ms) idle 4 / 0, test game alone 9 / 12, game + overlay 14 / 11. Same bursts without our overlay. During a burst DWM, WGC timestamps and our latency wait all run at 20.5 ms (48.8 Hz). Cause unknown (guess: variable refresh); only seen on one PC.
- Start-up: one 10 s run had a 203 ms stall in its first second, but it started right after a compile. The 8 later traced runs had no gap over 45 ms in the first 2.5 s. Not a problem; still exclude the first second from A/B runs.
- 5-minute soak (60 FPS +-15%, 141 Hz VRR mode): private memory flat at 115.7 MB, handles 462-467, 138.6 of 141 FPS, 46 hitches, longest gap 98 ms.
- Independent review of the GPU code: slot handed back on the late-drop exit (fixed), Vulkan feature never enabled (fixed), Metal threadgroup limit unchecked (fixed).
- Review suggestion rejected: dropping NVOFA temporal hints when the cut flag is not readable yet. Fails `test_nvof_backend` 6/6 (occlusion 16.97 dB), because "not ready" is the normal case under load. A late or missed reset after a cut remains a known minor flaw.
- `CSFlowLevel`: loops instead of forced unrolling, and a real branch for the extra taps. fxc 43 s -> 2.4 s, scene PSNR identical (32.580 / 30.703 dB), flow pass 1.55 -> 1.48 ms (one run each).
- GUI shows plain stop reasons and average FPS instead of internal codes and P50.
- All 11 Vulkan shaders compile with an old local glslang 11.0. The Linux C++ is still not compiled; nothing has run on Linux.

### 2026-12-24: production pass, part 2 (Windows)

- Priority set: Windows first; Linux and macOS are nice-to-haves.
- Driver reset: `run_live_session` wraps `run_session_once` and rebuilds on `dxgi_device_lost` (or a render error with a removed device), max 3 times. Tested with a simulated loss at 0.6 s: 1 recovery, kept presenting. Leftover `WM_QUIT` messages must be drained between attempts.
- Display rate was read once at start. Now polled every second on the message thread. Moving the test window from the 144 Hz to the 75 Hz monitor retargets to 75.
- Focus loss, minimize and hide with the foreground gate on: 6 pauses in 23 s, resumed each time, clean exit.
- `achieved_output_fps` now only counts presents whose interval was measured. It still reads high (152-154 vs 144) if the window is being drag-resized: each new size yields an extra captured frame. Undisturbed stretches hold 144.
- Release zip (`package_release.ps1`) extracted with `Expand-Archive` and run with the build's shader folders hidden: `--check` PASS, bundled profile found, GUI self-test exit 0. The zip has backslash paths when made with Windows PowerShell 5.1 (non-Windows unzip tools misread it); CI uses `pwsh`.
