# Research notebook

Working notes for getting `open-framegen` to production quality. Newest entries last. Measured results only; say how each was measured. Not shipped in release archives (`docs/*.md` does not match this folder).

## Method rules (learned the hard way)

- Never build and measure on the same machine at once. A concurrent compile once made 0.2.3 look like it presented 40 FPS.
- Repeat live runs and alternate versions before concluding anything. One run is an anecdote.
- Medians hide stalls. Compare achieved output FPS with the target, and count hitches (gaps over 2.5 output periods).
- Judge shaders on `ofg-bench --eval-scenes` as well as unit tests. A variant that won every synthetic test scored 18 dB on the repeating grid.
- Recorded gameplay is unevenly spaced: the held-out middle frame is often not the midpoint. Use `--eval-csv` and score the best of phases 1/3, 1/2, 2/3.
- Check the instrument: the first pacing simulator scored against rounded arrivals and rewarded copying the rounding error.

## Tried and rejected

| Idea | Result |
| :--- | :--- |
| MMCSS, high process priority, GPU thread priority 7 | No measurable change with CPU at 80-90% or GPU at 99%. Removed. |
| Fallback to a plain blend where flow looks unreliable | Cost 8-10 dB in object wakes, neutral on scenes. Removed, then added back in a narrower form (see the last entry). |
| Occlusion trigger on flow discontinuity alone | Cost 5-9 dB on plain motion, neutral on scenes. Removed. |
| 0.2.3 flow search with the new median | Best on synthetic tests, 18 dB on the repeating grid. Rejected. |
| 0.2.3 flow search at one or two levels only | Each mix trades one weakness for another. Rejected. |
| Occlusion hypothesis test in the warp pass (use one frame where the other is covered) | Wrong diagnosis: 0.7-2.6 dB worse on scenes, up to 1 ms slower. Never shipped. |
| Locking output slots to DWM's refresh clock | No fewer skips on hardware, more delay. Removed. |
| Dropping NVOFA hints when the cut flag is late | Fails `test_nvof_backend` every time. Reverted. |
| Occlusion-guided upsampling, endpoint layer test and sub-pixel refinement in the warp (~200 lines, earlier prototype) | Whole frame 26.90 vs 26.92 dB without. Not taken. |
| Borrowing flow from 16-48 px away where a pixel's own flow fits badly | Best version: +0.10 dB, HUD -0.07 dB, 0.5 ms per cycle, no visible change beside the HUD. Not taken. |
| 2x2 splatting of midpoint flow; HUD mask with memory of earlier frames | +0.003 and +0.02 dB. Not taken. |
| Filling in the scenery's flow under and next to the HUD | HUD area 1-3 dB worse at every margin tried: HUD parts the mask misses get dragged along. Three passes, removed. |

## Log

The long-term plan is in [ROADMAP.md](ROADMAP.md).

### 2026-12-23: recovery and pacing

- WGC on Windows 11 24H2+ throttles to ~16.7 ms by default, i.e. 48 FPS on 144 Hz. Fixed with `IGraphicsCaptureSession5::put_MinUpdateInterval` (1 ms).
- Pacer: slots handed back when abandoned, untrimmed period average, smoothed source timeline (gain 0.2), overload needs three strikes. Total simulated judder over 17 cases 31.9 -> 9.7 ms.
- RTX 2080, 1440p, 60 FPS source, 4 s runs: VRR mode 0 hitches (2 runs). Composited 144 on 144 Hz slips a refresh 5-8 times per run.
- Scene PSNR: NVOFA 28.6 -> 32.6 dB, HLSL 28.2 -> 30.7 dB.

## Open questions

- [ ] Linux (low priority, Windows comes first): CI builds it and its tests pass; no live session has been run.
- [ ] No live session on a real game. Recorded gameplay is used instead (see 2026-12-24, recorded gameplay). (5-minute soak: no leak.)
- [ ] Lifecycle untested: a real driver reset (only simulated) and a display mode change on one monitor.
- [ ] Inno Setup installer never run. CI compiles it (6.7.1).
- [ ] Live session on the 3050 Ti laptop (was locked), and any run on real AMD hardware.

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

### 2026-12-24: leading edges with shader flow (fixed)

- Cause: **the flow search matched luma only.** In `test_disocclusion` the box has luma 0.50-0.56 and the background just ahead of it 0.44-0.62, so the object's front 8 px got random motion (-6 to -15 instead of +12). Found by dumping the flow at each pyramid level; two rounds of reasoning from the final image pointed at the wrong stage. 0.2.3's 33 dB was at least partly luck.
- Fix: the pyramid stores luma and 0.5 * (R - B) (RG16F); cost = |d luma| + |d chroma|. Weight 0 reproduces the old numbers exactly.
- Leading edge 17.0 -> 31.9 dB, wake 30.2 -> 27.8 dB. Scenes at 540p: Quality 30.70 -> 31.03, Balanced 30.81 -> 30.79, Performance 28.59 -> 29.33. Mean over 3 resolutions x Quality/Balanced: 30.66 -> 30.75, i.e. nearly neutral. 720p is mixed (Balanced 30.91 -> 30.67).
- Weights 0.25 / 0.5 / 1 / 2 tried; 1 was best overall, 2 lost 2 dB on one scene at 640x360.
- Flow pass at 1440p on the 2080: 1.50 ms vs 1.56-1.91 before (alternating, 3 rounds). First timing run was 3.5x off because the GPU had dropped to idle clocks: alternate and repeat.
- `test_diagnostics_and_viewport` judged one moment of the repeating grid and missed its 2.0 dB limit by 0.04. Now averages 8 moments with a 3.0 dB limit (old shader 3.32, new 3.42).

### 2026-12-24: installer, 3050 Ti, Intel

- **Uninstall.ps1 wiped its whole folder** (data loss if the ZIP was extracted into a shared folder, or with a custom `-InstallDir`). In 0.2.3 and earlier too. Now deletes a fixed list of shipped files. When a new kind of file is shipped, add it to `$OwnFiles`. `tests/test_installer.ps1` covers both cases; passes on the RTX 2080 PC.
- Intel Iris Xe is the best timing instrument available: repeats within ~1%. Both NVIDIA cards change clocks between runs (3050 Ti at 510 MHz, 3-5x swings), so its timings were discarded.
- Iris Xe, 1080p, ms (0.2.3 -> now): Balanced flow 2.57 -> 1.39, warp 0.74 -> 1.32, cycle 5.13 -> 4.97. Quality flow 5.35 -> 3.63, warp 0.75 -> 1.08, cycle 8.14 -> 6.8. The warp runs once per output frame, so its cost counts most at high ratios.
- Warp: explicit `[branch]` gave 1-2%; skipping candidates when the current error is under the 0.045 margin gave 26% (Balanced). Output identical.
- Iris Xe scene PSNR matches the 2080's shader path within 0.1 dB, so colour matching works on real Intel hardware.
- 3050 Ti hardware flow is not generally weaker (corrects an earlier impression): at 1080p it averages 32.9 vs 33.4 dB. Below 1080p it loses 6-11 dB on the repeating grid only. Not worth tuning for.

### 2026-12-24: recorded gameplay

- Source: a 10-minute 1440p recording of a real game (local only, never commit frames: they show a player ID). It was captured through the 48 FPS limit fixed on 2026-12-23 and stored at a constant 60 FPS, so a third of the video frames are repeats. The capture timestamps identify the real ones: offset -13 ms, median packet 11 KB for repeats vs 116 KB for new frames.
- 11 clips of 61 frames, every second frame held out (so motion is twice what a player would see). Mean of best-phase PSNR on the RTX 2080: NVOFA 28.42, HLSL Quality 27.83, Balanced 27.83, Performance 27.52 dB. Action clips are 24-26 dB, menus 31-43. Balanced equals Quality here, which the synthetic scenes also suggest.
- **Uneven frame times are the norm in action.** The game averages about 39 FPS with p90 around 34 ms. The game itself is badly late 0.5-1.4 times a second, but the pacer hitched 2-4 times a second, because it held back exactly one mean input period and ran dry on frames 7-10 ms late.
- Fix: an adaptive cushion, the 95th percentile of recent lateness minus 10% of an input period (refresh rounding), capped at 40%, moved slowly. Simulated over six action scenes at 141 Hz: hitches 3.60 -> 1.56 /s, output 125 -> 132 FPS, delay 27.8 -> 32.9 ms. Steady 30/40/48 FPS: no change; 60 FPS: +0.6 ms.
- **Confirmed live** (`ofg-test-target --frame-times`, 20 s of real frame times, alternating builds, 8 runs each): hitches per 13 s 50-59 (one run 29) -> 25-33, output 128 -> 135 FPS. Steady 60 FPS unchanged (0-1 hitches). Delay was only simulated, not measured.
- Side effect to look into: about 3% fewer game frames captured in uneven scenes (489 vs 504 per run). Probably a frame superseded while the loop still presents the previous window.
- `test_pacer_math` now replays five seconds of real gaps; the old pacer fails it (3.0 hitches/s, new 0.8).
- Next: look at the worst action frames (fast pan, spell effects at 19-21 dB).
- The ~3% fewer captured frames with the cushion are expected: when two game frames land close together the first is replaced before it is used. The simulator shows the same (0.9% -> 2.5%). Accepted.

### 2026-12-24: HUD in recorded gameplay

