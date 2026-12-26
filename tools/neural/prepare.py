"""Turns a gameplay recording into training examples.

  python prepare.py recording.mp4 out/part0 [--from 0 --to 300] [--skip 36-40,89-94]

Writes out/part0.yuv (half-size frames) and out/part0.examples (see EXAMPLE). An example is three frames in a row
from the game; the middle one is what the network has to predict. Games don't render evenly, so each middle frame's
real position between its neighbours is measured from blocks whose motion is clear. Only frames at 1/3, 1/2 or 2/3
are kept. Needs ffmpeg. Keep stretches you want to test on out of training with --skip (seconds).
"""
import argparse
import subprocess

import jax
import jax.numpy as jnp
import numpy as np

EXAMPLE = np.dtype([("first", "<u4"), ("phase", "<f4"), ("time", "<f4")])  # first of three frames in the .yuv
W, H, BLOCK, REACH_X, REACH_Y = 1280, 720, 8, 32, 20  # reach in pixels at 1/4 size
FRAME = W * H * 3 // 2
PHASES = (1 / 3, 1 / 2, 2 / 3)


def ranges(text):
    return [tuple(float(v) for v in part.split("-")) for part in text.split(",") if part]


def quarter(frames):
    """(n, FRAME) yuv420 at half size -> (n, H/2, W/2, 3) yuv at quarter size."""
    n = len(frames)
    luma = frames[:, :W * H].reshape(n, H // 2, 2, W // 2, 2).astype(np.float32).mean((2, 4))
    chroma = frames[:, W * H:].reshape(n, 2, H // 2, W // 2).astype(np.float32)
    return np.stack([luma, chroma[:, 0], chroma[:, 1]], -1)


def blocks(x, k):
    return x.reshape(x.shape[0] // k, k, x.shape[1] // k, k).mean((1, 3))


def match(before, middle, after):
    """Best motion of each 8x8 block of the middle frame into both neighbours: at half this size, then refined."""
    h, w = H // 2, W // 2
    weights = jnp.array([1.0, 0.7, 0.7]) / 2.4
    small = lambda x: x.reshape(h // 2, 2, w // 2, 2, 3).mean((1, 3))
    grid = lambda ry, rx: jnp.array([(y, x) for y in range(-ry, ry + 1) for x in range(-rx, rx + 1)], jnp.int32)
    pad_y, pad_x = REACH_Y // 2, REACH_X // 2
    pad = lambda x: jnp.pad(x, ((pad_y, pad_y), (pad_x, pad_x), (0, 0)), constant_values=-1000.0)
    a2, m2, b2 = pad(small(before)), small(middle), pad(small(after))
    shape = (2, h // BLOCK, w // BLOCK)

    def keep(state, cost, motion):
        better = cost < state[0]
        return jnp.where(better, cost, state[0]), jnp.where(better[..., None], motion, state[1])

    def coarse(state, step):
        def error(image, y, x):
            shifted = jax.lax.dynamic_slice(image, (y + pad_y, x + pad_x, 0), (h // 2, w // 2, 3))
            return blocks((abs(shifted - m2) * weights).sum(-1), BLOCK // 2)
        cost = jnp.stack([error(a2, -step[0], -step[1]), error(b2, step[0], step[1])])
        return keep(state, cost + 0.04 * jnp.hypot(*step.astype(float)), step), None

    start = (jnp.full(shape, 1e9), jnp.zeros(shape + (2,), jnp.int32))
    (_, rough), _ = jax.lax.scan(coarse, start, grid(pad_y, pad_x))
    rough = rough * 2
    ys, xs = jnp.arange(h)[:, None], jnp.arange(w)[None]

    def fine(state, step):
        motion = rough + step
        full = jnp.repeat(jnp.repeat(motion, BLOCK, 1), BLOCK, 2)

        def error(image, sign, m):
            y, x = ys + sign * m[..., 0], xs + sign * m[..., 1]
            inside = (y >= 0) & (y < h) & (x >= 0) & (x < w)
            e = (abs(image[jnp.clip(y, 0, h - 1), jnp.clip(x, 0, w - 1)] - middle) * weights).sum(-1)
            return blocks(jnp.where(inside, e, 1000.0), BLOCK)
        cost = jnp.stack([error(before, -1, full[0]), error(after, 1, full[1])])
        return keep(state, cost + 0.02 * jnp.hypot(motion[..., 0].astype(float), motion[..., 1].astype(float)), motion), None

    (cost, motion), _ = jax.lax.scan(fine, (start[0], rough), grid(2, 2))
    luma = middle[..., 0]
    texture = jnp.sqrt(jnp.maximum(blocks(luma * luma, BLOCK) - blocks(luma, BLOCK) ** 2, 0))
    change = blocks(abs(after - before)[..., 0], BLOCK)
    return cost, motion, texture, change, abs(middle - before)[..., 0].mean(), abs(after - middle)[..., 0].mean()


match_run = jax.jit(lambda f: jax.lax.map(lambda i: match(f[i], f[i + 1], f[i + 2]), jnp.arange(f.shape[0] - 2)))


def position(cost, motion, texture, change, d1, d2):
    """Where the middle frame sits between its neighbours, 0..1, or None if that isn't clear."""
    if min(d1, d2) < max(0.25, 0.15 * max(d1, d2)):
        return None  # nothing moves, or the middle frame repeats a neighbour
    clear = (cost.max(0) < 7) & (texture > 10) & (change > 8)
    to_before, to_after = motion[0][clear].astype(float), motion[1][clear].astype(float)
    total = to_before + to_after
    length = (total * total).sum(1)
    straight = (length >= 9) & ((to_before * to_after).sum(1) >= -1)
    if straight.sum() < 8:
        return None
    return float(np.median((to_before * total).sum(1)[straight] / length[straight]))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("video"); p.add_argument("out")
    p.add_argument("--from", dest="start", type=float, default=0); p.add_argument("--to", type=float, default=1e9)
    p.add_argument("--skip", type=ranges, default=[]); p.add_argument("--fps", type=float, default=60)
    a = p.parse_args()
    ffmpeg = subprocess.Popen(
        ["ffmpeg", "-v", "error", "-ss", str(a.start), "-i", a.video, "-t", str(min(a.to - a.start, 1e6)),
         "-vf", f"fps={a.fps},scale={W}:{H}:flags=area", "-pix_fmt", "yuv420p", "-f", "rawvideo", "-"], stdout=subprocess.PIPE)
    run, times, last, index, written, examples = [], [], None, 0, 0, []
    out = open(a.out + ".yuv", "wb")
    RUN = 24

    def flush():
        nonlocal written
        if len(run) == RUN:
            found = [np.asarray(x) for x in match_run(jnp.asarray(quarter(np.stack(run))))]
            used, new = set(), []
            for i in range(RUN - 2):
                at = position(*[x[i] for x in found])
                phase = next((q for q in PHASES if at is not None and abs(at - q) <= 0.075), None)
                if phase:
                    new.append((i, phase, times[i + 1])); used.update((i, i + 1, i + 2))
            place = {frame: written + n for n, frame in enumerate(sorted(used))}
            out.write(b"".join(run[frame].tobytes() for frame in sorted(used)))
            written += len(used)
            # every second frame in a row, so that the hardware can build on its last result as it does in the app
            examples.extend((place[i], phase, t) for i, phase, t in sorted(new, key=lambda e: (e[0] % 2, e[0])))
        run.clear(); times.clear()

    while True:
        data = ffmpeg.stdout.read(FRAME)
        if len(data) < FRAME:
            break
        frame, t = np.frombuffer(data, np.uint8), a.start + index / a.fps
        index += 1
        if any(lo <= t <= hi for lo, hi in a.skip):
            run.clear(); times.clear(); last = None
            continue
        probe = frame[:W * H].reshape(H, W)[::4, ::4].astype(np.int16)
        if last is not None and abs(probe - last).mean() < 0.12:
            continue  # the recorder repeats frames when the game renders slower than it records
        last = probe
        if times and t - times[-1] > 0.1:
            run.clear(); times.clear()
        run.append(frame); times.append(t)
        if len(run) == RUN:
            flush()
    out.close()
    np.array(examples, EXAMPLE).tofile(a.out + ".examples")
    print(f"{index} recorded frames, {written} kept, {len(examples)} examples")


if __name__ == "__main__":
    main()
