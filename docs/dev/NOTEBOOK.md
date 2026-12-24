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

## Log

### 2026-12-23: recovery and pacing

- WGC on Windows 11 24H2+ throttles to ~16.7 ms by default, i.e. 48 FPS on 144 Hz. Fixed with `IGraphicsCaptureSession5::put_MinUpdateInterval` (1 ms).
- Pacer: slots handed back when abandoned, untrimmed period average, smoothed source timeline (gain 0.2), overload needs three strikes. Total simulated judder over 17 cases 31.9 -> 9.7 ms.
- RTX 2080, 1440p, 60 FPS source, 4 s runs: VRR mode 0 hitches (2 runs). Composited 144 on 144 Hz slips a refresh 5-8 times per run.
- Scene PSNR: NVOFA 28.6 -> 32.6 dB, HLSL 28.2 -> 30.7 dB.

## Open questions

- [ ] Linux: shaders changed but not compiled or run.
- [ ] Leading edges with shader flow: 17 dB vs 33 dB in 0.2.3 (`test_disocclusion`).
- [ ] No real game tested. No long session tested (leaks, drift).
- [ ] Window lifecycle: resize, minimize, focus loss, target exit, display mode change, device loss.
- [ ] `CSFlowLevel` takes 43 s to compile with fxc; a missing `.cso` would mean a 43 s freeze at start-up.