- The existing HUD score only looked at pixels the mask had already found (40+ dB). New `ui_psnr` in `--eval-csv`: edges that survive averaging the whole clip, independent of the mask. It read 24-26 dB in action. Caveat: it includes the player character, who stays mid-screen.
- `repeat_psnr` flags rows where the recording stored the same frame twice; leave out rows above 45.
- Causes: see-through HUD never passes a constant-colour test, and the warp fetched HUD pixels into the scenery (ghost letters).
- Fix: accept pixels whose luma gradient is the same (within 35%) for three frames while the surroundings move over 2 px; weight down warp samples that land on the mask. NVOFA, 11 clips: ui 27.17 -> 27.64 dB, whole frame 27.89 -> 27.93. HLSL Balanced: ui 26.33 -> 26.93. Best clips +1.8 (underwater) and +1.4 (dark combat); map, scrolling and glider menus lose up to 0.3. Synthetic scenes within 0.09 dB.
- Ablation: tolerance 0.2 / 0.35 / 0.5 much the same. Holding HUD cells still, a margin around them, and a "nothing changed" shortcut each added under 0.06 dB. Dropped.
- `test_hud_mask` now has a half-transparent outline: 0% kept with the old shader, 97% with the new (Metal).
- Still open: labels over fast detailed scenery break up; scenery tears next to HUD (a plain crossfade scores higher there); one garbled frame when the whole HUD disappears.

### 2026-12-24: earlier prototype compared, fade, hardware flow level

- An unfinished earlier prototype scored better than this branch on the 11 clips (NVOFA 28.44 vs 27.93 dB, Balanced 27.16 vs 26.86). Tested piece by piece: all of the gain came from the medium hardware flow level (+0.26, every clip) and a fade to a plain mix where flow is unreliable (+0.25).
- That fade also acted where the warp was right (speckled a clean railing, bad pixels 10.2 -> 10.7%, synthetic scenes -0.44 dB). Requiring the two warped frames to disagree (`max_cd` 0.06-0.18) fixed it: 7 action clips 26.93 -> 27.36 dB, bad pixels 10.13 -> 10.07%, scenes -0.05 dB.
- This revises "fallback to a plain blend: removed" above. Without the disagreement test it hurts; with it, it helps.
- Sharpness (gradient relative to the real frame) was 1.055 before the fade and 1.013 after: the extra 5% was false edges from tearing. The fade's cost is a double exposure in those areas.
- Mixing both frames under see-through HUD: HUD +0.29 dB, free.
- First version, 11 clips: NVOFA 28.61 / HUD 28.34, Balanced 27.22 / HUD 27.72. **It had a regression:** background just uncovered behind an object lost 4 dB (Quality) to 9 dB (Balanced, Performance), because it exists in one frame only and the frames rightly disagree. CI caught it: its Mac picks a lower preset, the local tests only ran Auto. `test_disocclusion` now runs all three presets.
- First fix: in one-sided areas fade only if the motion check failed outright. Repaired the uncovered background, but the front edge in Balanced stayed 6 dB down and the combat gain shrank.
- **Better fix:** printing the values at that edge showed correct motion that the reliability flags had wrongly condemned. Now compare how much the frames disagree after moving with how much they disagree in place. If moving helped a lot, the motion explains the pixel: no fade. This replaces the one-sided rule. Object edges are back to their accuracy without the fade in all presets (Balanced 30.0 behind, 33.0 in front), the no-match patch fades better (12.9 vs 11.7 dB) and it costs 0.015 ms per generated frame. Ratios from 0.3-0.6 to 0.5-0.9 score within 0.02 dB.
- Did not separate the two cases: averaging one-sidedness over neighbours, counting neighbours with the same motion, weighting the mix by visibility, thresholds on the flags.
- Final, 11 clips: NVOFA 28.60 / HUD 28.30, Balanced 27.16 / HUD 27.61. NVOFA synthetic scenes 32.79 dB.
- **Timing was measured on an idling GPU until now.** At 4K the RTX 2080 sat at 400-800 MHz and a cycle read 13-20 ms; with work queued between cycles it is 4-6 ms. Always check clocks before trusting a pass time.
- **Benchmark hang:** seen three times at 4K. The new time limit reported the cause on the third: a timestamp query result that never arrives. Why the driver loses it is unknown.
- A leftover benchmark run shared the GPU with one round of timings. Give every remote run a time limit.

### 2026-12-24: HUD edge memory

- Looking at frames showed that broken labels were not a warp problem: the mask had never recognised them.
- Idea: average the luma gradient per pixel over ~12 frames, like stacking exposures. First version, fixed threshold: whole frame -0.34 dB, because strong scenery edges leave a large random remainder. Dividing by the average edge strength (1 = fixed, ~0.2 = clutter) and asking for 0.9 fixed most of it.
- Remaining false hits were straight scenery edges sliding along themselves (railings, paving). A pixel found only by the memory must now be explained better by standing still than by moving with the local flow. Margins 0 to 0.06 score the same.
- 11 clips, with the corrected fade: HUD 28.30 -> 28.45 dB NVOFA, 27.61 -> 27.81 Balanced; whole frame -0.01. Ten clips gain on the HUD. The scrolling menu loses 0.19 / 0.27 dB whole frame.
- Packed into one R32_UINT texture updated in place: same scores as RGBA16F, 15 MB instead of 59 MB at 1440p, HUD pass 0.279 -> 0.242 ms (0.203 without memory).
- `--eval-scenes` pushes too few frames for the memory to switch on, so it says nothing about it. `test_hud_mask` has a 16-frame case: 75% of the outline masked with memory, 41% without, 4% left one frame after the HUD is gone.
- An earlier prototype's HUD memory (an average of the finished mask) gained only 0.09 dB: it can't remember what was never detected.

### 2026-12-24: cheaper HUD pass

- Split at 1440p before the change (RTX 2080, NVOFA Quality, 0.242 ms): leaving out the seed search saved 0.13 ms, the edge memory 0.04 and the dilation 0.04.
- **`quality_mode < 2u && UpdateEdgeMemory(px)` does not skip anything.** HLSL runs both sides of `&&`, even with a constant `false` on the left if the right side writes to a texture. Performance paid for the memory and the see-through check without using them. Use an `if`.
- `[branch]` around those checks fixed Performance (0.145 ms) but made Quality slower (0.242 -> 0.289 ms). Two copies chosen at the top give both presets their fast version.
- Dilation: a flag per 16x16 tile skips tiles without a seed, about 0.025 ms.
- No gain: sharing the neighbour reads, a luma tile in shared memory (0.254 / 0.174 ms), dilation with `Gather` (0.258 / 0.131; the best for Performance, worse for Quality).
- Result: 0.215 ms, 0.221 with shader flow, 0.150 in Performance. Per-frame scores are identical on 3 clips in all 4 modes.
- The same `&&` pattern in `CSResolveNvOfMidpoint` costs nothing measurable. Left alone.

### 2026-12-24: cheaper shader flow, timing on game frames

- **The benchmark pattern flatters some passes.** `--timing-frames` uses three real frames instead. 1440p full cycle, pattern vs game frames (mean of 3 scenes): NVOFA 2.75 vs 4.1 ms, Quality 1.82 vs 2.25, Balanced 1.64 vs 1.91, Performance 0.79 vs 0.86. NVIDIA's flow alone takes 2.4-3.4 ms there instead of 1.85. Use game frames for cost decisions.
- HUD pass from the previous entry on game frames: NVOFA 0.38 -> 0.33, 0.39 -> 0.34, 0.49 -> 0.41 ms; Performance 0.27 -> 0.17, 0.28 -> 0.18, 0.33 -> 0.21.
- Quality search, flow pass on 3 clips: 25 -> 17 points at the finest level 1.24-1.32 -> 0.90-0.95 ms; no second evaluation of the winner -0.03; half-texel diagonals skipped at the finest level -0.09. Final 0.80-0.84 ms.
- Scores: 11 clips 27.187 -> 27.187 dB, HUD 27.840 -> 27.844. Scenes 31.28 -> 31.15, all of it from the repeating grid (30.83 -> 30.37). Object edges within 0.2 dB. Balanced and Performance identical.
- Stopping a candidate once its partial sum is worse than the best: identical output, but only 1.5-3% faster. GPU threads run in groups, and the slowest one decides. Left out.
- Also dropping the quarter-texel step: another 0.1 ms, scenes -0.05 dB. Not taken.
- On clips, Quality is only 0.04 dB better than Balanced. The finer search mostly helps synthetic scenes.
- **The background load is this same shader**, so making it faster lightened the load, and Performance read 7% slower than before. With 6 or 8 rounds it reads faster. Default raised from 4 to 6.
- On the smooth pattern the Quality warp went from 0.32 to 0.37 ms because the flow differs there. No such change on game frames.
- `test_diagnostics_and_viewport` failed in about 1 of 5 runs, before this change too. A session can leave a WM_QUIT behind, which ended the next session on the same thread with 0 frames. The app uses a new thread per session, so users never saw it. Now cleared after every session: 16 of 16 passed.

### 2026-12-24: what NVIDIA flow costs the game

- On game frames 95% of the NVOFA pass is the flow unit; the midpoint resolve takes about 0.15 ms.
- Settings on 11 clips (whole frame / HUD dB, cycle time): medium with temporal hints, as now, 28.59 / 28.45, 3.7-4.1 ms; no hints 28.25 / 28.31, 3.2-3.4; fast level 28.37 / 28.31, 2.7-2.9; forward only 28.05 / 28.32, 2.6-2.8. Every saving costs quality.
- **Cycle time was the wrong yardstick.** The flow unit is separate from the shader cores. New `--game-load`: a second device runs a heavy shader flat out, and the tool compares its frame rate with and without frame generation, in alternating 1 s windows.
- Cost per game frame at 1440p, 60 to 144 FPS, three scenes (ms, +/- 0.1): NVOFA Quality 1.48 / 2.18 / 2.20, shader Quality 3.25 / 3.34 / 3.19, Balanced 2.89 / 2.95 / 3.24, Performance 1.51 / 1.48 / 1.45. NVOFA Balanced (fast level) 1.94 / 2.27: no cheaper than Quality for the game. **Settings left as they are.**
- Shader modes cost the game about 1.2 ms more than their pass times add up to (Performance 0.6). Cause unknown.
- It is a stand-in, not a game. The stand-in has to keep the GPU at 100%: with 3 short frames queued it left gaps and "costs" came out negative; with 10 the load read 97-100%.
- `--timing-frames` now plays up to 12 consecutive frames. With 3, every third step jumped back, which made NVOFA read 4.1 instead of 3.8 ms and shader Quality 2.25 instead of 2.1.

