# Long-term plan

Where the project is going and why. Results behind each point are in [NOTEBOOK.md](NOTEBOOK.md).

**Goal:** generated frames that hold up in fast games, while costing the game under 3 ms per frame at 1440p on an RTX 2080 (`ofg-bench --game-load`, 60 to 144 FPS). Windows comes first; Linux and macOS follow with the same shaders.

**How changes are judged:** recorded gameplay, with every second frame hidden and rebuilt, plus the synthetic scenes. No single score decides: whole-frame PSNR rewards blur, so sharpness, SSIM, broken spots and specks (`damage`, `specks`), the HUD score and the images themselves count too.

## 1. Better classical interpolation

| Step | State |
| :--- | :--- |
| Move motion vectors to the in-between moment (splatting) | Done |
| Snap motion edges to object edges | Done. A much longer version was tested and added nothing |
| Recognise see-through HUD | Done |
| Recognise faint HUD over busy scenery | Done with an edge average over about 12 frames. The faintest labels still break up, and scrolling menus lose a little |
| Better hardware flow level at 1440p | Done |
| Fade instead of shredding where motion can't be matched | Done, now for whole areas: a third to a half fewer torn blocks. They become soft double images, not correct ones |
| Keep the background steady behind fast effects | Done: failing areas move along with their surroundings, so only the effect itself is doubled |
| Find the right motion in fast fights | Not possible by searching: even the best match over the whole neighbourhood is worse than a plain mix. This needs the network in part 3 |
| Close the gap between shader flow and NVIDIA flow | Just over half closed (28.74 against 27.51 -> 28.17 dB): a wider coarse search, the last frame's motion, and a `1/32` search for fast turns (still to be ported to Vulkan and Metal) |
| Repeat the last frame when the generated one is bad | Works on Windows, off by default. Open: how it feels in a live game, a good default, Metal and Vulkan |
| Ghost copies of HUD icons and bars in the scenery | Done where the frames are moved along with their surroundings, and near the screen edge. Faint flecks, small labels and pulsing icons can still leave a copy |
| HUD icons nibbled by moving scenery | Done for solid icons. Open for thin text and health bars over fast, detailed scenery |
| Scenery tearing beside HUD elements | On hold. Borrowing motion from further away and a search that ignores HUD brought no visible gain; what is left happens in extreme turns only |
| Narrow or nearby objects doubled when they move fast against the scenery | Open. Cause known: halfway, the scenery behind fits as well as the object. A search that starts from the frames gained nothing in simulation, so this waits for the small network |
| One garbled frame when the whole HUD disappears | Open |
| HUD detection in the Performance preset | Open |

## 2. Lower cost

| Step | State |
| :--- | :--- |
| Time passes with the GPU at full clocks | Done. Older published figures were taken on an idling GPU and read high |
| Shader flow, the largest pass without NVIDIA hardware | `Quality` 57% faster than at the start, `Balanced` 15%, `Performance` 9%, all within 0.02 dB on the clips |
| NVIDIA flow | Meets the goal: 2.4 ms, including the repair of very fast turns. Its long pass time is the flow unit working while the game renders |
| Shader flow, `Quality` and `Balanced` | Above the goal since the quality work of 2026-12-24 and 25: both 3.5 ms, but readings move by 0.5 between sessions. Our own timer is right; each generated frame costs the game about twice its pass time |
| Warp, once per generated frame | 17-25% faster, except `Performance`, with practically the same scores |
| Higher GPU priority, to have frames ready sooner | Tried: no gain without administrator rights |
| Static-HUD pass at 1440p | Done: 0.242 -> 0.215 ms, and 0.225 -> 0.150 ms in Performance, with identical output |

## 3. A small neural network (research)

Optical flow can only move pixels that exist. Spinning characters, flames and newly revealed background need something that can fill in.

- A full network (RIFE 4.25-lite) looked much smoother in combat but took 30-39 ms per 1440p frame on an RTX 2080, over ten times the budget. It also blurred the HUD, which our mask can fix.
- The realistic version is small: run at a quarter of the resolution or less, only correct the flow and the blend weights, and leave the pixels and HUD to the existing shaders.
- It has to run as ordinary compute shaders with weights in readable files, because the project ships no binaries.
- Go or no-go: under 1.5 ms extra at 1440p on an RTX 2080, and clearly better on the combat clips. Prototype and measure outside the app first.
- **First version (2026-12-26, `tools/neural`, `--neural`): better than the app on all 11 test clips.** 29.748 against 29.433 dB (29.823 against 29.503 dB since the fix for scrolling text), 83 frames clearly better and 6 worse, a fifth less tearing, for 1.7 ms more per cycle at 60 -> 120 fps on an RTX 2080, but 6.6 ms at 60 -> 240. The network corrects NVIDIA's motion; the app keeps handling the HUD. Open, in this order: a live test, running it once per real frame instead of once per generated one, footage of other games (it has only been trained on one), a third frame for people and effects in fights, a switch in the GUI (so far `--neural` or `"neural"` in `settings.json`).

## 4. Proof on real systems

- A live session on a real game, compared side by side with the overlay off.
- Any AMD desktop card, Intel Arc, and more displays.
- A live Linux session.