### 2026-12-24: where the shader modes' extra cost goes

Shader Quality at 1440p on the RTX 2080, in ms.

- **Our timer misses nothing.** Timed with a stopwatch over 300-400 passes in a row: analysis 1.18-1.30, warp 0.40, cycle 2.10-2.13, the same as the pass timers.
- **No fixed switching cost.** Cost to the game: one analysis alone 1.47, two 2.56, four 6.12. One analysis plus 1, 3 or 8 generated frames 2.33, 3.76, 6.69. So analysis costs about 1.2 times its pass time, and each generated frame 0.65-0.86 against 0.41 on our timer. The extra appears only when sharing the GPU. Why is not known.
- Not the clock: 1964 MHz with and without frame generation, 186 and 191 W.
- The stand-in game reads a known 1.06 ms memory-heavy workload as 1.14. A stand-in with only arithmetic reads 1.6-1.9 times too high, so it was not used.
- **Repeats scatter more than the +/- printed.** Same scene, separate runs: NVOFA 1.51-2.51, shader Quality 3.05-3.82. The first run on a cool GPU reads lowest, so there is now a 3 s warm-up. The earlier "+/- 0.1" was only the scatter within one run.
- New figures, three scenes, mean: NVOFA 2.3, Quality 3.6, Balanced 3.2, Performance 1.4. The order of the modes was the same every time.
- `--game-load` also prints how long until the generated frames are ready with the GPU full: median 7.8, 7.1, 6.4, 3.1 (P99 12.0, 12.5, 11.6, 4.7).
- **Polling lied.** Asking the driver in a loop whether the work was done always answered 15.5 ms, which is one tick of the Windows clock. A fence that wakes the thread gives 5-8.
- **GPU priority does not help.** Raising the thread priority to 7 or the process class to high was accepted but changed nothing: ready after 4.9 and 5.2 at normal, 5.0 and 5.2 at high. The next level needs administrator rights.
- **`test_diagnostics_and_viewport` was still flaky on the desktop.** The WM_QUIT fix was a real but separate bug. The driver-reset part had a 2.6 s limit, of which 1.78 s are gone before the rebuild starts, so a small hiccup failed it: 3 of 9 full runs. With 4 s, 2 of 35.
- The 2 left are a different problem: too few captured frames, once none in 4 s. The window draws 201-206 frames every time while Windows hands over 112-145, also when the test runs on its own (33 runs, no failure, same gaps). The display was asleep, which might explain it. **Open: repeat with the display on.**
- Sessions ending on their time limit sometimes counted one pause too many. Fixed.

### 2026-12-24: cheaper warp

Warp pass at 1440p, three game scenes, RTX 2080, ms per generated frame.

- What each part costs in shader Quality (0.41 in all): choosing between neighbouring motion vectors 0.126, five-read sharp sampling 0.08, fade 0.03, HUD checks 0.01.
- **Two changes.** The choice compares only the two most different corner vectors, at 3 points instead of 5. And the work groups are 8x8 pixels instead of 16x16 (Windows only, same picture).
- Quality 0.408 -> 0.321, Balanced 0.442 -> 0.333, NVOFA 0.361 -> 0.301, Performance unchanged at 0.168. The groups give 0.015-0.03 of that. Full cycle: Quality 2.08 -> 1.90, Balanced 1.82 -> 1.59, NVOFA 3.84 -> 3.68.
- Scores, 11 clips (whole frame / HUD dB): Quality 27.187 / 27.844 -> 27.184 / 27.838, Balanced 27.146 / 27.814 -> 27.139 / 27.802, NVOFA 28.589 / 28.448 -> 28.584 / 28.442. Scenes within 0.03 dB, object edges within 0.07.
- **Cost to the game, old and new alternating, 3 pairs on one scene:** Quality 3.63 -> 3.21, Balanced 3.29 -> 2.82, NVOFA 2.55 -> 2.35. All 9 pairs improved. Compare only alternating runs: figures drift up by 0.5 or more as the GPU warms, so today's 3-scene means (Quality 3.59, Balanced 2.98, NVOFA 2.44) hardly differ from the last entry.
- Dropping the vector choice altogether: 0.285, only 0.02 dB on clips, but up to 0.4 dB at object edges. Kept.
- **`--eval-step N`** keeps every Nth recorded frame and rebuilds all between. The usual test only sees the exact midpoint; step 3 sees 1/3 and 2/3.
- It caught one thing at once. Sharp sampling only for the frame with at least 35% weight saves 0.03, looks identical at the midpoint, and gains 0.007 dB at 1/3 and 2/3, but sharpness falls from 0.989 to 0.974. Not taken.

### 2026-12-24: cheaper shader motion search

Flow pass at 1440p, three game scenes, RTX 2080, ms.

- **Quality 0.794 -> 0.552.** At the finest level: 4 instead of 8 directions in the whole-texel search, no quarter-texel step (the parabola now spans 0.25 texel instead of 0.125), and an early stop where a candidate already matches almost perfectly.
- **Balanced 0.474 -> 0.404** with 4 directions. **Performance 0.207 -> 0.189**, same picture: only the 8x8 work groups, which give all modes 3-9%.
- 11 clips (whole frame / HUD dB): Quality 27.184 / 27.838 -> 27.170 / 27.835, Balanced 27.139 / 27.802 -> 27.136 / 27.803. With `--eval-step 3`, so 1.5 times the motion, both lose 0.01 on 7 clips: the narrower search does not break down there.
- Synthetic scenes, Quality: mean -0.07 dB, worst -0.20. Object edges no worse.
- **Cost to the game, old and new alternating, 3 pairs on one scene:** Quality 3.00 -> 2.70, better in every pair. Balanced 2.68 -> 2.67: no change we can measure, though its pass is 0.07 ms faster.
- One at a time (time / 7 clips): 4 directions -0.09 ms / -0.008 dB, no quarter step -0.09 / -0.002, early stop -0.05 / 0.000. Not taken: 9 points instead of 17 in the rough stages, another 0.05-0.1 ms, but one scene lost 0.5 dB and another gained 0.9.
- Quality is now only 0.03 dB ahead of Balanced on the clips and about level on the scenes, for 0.15 ms more. Worth asking whether both are needed.
- `test_diagnostics_and_viewport`: 3 of 41 full runs so far, again with too few captured frames and the display asleep.

### 2026-12-24: blending whole areas instead of leaving shards

The most visible fault in fast fights: where the motion of a whole area is noise, each pixel decided for itself whether to move or fade, and the picture broke into hard-edged shards.

- **Fix.** Two small passes score the motion in 16x16 px cells and average over 5x5 cells. Where an area fails, the warp mixes both frames there. A cell is bad if the frames still differ after moving and moving did not clearly help, or if three or more motions meet at one point (a clean edge between two objects has only two).
- **New score, `torn_pct` in `--eval-csv`:** share of 8x8 blocks with far more edges than the real frame has within 16 px. PSNR hardly notices shards.
- 11 clips, before -> after:

| Mode | Torn blocks % | Whole frame dB | HUD dB | SSIM | Bad pixels % | Sharpness |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| NVOFA | 0.603 -> 0.305 | 28.584 -> 28.610 | 28.442 -> 28.611 | 0.832 -> 0.839 | 10.4 -> 10.9 | 1.03 -> 0.98 |
| Quality | 0.500 -> 0.334 | 27.170 -> 27.331 | 27.835 -> 28.188 | 0.824 -> 0.829 | 11.5 -> 12.5 | 0.99 -> 0.93 |
| Balanced | 0.497 -> 0.344 | 27.136 -> 27.272 | 27.803 -> 28.141 | 0.824 -> 0.829 | 11.4 -> 12.6 | 0.99 -> 0.93 |
| Performance | 0.409 -> 0.298 | 26.741 -> 26.886 | 25.795 -> 26.298 | 0.820 -> 0.825 | 11.9 -> 12.4 | 0.93 -> 0.89 |

- Pass time +0.01 ms per real frame on the RTX 2080 at 1440p. Object edges unchanged, synthetic scenes the same or up to 0.16 dB better in all modes.
- Cost to the game, old and new alternating, 3 pairs on one combat scene: NVOFA +0.05, +0.04, -0.12 (nothing measurable), Quality +0.13, +0.12, +0.05. The new version always ran second and figures drift up with heat, so 0.1 is an upper estimate.
- By eye, on the worst frames: heads, wings, map labels and effects are recognisable again, as soft double images. **It hides the failure, it does not find the right motion.**
- The price: some lines that were moved correctly inside a failing area are now doubled. Frames more than 0.2 dB better / worse, of 221: NVOFA 34 / 15, Quality 84 / 9. With shader flow, torn blocks rose in up to 3 of 11 clips (at most +0.18, the dark combat clip).
- Tried on the way (NVOFA, 7 clips, torn 0.559 before): mismatch alone 0.37-0.42; a lower mismatch limit 0.300, but the whole frame loses 0.14 dB; counting several motions from 4 px instead of 8, 0.287 and also 0.15 dB lost. Per-pixel sampling of the neighbourhood left dot patterns, the cells don't.

### 2026-12-24: moving the mix along with its surroundings

**Can a better search fix the failing areas? No.** 30 frame triplets from 5 action clips, quarter size, every shift up to +-384 px tried for blocks of 64 px, 2897 blocks where our output is below 22 dB:

| | dB in the failing blocks |
| :--- | :--- |
| Our output | 17.40 |
| Both frames mixed in place | 17.07 |
| Best match between the two outer frames | 15.85 |
| Best shift chosen by looking at the hidden frame | 20.96 |

The best match is a lookalike, not the same thing. The last row is an upper limit nobody can reach without the answer.

**The test exaggerates the fault.** It hides every second frame, so motion is twice what a player sees. Share of the screen that counts as failing, 11 clips: NVOFA 12.4% in the test, 5.7% at the real distance; shader Quality 25.4% and 11.9%. Spell effects stay at 13-23% with NVOFA. Shader flow fails twice as often as NVOFA, so part of its failures do have a findable motion.

**What does help:** in a failing area, mix the frames after moving both along with the surroundings (a mean of the trusted vectors within about 200 px that drops outliers), where that lines them up better than leaving them in place. The camera's motion is then right and only the object itself is doubled.

11 clips, before (whole-area mix in place) -> after:

| Mode | Torn blocks % | Whole frame dB | HUD dB | SSIM | Bad pixels % | Sharpness |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| NVOFA | 0.305 -> 0.265 | 28.610 -> 28.720 | 28.611 -> 28.604 | 0.839 -> 0.840 | 10.9 -> 10.6 | 0.98 -> 0.97 |
| Quality | 0.334 -> 0.248 | 27.331 -> 27.508 | 28.188 -> 28.222 | 0.829 -> 0.834 | 12.5 -> 12.0 | 0.93 -> 0.92 |
| Balanced | 0.344 -> 0.253 | 27.272 -> 27.449 | 28.141 -> 28.175 | 0.829 -> 0.833 | 12.6 -> 12.0 | 0.93 -> 0.91 |
| Performance | 0.298 -> 0.234 | 26.886 -> 26.996 | 26.298 -> 26.323 | 0.825 -> 0.828 | 12.4 -> 12.1 | 0.89 -> 0.88 |

- Frames more than 0.2 dB better / worse, of 221: NVOFA 25 / 2, Quality 51 / 2. Best single frame +3 dB (a map being dragged).
- By eye: map labels, floor lines and circles that were doubled are single again. The worst loss by score also looks cleaner, it is only offset in time.
- Object edges and synthetic scenes unchanged.
- Limit for "lines them up better", moved / still difference: 0.85, 0.95, 1.05, 1.2, 1.5 tried. Whole frame flat from 1.05 on, HUD falls beyond it (NVOFA 26.68, 26.59, 26.38 on 7 clips). 1.05 taken. A lower limit for what counts as failing was no better.
- **HUD the mask misses** was dragged along at first (a broken health bar, green flecks). A pixel that is the same in both frames now stays put, which gives back 0.03 dB of HUD score. A few flecks next to the bar remain. Also ignoring such pixels where the mix samples from added nothing.
- Pass time per real frame +0.03-0.04 ms, each generated frame +0.01-0.02. Cost to the game, 3 pairs with changing order on one combat scene, measured just before the last HUD change: NVOFA +0.05, +0.25, +0.16, Quality +0.10, -0.08, +0.42, so about 0.15 in both.

## 2026-12-24: automatic updates and 0.3.0

- The updater could already check, download, verify and install. New: a daily background check and an unattended install (Windows, both opt-in, since SECURITY.md promises no network use without it).
- The helper script stops every OpenFrameGen program, so the automatic path waits for command-line runs as well as sessions. It asks again right before starting the installer, because a session may start during the download.
- A version is tried once automatically (`last_auto_update_version`); otherwise a failing update would restart the app forever.
- Tried on the RTX 2080 desktop: a build calling itself 0.2.2 found the published release in the background; the real script turned that install into 0.3.0 and reopened it in the tray; with one shader file locked it put 0.2.2 back and reopened that. Not tried: the download and the Inno installer path as one unattended run, which needs a release newer than the installed one.
- The CI machine starts tests from PowerShell 7, and Windows PowerShell 5.1 inherits its module path. `Expand-Archive` then comes from the wrong version and fails. The script unpacks with .NET now.
- `PrintWindow` with the display off leaves out random child controls. Compare with the old build before blaming a layout.

## 2026-12-24: wider coarse search for the shader flow

Shader flow failed on twice as much of the screen as NVIDIA flow. Cause: its reach. The 1/16 level looked +-2 texels (40 px) and compared 3x3 patches; a quick camera turn moves 100 px and more between the frames of our test.

RTX 2080, `Quality`, 7 action clips, mean dB (whole frame / worst synthetic scene, the repeating grid):

| Variant at 1/16 | Clips | Grid |
| :--- | :--- | :--- |
| Before: 3x3 patch, +-2 | 26.329 | 30.41 |
| 3x3, +-4 / +-6 | 26.389 / 26.313 | 21.04 / 20.81 |
| 17-point patch, +-2 | 26.425 | 33.92 |
| 17-point, +-4 / +-6 | 26.715 / 26.721 | 21.46 / 20.91 |
| +-6, far match needs 0.7 of the near cost | 26.812 | 21.19 |
| The same, and at least 0.8 lower (sum over 17 points) | 26.725 | 33.91 |
| Plus four vectors from three texels away at the 1/8 level | 26.751 | 33.95 |
| Plus a sparse 9-point patch for the first look, skipped where it cannot win (**taken**) | 26.792 | 33.95 |
| Every other far position only | 26.803 | 27.25 |
| +-8 | 26.838 | 23.98 |

- The minimum gain matters: at 1/16 the grid has nearly no contrast, so "30% better" is noise there.
- No gain: removing the patch mean, against flashes and fog (26.13-26.28); a vector median of the coarse neighbours as the smoothness target (0.00).
- All 11 clips, before -> after: `Quality` 27.508 -> 27.964 dB, HUD 28.222 -> 28.247, bad pixels 11.95 -> 11.06%, torn 0.248 -> 0.233%. `Balanced` 27.449 -> 27.894. `Performance` 26.996 -> 27.420, but HUD 26.323 -> 26.083. NVOFA is at 28.720.
- `Quality` frames more than 0.2 dB better / worse, of 221: 70 / 14.
- By eye the gain is far larger than the numbers. Even the worst frames by score look much better: sharp but slightly off in time costs more dB than a double image.
- Flow pass +0.12-0.15 ms per real frame on game frames (first version +0.30). Cost to the game, old / new / new / old: `Quality` 2.19 / 2.71 / 2.90 / 2.82, `Performance` 1.39 / 1.50 / 1.74 / 1.56.
- New weak spot: HUD icons that the mask misses lose pixels to scenery that now moves correctly.

## 2026-12-24: keeping HUD icons whole

The mask marks HUD edges and grows them by 2 px, so the inside of a larger icon is not covered. It used to hide behind wrong motion; with correct motion the scenery is drawn through it.

Rule in the warp: keep a pixel whose change between the frames is under 15% (fading out by 35%) of what the warp wants to change, if the mask is found in 3 of 4 directions within 30 px.

RTX 2080, 7 action clips, `Quality`, whole frame / HUD dB:

| Variant | Shader flow | NVOFA |
| :--- | :--- | :--- |
| Before | 26.792 / 26.573 | 27.474 / 26.712 |
| Keep every unchanged pixel, no surroundings test | 26.595 / 26.582 | 27.139 / 26.700 |
| Unchanged = under 0.02 | 26.799 / 26.602 | 27.481 / 26.730 |
| Unchanged = relative (**taken**, acting above 0.08) | 26.801 / 26.618 | 27.487 / 26.753 |
| Relative, 5 steps up to 22 px | 26.801 / 26.613 | 27.486 / 26.750, small bites remain |

- The surroundings test is needed: sky does not change either while a pillar crosses it between the frames.
- A fixed limit misses slightly see-through icons, which change a little with the scene.
- 11 clips, HUD: `Quality` 28.247 -> 28.293, `Balanced` 28.215 -> 28.254, `Performance` 26.083 -> 26.256, NVOFA 28.604 -> 28.636.
- Warp +0.03-0.04 ms per generated frame. Two thirds of that is reading the two frames once more. Splitting the test into nested branches made it slower (+0.07-0.09).
- Left: a few dots beside labels, and one frame of a scrolling menu lost 0.37 dB (35.8 -> 35.4).

## 2026-12-24: ghost copies of icons

Beside a key cap there were shifted copies of it. Coloring pixels by code path showed that they come from the fallback that moves both frames along with their surroundings, not from the normal warp. Its HUD check used the mask, which has edges only, with a 2% floor that let a lone HUD sample through at full strength.

Now a sample that stands still (under 0.03) and has HUD on three sides is dropped, and the fallback returns to the plain mix as samples are lost.

- 11 clips, whole frame / HUD: `Quality` 27.967 / 28.293 -> 27.969 / 28.305, `Balanced` 27.894 / 28.254 -> 27.896 / 28.266, `Performance` 27.439 / 26.256 -> 27.439 / 26.263, NVOFA 28.727 / 28.636 -> 28.730 / 28.650. No frame moved by more than 0.2 dB in `Quality` or NVOFA.
- Warp +0.00-0.02 ms, within the scatter.
- Not worth it: the same test in the normal warp (+0.03-0.05 ms, nothing visible), and filling icons in the mask pass (+0.2 ms per game frame in `Quality`, slightly lower HUD score).
- Cost to a GPU-limited game, mean of three scenes: NVOFA 1.9 ms, `Quality` 3.2, `Balanced` 3.2, `Performance` 2.0. Measured before the ghost fix.

## 2026-12-24: scoring frames and repeating the last one

Question: can a fast score tell when a generated frame is worse than none? The mean of the motion regions (already computed for the fallback) works: rank correlation with torn blocks 0.91-0.92 in NVOFA, `Quality` and `Performance`, 221 frames from 11 clips. With the share of badly wrong pixels 0.67-0.78.

By distance to the real frame a repeat is almost never better: the generated frame is ahead by 2.8-3.5 dB on average and behind in 10-12 of 221 frames. But that measure punishes a repeat for being late and says little about how tearing looks, so it is a matter of taste: a setting, off by default.

Score = 100 * (1 - mean region), going back to generated frames needs 5 points more. Going back after one good frame, repeated frames / torn blocks left / switches per 100 real frames:

| Minimum | NVOFA | `Quality` | `Performance` |
| :--- | :--- | :--- | :--- |
| 40 | 1% / 94% / 2 | 9% / 61% / 10 | 2% / 84% / 3 |
| 50 | 3% / 85% / 4 | 14% / 49% / 13 | 3% / 82% / 4 |
| 60 | 9% / 68% / 8 | 22% / 33% / 15 | 6% / 69% / 10 |
| 70 | 16% / 53% / 10 | 32% / 20% / 14 | 16% / 44% / 14 |
| 80 | 25% / 37% / 14 | 41% / 12% / 12 | 29% / 20% / 14 |

- The same number means different things per engine. A common scale would be friendlier.
- The table is for a first rule that went back after one good frame. It left 2-3 single-frame flips per 100 frames, the worst kind of stutter. Going back only after two good frames in a row (**taken**) leaves 0-0.5 and removes more tearing: NVOFA at 60 repeats 13% and removes 43%, `Quality` at 40 13% / 44%, `Performance` at 60 11% / 35%. A wider gap (10 or 15 points) or a fixed hold of 4-6 frames did not do better for the same share of repeats.
- Repeats land in the fight clips almost only; scrolling, fast pans and running stay at 0% up to 70.
- Cost about 0.01 ms per real frame. The decision stays on the GPU; the score shown in the app is read back a frame or two late.
- The built-in test scenes score about 98, so they cannot show the effect. A torn test scene would help.

## 2026-12-25: filling gaps in the HUD mask (not taken)

Faded labels and bars are see-through and the mask catches them in patches, so neighbouring pixels alternate between staying put and moving. Tried in the warp: treat a pixel as HUD where the mask is dense around it (16 samples within 10 x 7 or 16 x 10 px, three thresholds).

- 7 clips, best variant: `Quality` HUD 26.632 -> 26.664, NVOFA 26.772 -> 26.784, whole frame and tearing unchanged.
- Synthetic scene 2 loses 3.3-4.5 dB HUD, because scenery between HUD parts is frozen too.
- By eye portraits are a little fuller; labels and the torn scenery around them look the same. What is left there is wrong motion beside the HUD, not the mask.

## 2026-12-25: last frame's motion as search candidates

`flow_final_` still holds the last frame's motion while the pyramid search runs, so it can be bound as an extra input at no memory cost. Candidates: the last motion at a place, and the last motion where its content came from. 7 clips, change in whole-frame dB, `Quality` / `Performance`:

| Variant | Change |
| :--- | :--- |
| At `1/8` only | -0.14 / - |
| At `1/16` only | +0.07 / +0.06 |
| At both | -0.09 / - |
| `1/16`, also 48 px around, half-texel refinement | +0.10 / +0.16, but one frame loses 1.9 dB |
| Same, must beat the search by 10% and 0.15 (**taken**) | +0.10 / +0.07, no frame loses more than 0.4 |
| Same, 20% and 0.30 | +0.05 / +0.03 |

- Without a margin a wrong vector that matches by chance keeps itself alive from frame to frame (underwater clip).
- 11 clips: `Quality` 27.969 -> 28.067, HUD 28.305 -> 28.362; `Balanced` 27.896 -> 27.999, HUD 28.266 -> 28.323; `Performance` 27.439 -> 27.544, HUD 26.263 -> 26.311. Torn blocks down 1-2%.
- About a third of the gain is one frame of fast scrolling text (+7 dB, readable instead of doubled). In `Quality` 7 of 221 frames gain more than 0.3 dB and 6 lose more than 0.3, the worst 0.8. By eye the losers look the same.
- The clips are tested at half their frame rate, so in real use the last motion should fit better than here.
- Flow pass +0.02-0.03 ms per real frame.

## 2026-12-25: a motion search that ignores HUD (not taken)

HUD pixels stand still and could pull the motion of the scenery beside them towards zero. Tried: leave out pixels under the last frame's HUD mask when building the pyramid, store the HUD share of each texel, and weight the patch differences with it.

- `Quality`, 7 clips: 26.904 -> 26.919 dB, HUD 26.648 -> 26.666, no frame changes by more than 0.3 dB. Without the weights nothing changes, and the synthetic HUD scenes lose up to 11 dB.
- By eye the same beside names and bars. Flow pass +0.23 ms in `Quality`, +0.12 in `Performance`, nearly all from the four-channel pyramid.
- Names and bars look fine at normal speed. They break up only in extreme turns, where the scenery beside them has no usable motion either, with NVIDIA flow as well. So this is the general limit of fast motion, not a HUD problem.

## 2026-12-25: what the quality gains cost, and a faster coarse search

Alternating v0.3.0 and the current build (`--game-load`, one clip, three rounds): `Quality` +0.52 to +0.68 ms per game frame, `Performance` +0.47 to +0.63. The pass times rise by only about 0.2 ms.

Old parts put back one at a time (`Performance`, mirrored order, each about +/-0.1): old search -0.4 ms, old compositing -0.2 ms.

The coarsest level has few pixels, each trying up to 144 positions in turn and waiting for memory every time. Most of the GPU idles meanwhile, and the game can't use it. Unrolling the inner loops puts many texture reads in flight at once:

- Flow pass `Quality` 0.68 -> 0.63 ms, `Performance` 0.31 -> 0.27 ms. No difference on any of 221 frames.
- Cost to the game about -0.05 to -0.1 ms, within the scatter. So waiting explains only part of the 0.4 ms.

Not taken:

- Every second position in the wide search, then refine: another -0.03 ms at best, but fast synthetic scenes fall from 33 to 26 dB.
- No wide search at all, last frame's motion only: -0.05 ms, but single frames lose up to 2.5 dB.
- Last frame's motion before the wide search: +0.04 dB on 7 clips, but on all 11 `Performance` loses 0.09 dB in the HUD and 0.2 dB on a menu clip. **Check on all clips before believing a gain this small.**

## 2026-12-25: finer search levels, and motion beyond 96 px

**Unrolling the finer levels** (`1/8`, `1/4`) like the coarsest one: no gain, -1% to +8% flow time. They have enough pixels to keep the GPU busy.

**The worst frames** (20 of them hold a third of all torn blocks) turned out to be double images of the whole screen: 250-350 px of motion per frame, against a reach of 96 px. Fix: a `1/32` level with a search of +/-12 x +/-8 texels, offered to `1/16` as extra candidates. `Quality`, 11 clips, baseline 28.067:

| Variant | Image | Note |
| :--- | :--- | :--- |
| Must be clearly better, no vote | lower (7 clips: -0.12) | Many false matches; two test scenes lose 10 dB |
| 9 of 25 blocks agree | 28.091 | One test scene still fails |
| 14 of 25 | 28.175 | 17 frames worse by over 0.3 dB |
| 19 of 25 (**taken**) | 28.176 | 7 worse, 11 better, best +3.0 |

Making it cheap (flow time `Quality` / `Performance`, 0.63 / 0.27 without it):

| Variant | Flow ms | Image |
| :--- | :--- | :--- |
| 17-point patch, +/-12 x +/-12 | 0.99 / 0.64 | 28.176 |
| 9-point patch | 0.83 / 0.47 | 28.177 |
| and +/-8 vertically, near search first (**taken**) | 0.74 / 0.37 | 28.171 |
| near search counts as good up to 0.8 instead of 0.5 | 0.72 / 0.36 | 28.152, the best frame loses 1.5 dB again |
| every second block only | 0.75 / 0.40 | 28.134 |

- Final, all presets: `Quality` 28.171, `Balanced` 28.106, `Performance` 27.670; HUD -0.01 / -0.01 / -0.05.
- Cost to the game against main, alternating: +0.2 to +0.3 ms. That puts `Quality` at about 3.8 ms on a warm GPU, further above the 3 ms goal.
- **The score hides most of this gain.** The two frames that lose most (-0.9 dB) look far better: a sharp picture a few pixels off scores below a see-through double. Look at the pictures.
- New test: 200 px per frame on a random texture. Exact with the wide search, 17 dB without.
- fxc gives up on 25 unrolled candidates (over 100 s). Blocks of 5 compile fine.
- Still doubled: small fast objects (creatures, people walking past), since the vote only trusts large areas.

## 2026-12-25: very fast turns with NVIDIA flow, and a cheaper wide search

NVIDIA flow follows most fast turns by itself. At about 260 px per frame (map pan) it breaks into three overlapping copies; in the synthetic test 320 px gives 16 dB. Fix: run the `1/32` search after the hardware, refine at `1/8` and `1/4`, and overwrite only where that fits clearly better.

- 11 clips: 28.730 -> 28.741 dB, HUD 28.650 -> 28.655, torn 0.263 -> 0.258. One of 221 frames gains clearly (+1.4 dB, broken to readable), none loses more than 0.1.
- Also for motion under 64 px: not taken, a synthetic scene lost 3.6 dB.

**Where the time went:** the extra passes cost next to nothing by themselves, the search does. 3600 texels with 425 candidates each, one after another, is the same waiting problem as at `1/16`. Now one thread group per texel: 64 threads share the candidates and keep the best with `InterlockedMin`.

- Added flow time in `Quality` 0.07-0.10 -> 0.05-0.06 ms, identical picture on all clips.
- Skipping texels where the hardware's motion fits (cost under 0.7): added flow time with NVIDIA about 0.1 -> 0.06 ms, same quality. With 1.2 the map pan loses 1.0 dB.
- Skipping where the last frame's motion fits, for the shader modes: no time saved, -0.03 dB. Not taken.
- Cost to the game, alternating with the build before the wide search: NVIDIA +0.17 ms.

## 2026-12-25: ghost copies of bars and numbers

Seen in fast motion next to the lower screen edge: a health bar and its number appear a second time in the scenery. Near the edge one of the two samples lies outside the frame, and the step that prefers the sample clear of HUD needs both.

Fix in the warp:

- If only one sample is on screen, drop it when it comes from still HUD: the pixel does not change between the frames (under 0.03) and a HUD edge lies up to 16 px above or below. One edge has to do, since the mask often holds only one edge of a bar. The same check replaces the four-sided one in the mixed areas.
- If nothing but HUD is left, show the plain mix of both frames.

| 11 clips, image / HUD | Before | After |
| :--- | :--- | :--- |
| `NVOFA` | 28.741 / 28.655 | 28.744 / 28.656 |
| `Quality` | 28.171 / 28.355 | 28.173 / 28.365 |
| `Balanced` | 28.106 / 28.318 | 28.108 / 28.328 |
| `Performance` | 27.670 / 26.262 | 27.672 / 26.276 |

- **The scores hardly move**, as the ghosts are small and rare. The gain is in the pictures: with NVIDIA flow the number's copy is gone and the green zigzag reduced to a pale outline, with the shader search a few green flecks stay.
- Warp time +0.007 to +0.012 ms. The four-sided check did the same job for +0.015 to +0.03 ms.
- New test with a bar near the edge (`Performance`): 111 copied pixels before, 44 after. `Quality` barely differs there (47 and 38), so it is not tested.

Not taken:

- Requiring HUD edges on both sides: no better, up to +0.06 ms, and a test scene loses 2.4 dB in the HUD.
- The same check for pulsing or see-through icons when both samples are on screen: no visible change, +0.015 to +0.05 ms.
- Keeping everything between two HUD edges in place, so that bars stay whole: HUD +0.14 dB in `Performance`, but -0.02 to -0.03 dB in the picture elsewhere and up to -1.8 dB on single frames, with no visible gain in the crops. The holes in solid bars remain open.

## 2026-12-25: what is left to fix, measured

**Where hidden frames really sit.** Matching each hidden frame against both neighbours gives its position between them. It clusters at 1/3, 1/2 and 2/3 (plus repeats at 0 and 1, which the scores already skip). Instead of the best of three phases, take the phase that belongs to the measured position. That leaves 180 frames, 82 of them true middles.

| True position, dB | v0.3.0 | #15 | Now |
| :--- | :--- | :--- | :--- |
| `NVOFA` | 28.286 | 28.298 | 28.309 |
| `Quality` | 26.574 | 27.232 | 27.538 |
| `Performance` | 26.212 | 26.862 | 27.223 |

Earlier decisions stand: the wide search and last-frame motion still gain, protecting whole bars still loses. **The default NVIDIA mode has hardly improved since 0.3.0.**

**What the bad blocks are** (NVIDIA mode, 76 true middles, 32x32 px blocks off by more than 8/255, share of their error):

| Share | Kind |
| :--- | :--- |
| 26% | Right picture, up to 24 px out of place. Hardly visible |
| 4% | One straight motion fits both frames: a better search could fix it |
| 35% | Found in one of the two frames only (covered or uncovered, turning, effects) |
| 28% | Found in neither (effects, large changes) |
| 7% | Flat, cannot tell |

So a better motion search has little left to give in the average. The 4% are clearly visible though: a pillar, a person near the camera and parts of a map come out as see-through doubles.

**Why they double.** Halfway, a narrow object has left its old place and not reached its new one, so the scenery behind it fits both frames perfectly there. The match error cannot tell the two apart, and the slower motion wins the tie.

Tried in NVIDIA mode, none taken:

- Fewer votes for the wide search repair (12, 6 or 3 of 25 instead of 19): almost no change in the pictures. It searches at the halfway position too, so it runs into the same tie.
- Let the object that covers the other win the tie, judged by where the hardware sees the scenery vanish: no change. For these objects the forward and backward motion disagree, so the object's motion is never offered.
- Also offer motion found in one direction only if the picture confirms it: no visible gain, and a test scene loses 2.7 dB.

**Searching from the frames instead of from the halfway position** (simulated on the 76 true middles at 1/4 size, no shader written): look for each block of the frame before in the frame after and the other way round, keep what agrees, carry it to the halfway position, and put objects in front that are narrower than their own shift.

| Version | Mean gain | Area replaced |
| :--- | :--- | :--- |
| 40 px patches, only forward/backward agreement | -0.42 dB | 2.95% |
| and only where the object is missing from our picture | -0.39 dB | 0.88% |
| and 12 of 49 neighbours agree, clearly missing | -0.06 dB | 0.12% |
| looser match, 20 of 49 neighbours | -0.01 dB | 0.06% |
| 72 px patches, 12 of 49 neighbours | -0.00 dB | 0.05% |
| 72 px patches, looser match, 20 of 49 neighbours | +0.004 dB | 0.04% |
| the same, three times better than standing still | +0.002 dB | 0.02% |

The first version does put the pillar in the right place, but only in pieces, and wrong pieces turn up elsewhere. The strict ones leave the pillar and the person doubled. Not built.

**Matching patches has reached its limit here.** What is left needs an idea of what belongs to one object, which is what a small trained network could add, or a different choice for places that cannot be matched: a see-through mix of both frames (now) or one sharp frame that does not move.

## 2026-12-25: a small network that corrects NVIDIA's motion

Prototype outside the app (`tools/neural`, JAX). The network sees both real frames at quarter size and returns, for every 4x4 px, where to look in either frame and how to mix the two. It never paints pixels. The final picture is a plain bilinear warp at full size, without any of our HUD handling.

**Data.** One 10-minute recording. Runs of 24 frames, at least 8 s away from the 11 test clips. Each hidden frame's real position between its neighbours is measured as before; only 1/3, 1/2 and 2/3 are used. 4,819 examples, and five whole stretches of 14 s held back for validation with 4 s of space around them.

**Scores.** "Held back" compares with NVIDIA's motion and the same plain warp (31.277 dB). "Test clips" are the 180 frames at their true position, against the full app.

| Network | Billion multiply-adds, 1440p | Held back | Test clips |
| :--- | :--- | :--- | :--- |
| Full app, `NVOFA` / `Quality` | - | - | 28.309 / 27.538 |
| Own motion search, no hardware motion, 1,829 examples | 4.2 | - | 27.426 |
| Corrects hardware motion, plain 3x3 convolutions | 4.3 | 31.590 | 28.451 |
| The same from separable convolutions | 1.2 | 31.512 | 28.354 |

- The large network beats the full app on 9 of 11 clips: 53 frames better by more than 0.3 dB, 15 worse. That is six times what all shader work since v0.3.0 gained in this mode.
- The cheap one keeps three quarters of the gain on held-back footage but only a third on the test clips: 47 frames better, 28 worse. **Not clearly better yet.** It is judged without the app's sharper resampling and HUD handling, so the two still have to be compared on equal terms.
- With 1,829 examples it only memorised them: held-back footage stayed level with the hardware (31.85 against 31.82 dB on an earlier split). 2.5 times the examples plus random colours fixed that. More recordings should help further.
- HUD icons and thin labels break up more than in the app. The HUD mask has to stay on top.
- It has only seen one game.

**What it would cost.** One building block as a D3D11 shader on the RTX 2080, 320x180, weights in a constant buffer unless noted:

| Block | Time |
| :--- | :--- |
| 3x3 convolution, 16 channels | 0.115 ms |
| 3x3 convolution, 24 channels | 0.550 ms |
| 3x3 convolution, 32 channels | 1.65 ms |
| 3x3 convolution, 16 channels, weights written into the shader | 0.043 ms |
| Separable, 32 channels | 0.048 ms |
| Separable, 32 channels, weights written into the shader | 0.037 ms |
| Separable, 48 / 64 channels | 0.103 / 0.233 ms |

Time grows much faster than the work once the weights outgrow the card's constant cache, so plain convolutions are out: about 10 ms for the first network. Separable ones do the same width in 1/35 of the time. By these figures the separable network needs about 1 ms, inside the 1.5 ms the plan allows. `min16float` made things slower.

## 2026-12-26: exact timing for training and scoring

**On equal terms the small network was not ahead.** Test clips, rounded times, same resampling for all:

| | Bilinear | Catmull-Rom, as in the app |
| :--- | :--- | :--- |
| Hardware motion, plain warp | 28.269 | 28.198 |
| Separable network | 28.354 | 28.289 |
| Full app | - | 28.309 |

**The labels were the problem.** Positions rounded to 1/3, 1/2 or 2/3 are typically 0.03 off, in one of ten cases 0.1. At 60 px of motion that is 2 to 6 px, more than any network could gain. `tools/neural/timing.py` now takes the moment at which the hardware's motion explains the whole picture best. `ofg-bench --eval-times` scores the app at given moments.

| Held-back footage | Rounded | Exact |
| :--- | :--- | :--- |
| Hardware motion, plain warp | 30.861 dB | 31.936 dB |
| Gain of the separable network, 5,000 steps | 0.17 dB | 0.32 dB |

- Test clips at exact times: app 29.433, hardware motion with a plain warp 29.421, network 29.513 dB. Against the hardware motion 16 frames are clearly better and 2 worse; against the app it is 41 to 33.
- **Scores at exact times must not be compared with older ones at rounded times.**
- 5,000 steps are enough to compare ideas: the small network gains 0.01 dB after that.
- The hardware's own forward and backward motion as extra input: 32.260 against 32.259 dB, and level on the test clips. Not taken.

**The pictures say no.** In the worst places of the app (a person, a hat, a map in fast motion) the small network breaks objects into fragments where the app shows a calm double image. The large one is smoother but makes them disappear. Neither puts them in the right place. Fast objects that the hardware loses are rare in the training examples, so the network has never learned to doubt the hardware. Next: make such examples on purpose, and score the places where the hardware fails separately, because the average hides them.

## 2026-12-26: teaching the network to search

**Test with known speeds.** Objects of 200 x 280 px are pasted into held-back footage and move by a known distance. Either the hardware's motion is right for them, or it misses them and reports the scenery behind. Counted is the share of the object with the right motion (within 20 %).

| Network (size A unless noted) | 16 px | 40 px | 80 px | 140 px | 200 px | Test clips | Torn blocks |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| Fast objects in the training pictures | 1 % | 1 % | 0 % | 0 % | 0 % | 29.498 dB | 0.240 % |
| The same, twice the size (C) | 1 % | 1 % | 0 % | 0 % | 0 % | 29.513 dB | 0.236 % |
| Own answer kept apart from the hardware's | 1 % | 1 % | 0 % | 0 % | 0 % | 29.479 dB | 0.276 % |
| Motion taught, as part of the final result only | 1 % | 1 % | 0 % | 0 % | 0 % | 29.493 dB | 0.236 % |
| Motion taught to every part, by distance | 1 % | 1 % | 0 % | 0 % | 0 % | 29.398 dB | 0.282 % |
| Search taught as a choice between places | 13 % | 33 % | 48 % | 25 % | 5 % | 29.138 dB | 0.206 % |
| The same after a second run (`--polish`) | 25 % | 44 % | 55 % | 38 % | 16 % | 29.432 dB | 0.187 % |

For comparison: hardware motion with a plain warp 29.421 dB and 0.433 %, app 29.433 dB and about 0.195 % (from its own score, not exactly the same measure).

**No network before this one ever searched.** The average hid it. Four causes, one behind the other:

1. A picture error gives no direction once the guess is more than a few pixels off. The motion itself has to be taught, wherever warping with it reproduces the middle frame.
2. The matching saw the right place, but at 1.00 against 0.99. The features need zero mean, so that their product is a correlation.
3. The hardware is right nearly everywhere, so the network trusted it to 95 % everywhere. Its own answer then had no influence, learned nothing and was never worth trusting. Own motion, trust and search now get separate lessons, and places where the hardware is wrong count as much as all others together.
4. Taught by distance, the search made all features equal and answered zero, which is right for most of a picture. As a choice between places (cross-entropy) this no longer pays.

**The first run distrusts the hardware too often**, which cost 0.3 dB on the test clips. The second run (few hidden areas, lessons at a tenth) wins that back: 32.288 dB on held-back footage, the best so far, against 31.936 dB for the hardware.

**In the pictures** this is the first network that repairs what the app cannot. On the map in fast motion the icons appear once and in the right place, where the app shows two pale ones. A hat and a person that were in shreds are one object again, though still bent. Fast effects and thin limbs remain broken.

**Not better than the app on average yet:** 42 test frames are clearly better and 49 worse. The scenery is slightly less exact (-0.2 to -0.4 dB in three clips), part of it because the network's score has no HUD mask. Next: longer training and a larger network, now that they have something to learn. After that the shader version and its real cost.

## 2026-12-26: the network in the app

`tools/neural/export.py` writes the network as 34 shaders with the weights as plain numbers, `gpu/neural_flow.cpp` runs them, `ofg-bench --neural` switches them on. Off by default and not in the settings yet.

- **Same result as in training:** offsets differ by 0.005 px (median, in the 1/4-size picture). Only the lowest rows differ, where training pads the picture.
- **Time, 1440p, RTX 2080:** 0.15 ms per real and 1.09 ms per generated frame. In the app 3.39 -> 4.62 ms per cycle at 60 -> 120 fps. With the card full (`--game-load`, two rounds) a game frame costs 1.6 to 1.8 ms more and generated frames are ready about 3 ms later.

The final pass takes the motion from the network and everything about the HUD from the app. 180 test frames at exact times:

| Fallback to a plain mix of both frames | PSNR | Better / worse than the app | Torn blocks |
| :--- | :--- | :--- | :--- |
| Without network | 29.433 dB | - | 0.195 % |
| Network, never | 29.513 dB | 34 / 23 | 0.221 % |
| Network, per pixel | 29.599 dB | 42 / 2 | 0.222 % |
| Network, per 16 px cell, everywhere | 29.553 dB | 40 / 7 | 0.163 % |
| **Network, per 16 px cell, where the hardware's motion is noise** | **29.598 dB** | **41 / 4** | **0.167 %** |

- Every clip gains, 0.01 to 0.39 dB. The network and the app complement each other: alone, both were at 29.43 dB.
- Judging per pixel gave the best score but punched holes into icons. Pixels that the network takes from one frame only do not count as disagreement.
- By eye: no doubled roads and leaf edges in fast motion, calmer effects. Icons on the fast map fade, because the network does not get them quite right and the fallback steps in.

**Twice the size (C, 2.3 billion multiply-adds):** same average on the test clips (29.437 against 29.432 dB without the app), 32.37 against 32.29 dB on held-back footage. It finds more of the missed objects (51 against 38 % at 140 px), and in the pictures the map, the hat and the person are clearly more whole. Probably too slow. Objects are found on the coarse levels, which have few pixels, so the next try is a network that is larger only there.

`test_diagnostics_and_viewport` fails at `TestViewport::start` on the test machine at the moment, with the older build as well (no window can be opened). The other 13 Windows tests pass. Without `--neural` all scores are identical to before.

## 2026-12-26: a deeper network on the coarse levels

**Width is expensive, depth is not.** Times of whole networks as shaders, 1440p, RTX 2080:

| Size | Coarse levels | Billion multiply-adds | Real + generated frame |
| :--- | :--- | :--- | :--- |
| A | up to 64 channels, 14 blocks | 1.2 | 0.15 + 1.07 ms |
| **D** | **up to 64 channels, 20 blocks** | **1.4** | **0.24 + 1.32 ms** |
| C | 48 to 64 channels everywhere | 2.3 | 0.26 + 1.78 ms |
| not kept | up to 96 channels | 1.9 | 0.34 + 2.31 ms |

With 96 channels the shaders get slower than their operation count suggests.

**D finds missed objects as well as C** (32, 51, 64, 50, 20 % at 16, 40, 80, 140, 200 px) and is the best on the test clips without the app's help (29.457 dB).

In the app, by the point where the plain mix of both frames sets in:

| | PSNR | Better / worse than the app | Torn blocks |
| :--- | :--- | :--- | :--- |
| App without network | 29.433 dB | - | 0.195 % |
| A, 0.08 | 29.598 dB | 41 / 4 | 0.167 % |
| D, 0.08 | 29.611 dB | 48 / 10 | 0.174 % |
| **D, 0.12** | **29.622 dB** | **52 / 13** | **0.186 %** |
| D, 0.18 | 29.586 dB | 49 / 13 | 0.203 % |
| D, difference relative to the contrast | 29.590 dB | 40 / 10 | 0.188 % |

- **Time in the app:** 3.38 -> 4.95 ms per cycle. With the card full (two rounds) a game frame costs 2.2 to 2.3 ms more, and generated frames are ready about 4 ms later.
- **By eye:** roads, signs and terrain on the fast map are sharp and in place, a hat and a face are recognisable. Icons on that map fade: where the network is unsure, both frames are mixed in place, and the icon is elsewhere in each of them.
- The fast pan got 0.12 dB worse, all other clips gain.
- `--neural` and `"neural"` in the settings switch it on in the app. `test_nvof_backend` checks that it runs and leaves smooth motion alone (55.8 against 55.9 dB).

## 2026-12-26: training 2.25 times as long, and a check against lost text

**Training is far from finished at 16,000 steps.** Same size D, 20,000 + 16,000 steps instead of 7,000 + 9,000:

| Missed object found, by speed | 16 px | 40 px | 80 px | 140 px | 200 px | 240 px | Held back |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| 16,000 steps | 32 % | 51 % | 64 % | 50 % | 20 % | 11 % | 32.325 dB |
| **36,000 steps** | **48 %** | **64 %** | **72 %** | **64 %** | **53 %** | **46 %** | **32.422 dB** |

**But it got one frame badly wrong:** in a scrolling menu two patches of text landed a line off (-8.4 dB), although the hardware's motion was perfect. There the hardware's motion fits to 0.01 to 0.02 and the network's to 0.1 to 0.3. So `CSNeuralDoubt` now also rates the hardware's motion, and the final pass goes back to it where it fits far better.

| In the app | PSNR | Better / worse than the app | Torn blocks |
| :--- | :--- | :--- | :--- |
| 16,000 steps | 29.622 dB | 52 / 13 | 0.186 % |
| 36,000 steps, no check | 29.567 dB | 72 / 12 | 0.176 % |
| Check everywhere, with neighbouring cells | 29.658 dB | 63 / 6 | 0.183 % |
| **Check only where the hardware's motion is not noise** | **29.680 dB** | **75 / 8** | **0.176 %** |

- **The check everywhere scored well and looked bad:** square holes in the icons on the fast map. Behind a missed object the hardware's motion fits the scenery, so a good fit proves nothing there. The noise areas (`CSMotionRegions`) tell the two cases apart.
- By eye: map icons are single and mostly whole, a hat and a face nearly complete. Every clip gains, 0.03 to 0.52 dB.
- **Time:** 3.39 -> 5.05 ms per cycle, of which the check is 0.08 ms. With the card full a game frame costs 2.2 to 2.3 ms more and generated frames are ready about 4.6 ms later.
- The settings of the final pass were chosen on these 11 clips, so the gain may be slightly flattering. The network has not seen them.

## 2026-12-26: 75,000 steps, the end of this recording

Size D again, 45,000 + 30,000 steps (2.5 hours):

| | 36,000 steps | **75,000 steps** |
| :--- | :--- | :--- |
| Missed object found at 16 / 80 / 140 / 200 / 240 px | 48 / 72 / 64 / 53 / 46 % | **63 / 85 / 82 / 77 / 71 %** |
| Held back | 32.422 dB | **32.524 dB** |
| Test clips, network alone | 29.367 dB | **29.604 dB** |
| Test clips, in the app | 29.680 dB | **29.742 dB** |
| Better / worse than the app | 75 / 8 | **84 / 6** |
| Torn blocks | 0.176 % | **0.154 %** |

- **By eye:** both icons on the fast map whole, a hat, face and shoulders complete, menu text intact.
- **Square edges** showed where the final pass switches back to the hardware's motion. The switch is now interpolated between the 16 px cells. Same scores, round edges.
- **Time:** 3.40 -> 5.04 ms per cycle. With the card full a game frame costs 2.5 to 2.6 ms more and generated frames are ready about 4.8 ms later.
- **Still wrong:** whole-screen effects, and arms and people in fights, which can come out doubled (worst frame -2.0 dB).
- **Why stop here:** the held-back score was flat over the last 10,000 steps (32.540, then 32.524 dB). More of the same recording will not bring much. Next: recordings of other games with one or two of them kept for testing only, a live test, a cheaper network, a third frame as input.

## 2026-12-26: what a second look at the network found

An independent review of the code before merging.

- **The release packages left out the network's shaders.** Only the build folder had them. The scripts copy them now, the installer test checks it, and a network that cannot be loaded no longer stops frame generation.
- **Moments close to a real frame had never been tested.** The training only has 1/3 to 2/3, the test clips are near 1/2, and 60 -> 144 fps needs everything from 0.08 to 0.92. Leaving out five of six frames gives the network minus the app at evenly spaced moments (not the exact times, so only the difference counts):

| | 1/6 | 2/6 | 3/6 | 4/6 | 5/6 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Asked directly | -0.119 dB | +0.034 | +0.034 | +0.042 | -0.083 |
| Asked at 1/3 or 2/3, motion shortened in proportion | -0.052 | +0.034 | +0.034 | +0.042 | -0.046 |

- So the motion is shortened, and below 1/5 and above 4/5 the network is skipped. At 1/4, 1/2 and 3/4 (three of four frames left out) it gains 0.083, 0.075 and -0.027 dB.
- The gain is much smaller than the 0.31 dB of the normal test because the gaps are two and three times as long. **For a 30 fps game expect little.**
- **Cost at higher rates,** full cycle at 60 -> 120 / 144 / 240 fps: 3.41 / 3.80 / 4.15 ms without, 5.12 / 6.05 / 10.76 ms with. Running the network once per real frame would fix that.
- Windows whose size is not a multiple of 8 read the motion up to 7 px off. Fixed. 1080p, 1440p and 4K were not affected.

## 2026-12-26: specks around scrolling text, and a score for small things

**The specks come from the HUD detection, not from the motion.** On the scrolling menu, one frame had 253 specks without the network and 252 with it. Without HUD detection a selection of frames drops from 154 per frame to 38. (The table below counts all frames of the clip, hence 60.) Letters land on the pixels of other letters and look fixed for three frames, and the edge memory still holds the text from before it moved.

**Fix:** a pixel that follows the motion, and whose surroundings follow it too, is no HUD if places nearby in its own colour have changed (`IsScrollingContent`). Measured at the exact frame times, 180 frames:

| | Before | After | After, with the network |
| :--- | :--- | :--- | :--- |
| PSNR, all clips | 29.433 dB | 29.503 dB | 29.823 dB |
| PSNR, scrolling menu | | +0.66 dB | +0.82 dB |
| Specks per frame, scrolling menu | 60 | 37 | 35 |
| Worst change of a clip, HUD score `ui_psnr` | | -0.02 dB | |

- 4 frames clearly better, none worse. Time per cycle: 2.50 -> 2.56 ms in the menu, 3.41 -> 3.49 ms on a run through town, including the memory below.
- **A HUD bar along the motion follows it as well.** A straight line that slides along itself looks the same either way, so the first version let go of still bars in a sideways camera turn. `test_hud_mask` caught it, and only on the RTX 2080, whose motion runs exactly along the line.
- **Crosshairs and scales in a camera turn** broke next, found by the review; no clip shows it, since that game has neither. At the right speed one arm or tick lands on another, and the scenery around moves along. HUD of medium brightness suffered at almost any speed, because its colour matches the scenery by chance. One condition fixed all of this for bright HUD, bars included, and eased it for medium brightness: nearby places in the pixel's own colour must have changed. Around scrolling text paper turns into ink and ink into paper; everything in the colour of a still HUD stays as it is.
- Test for that: eight kinds of still marks (crosshairs, boxes, cross, ticks, digits; five near white, three of medium brightness), 23 speeds, two sceneries, three directions. Counted as broken if more than 0.5% of its pixels are off by more than 30 of 255: none of the 690 near-white cases, before and after; of the 414 medium ones 126 before and 131 after.
- That count hides how much the broken ones get worse. The review swept 10,350 cases per brightness; mean share of broken pixels before and after: near white 0.05 and 0.05%, 75% brightness 1.68 and 1.95%, grey close to the scenery 4.09 and 4.99%. Evenly repeating marks at one speed are worst: ticks 12 px apart at 12 px per frame go from 6.7 to 25.2% at 75% brightness. Over dark scenery nothing breaks.
- **What settled it is a longer memory.** Within a few frames, grey HUD before grey scenery cannot be told from scrolling text. Over a longer time it can: a letter only looks fixed until the text has moved by its own length, a HUD holds out for the whole turn. So each pixel counts how far things moved while it kept its colour, one step per 8 px and at most one per frame. After four steps (about 32 px and at least four frames) the short-term edge and motion checks no longer apply to it. Three bits are enough. They come from the edge average, whose range is now limited to half of black to white at the same resolution.
- **Only motion that would have shown may count.** The first version counted all of it, and a review found that this holds straight scenery edges in place: a railing or shelf that slides along itself in a level pan keeps its colour too. The clips had not shown it, since a drift of 0.3 px per frame across the edge is enough to break it. Now a step counts only if moving along would have changed the colour by 0.06 or more. Each step is better evidence then, so four are enough instead of six, which also helps early in a turn.

Artificial scenes, 480x272, `Quality`, 3 still and 22 moving frames. HUD: broken pixels of 8 kinds of marks, 3 sceneries, 3 directions, 10 speeds. The rest: pixels more than 30 of 255 off the true picture.

| | Before | Short-term checks only | Count all motion | Count visible motion |
| :--- | :--- | :--- | :--- | :--- |
| Grey HUD, first 8 frames / later | 17.0 / 18.5% | 19.4 / 20.8% | 17.1 / 4.3% | 12.7 / 2.5% |
| Medium bright HUD | 2.6 / 3.0% | 3.0 / 3.7% | 2.1 / 0.1% | 1.4 / 0.2% |
| Railing | 0.74% | 0.50% | 1.15% | 0.50% |
| Bookshelf | 1.46% | 1.29% | 1.97% | 1.29% |
| Platforms of a side-scroller | 1.72% | 1.39% | 1.81% | 1.40% |
| Small text on a letter grid | 18.4% | 14.2% | 15.0% | 14.3% |
| Pages in real fonts, 14 px | 6.6% | 5.8% | 5.8% | 5.8% |

- On average no kind of scenery or text in that set is clearly worse than before, in `Quality` or in `Balanced`. The largest loss is bright HUD that fades out slowly, 0.480 -> 0.487%.
- What is left: marks that repeat along the motion. Scale ticks 12 px apart at 12 or 36 px per frame look like they move along, so nothing proves them (grey: 3% before, 42% now on one scenery; medium brightness: 0.2 -> 25% at 36 px). Of 1,427 single cases of scenery and text in `Quality`, 753 get better and 19 get worse (by more than 3% and 0.3 per mille of the picture), with 11% more wrong pixels at most, mainly at 4 px per frame. Fine regular grids in slow motion, outside that set, lose more: window fronts at 2.5 to 3 px per frame up to 22%, a 12 px checkerboard at 2 to 3 px up to 65%, though that one was badly wrong before too (27 -> 42% of the picture). Both come from the check for scrolling, not from the memory.
- Empty paper between columns of letters keeps its colour as well. Letting it keep its count while no edge is near held far too much text in place (0.59% wrong pixels at twice the size in a first test, 0.38% before the fix). Losing a step for every step without an edge separates the two; losing two gives up most of the gain for grey HUD.
- The clips do not change with the memory (0.00 dB, 37 specks), since the HUD of that game is bright.
- `Performance` has no edge average and so no memory. There, HUD in camera turns breaks somewhat more than before: 25.9 -> 27.5% in grey, 5.6 -> 6.4% at medium brightness.
- An exception for straight lines became needless and cost some of the gain, so it is gone. A second look, whether the pixel's colour is also found one step further on, stays: it saves a few of the medium cases.
- Looking only for new ink, not for ink that went away, cost half the gain on the clip (49 specks). Asking for a match two steps back cost a quarter, because a page speeds up when it starts to scroll.
- Tried and dropped: comparing "moves along" with "stands still" over all neighbours loses faint HUD outlines (44% recognised, 60% needed). The check does cost some of them: 70% instead of 75%.
- Slow scrolling keeps more of its text held (11% at 2 px per frame, 34% before), because letters overlap themselves.
- Left over: text that slides in from under a border tears there.

**The score** (`tools/ofg_bench/detail_score.h`, columns `damage` and `specks` in `--eval-csv`). PSNR rates a missing icon better than a whole picture that is 1 px off (28.0 against 26.6 dB in the test).

- `damage`: broken spots of about 20x20 px or more. Shifts up to 4 px are forgiven and busy areas hide errors. Each spot counts by strength times width, and more where its surroundings are fine, but at least by its share of the picture. 0 is perfect. It agreed with 8 of 8 judgements by eye.
- `specks`: dots of 2 to 150 px in a colour that the real frame does not have within 3 px, outside broken spots.
- All clips, 296 frames: damage 38.6 without the network, 35.1 with it, lower on every clip. Specks 364 either way; most of them are broken effects in fights.
- Read `damage` together with PSNR: a hole counts much less where everything around it is slightly off too.
- **Only comparable at the exact frame times** (`--eval-times`). One frame of the menu has 593 "specks" only because the whole page is a few pixels off. An older bench ignores that option without a word, which cost me one round of measurements.
- The limits were set by eye, on one game.

The network now runs from 0.21 to 0.79 of the way instead of 1/5 to 4/5, so that frames at five times the rate do not switch back and forth.
