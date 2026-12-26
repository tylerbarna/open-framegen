"""Trains the network in model.py on examples made by prepare.py.

  python train.py data/part* --out weights.pkl [--size A] [--steps 14000] [--hold 52-66,158-172]

Every part needs four files: .yuv and .examples from prepare.py, .flow, the NVIDIA motion for them, from
  ofg-bench --dump-flow data/part0
and .fit from timing.py.
--hold keeps whole stretches of the recording (seconds) for validation, with 4 s of space around them.
"""
import argparse
import os
import pickle
import queue
import threading
import time
import traceback

import jax
import jax.numpy as jnp
import numpy as np
import optax

from model import SEARCH, SIZES, compose, cost, describe, estimate, init, places, shrink, upsample
from prepare import EXAMPLE, FRAME, H, W, ranges

CROP_W, CROP_H = 512, 384  # at half size; multiples of 32
FLOW = (H // 2, W // 2, 2)
POOL = 1500  # examples in memory, swapped out one by one
PASTE = 0.7  # share of training crops with extra fast objects
MOTION = 0.005  # weight of the motion's own error, per level and pixel of the 1/4-size picture
TRUST = 0.01  # weight of the choice between its own motion and the hardware's
PICK = 0.004  # weight of finding the right place in the search
HIDE = 0.4  # share of training crops where the hardware's motion is partly or fully hidden


class Data:
    def __init__(self, parts, hold):
        self.files, self.train, self.held = [], [], []
        for n, part in enumerate(parts):
            examples = np.fromfile(part + ".examples", EXAMPLE)
            self.files.append((os.open(part + ".yuv", os.O_RDONLY), os.open(part + ".flow", os.O_RDONLY)))
            if os.path.getsize(part + ".flow") != len(examples) * np.prod(FLOW) * 2:
                raise SystemExit(f"{part}.flow does not match {part}.examples")
            for i, (e, phase) in enumerate(zip(examples, np.fromfile(part + ".fit", np.float32))):
                item = n, i, int(e["first"]), float(phase)
                if any(lo <= e["time"] <= hi for lo, hi in hold):
                    self.held.append(item)
                elif all(e["time"] < lo - 4 or e["time"] > hi + 4 for lo, hi in hold):
                    self.train.append(item)
        self.held = self.held[::max(1, len(self.held) // 160)][:160]
        self.pool = [None] * min(POOL, len(self.train))
        self.queue = queue.Queue(12)

    def load(self, item):
        n, i, first, phase = item
        frames = np.frombuffer(os.pread(self.files[n][0], 3 * FRAME, first * FRAME), np.uint8).reshape(3, FRAME)
        size = int(np.prod(FLOW)) * 2
        flow = np.frombuffer(os.pread(self.files[n][1], size, i * size), np.int16).reshape(FLOW)
        return frames, flow, phase

    def pick(self, rng):
        return self.pool[rng.integers(len(self.pool))]

    def start(self, batch):
        rng = np.random.default_rng(5)
        for slot, i in enumerate(rng.permutation(len(self.train))[:len(self.pool)]):
            self.pool[slot] = self.load(self.train[i])

        def refresh():
            slot = 0
            while True:
                for i in rng.permutation(len(self.train)):
                    self.pool[slot % len(self.pool)] = self.load(self.train[i])
                    slot += 1

        def feed(seed):
            r = np.random.default_rng(seed)
            while True:
                self.queue.put(collate([cut(r, *self.pick(r), source=self.pick(r)[0][1]) for _ in range(batch)]))

        def guard(work, *args):
            try:
                work(*args)
            except Exception:  # without this, training would quietly go on with stale examples
                traceback.print_exc()
                os._exit(1)

        for work, *args in [(refresh,)] + [(feed, s) for s in range(4)]:
            threading.Thread(target=guard, args=(work, *args), daemon=True).start()


def collate(items):
    return tuple(np.stack(v) for v in zip(*items))


def crop(frame, x, y):
    luma = frame[:W * H].reshape(H, W)[y:y + CROP_H, x:x + CROP_W]
    chroma = frame[W * H:].reshape(2, H // 2, W // 2)[:, y // 2:(y + CROP_H) // 2, x // 2:(x + CROP_W) // 2]
    return luma, chroma


def shape_mask(rng, w, h):
    """A random object outline, 0..1 with a soft edge of about a pixel: a blob, or a pole."""
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    u, v = (x + 0.5) / w * 2 - 1, (y + 0.5) / h * 2 - 1
    if rng.random() < 0.3:
        distance = 1 - abs(u + rng.uniform(-0.3, 0.3) * v) / 0.6
    else:
        angle, r = np.arctan2(v, u), np.hypot(u, v)
        edge = 0.75 + sum(rng.uniform(-0.18, 0.18) / k ** 0.5 * np.cos(k * angle + rng.uniform(0, 6.3)) for k in range(1, 7))
        distance = edge - r
    return np.clip(distance * min(w, h) / 2 + 0.5, 0, 1)


def blend(picture, piece, mask, x, y):
    """Pastes piece over picture (both luma, chroma) at an even position, cutting off what sticks out."""
    luma, chroma = picture
    x0, y0, x1, y1 = max(0, x), max(0, y), min(CROP_W, x + mask.shape[1]), min(CROP_H, y + mask.shape[0])
    if x0 >= x1 or y0 >= y1:
        return
    m = mask[y0 - y:y1 - y, x0 - x:x1 - x]
    luma[y0:y1, x0:x1] += ((piece[0][y0 - y:y1 - y, x0 - x:x1 - x] - luma[y0:y1, x0:x1].astype(np.float32)) * m).round().astype(np.int16).astype(np.uint8)
    half = slice(y0 // 2, y1 // 2), slice(x0 // 2, x1 // 2)
    part = piece[1][:, (y0 - y) // 2:(y1 - y) // 2, (x0 - x) // 2:(x1 - x) // 2]
    chroma[(slice(None), *half)] += ((part - chroma[(slice(None), *half)].astype(np.float32)) * m[::2, ::2]).round().astype(np.int16).astype(np.uint8)


def paste_objects(rng, pictures, motion, truth, phase, source):
    """Fast objects cut from another example, with the mistakes the hardware makes on them.

    Real footage has too few of them to learn from. Where the object is halfway, the hardware often reports the motion
    of the scenery behind it, or noise.
    """
    for _ in range(rng.integers(1, 4)):
        w, h = 2 * rng.integers(12, 100, 2)
        before, after = np.zeros(2), np.zeros(2)
        for axis, reach in enumerate((200, 100)):  # mostly slow, sometimes very fast; only steps that keep the moment right
            steps = 2 * np.arange(-reach // 2, reach // 2 + 1)
            rest = steps * (1 - phase) / phase
            fits = (abs(rest - 2 * np.round(rest / 2)) < 0.35) & (abs(steps + rest) <= reach * 1.2)
            wish = rng.uniform(-1, 1) ** 3 * reach * phase + rng.uniform(-12, 12)
            before[axis] = min(steps[fits], key=lambda s: abs(s - wish))
            after[axis] = 2 * np.round(before[axis] * (1 - phase) / phase / 2)
        sx, sy = 2 * rng.integers(0, (W - w) // 2), 2 * rng.integers(0, (H - h) // 2)
        piece = (source[:W * H].reshape(H, W)[sy:sy + h, sx:sx + w],
                 source[W * H:].reshape(2, H // 2, W // 2)[:, sy // 2:(sy + h) // 2, sx // 2:(sx + w) // 2])
        mask = shape_mask(rng, w, h)
        x, y = 2 * rng.integers(-w // 4, (CROP_W - w // 2) // 2), 2 * rng.integers(-h // 4, (CROP_H - h // 2) // 2)
        for picture, step in zip(pictures, (-before, (0, 0), after)):
            blend(picture, piece, mask, int(x + step[0]), int(y + step[1]))
        # the hardware's answer, in blocks as it works
        true = ((before + after) / 2).astype(np.float32)
        field = np.zeros((CROP_H // 2 + h, CROP_W // 2 + w), np.float32)
        field[h // 2 + y // 2:h // 2 + y // 2 + h // 2, w // 2 + x // 2:w // 2 + x // 2 + w // 2] = mask[::2, ::2]
        inside = field[h // 2:h // 2 + CROP_H // 2, w // 2:w // 2 + CROP_W // 2] > 0.5
        truth[inside] = true
        kind = rng.random()
        if kind < 0.45:
            motion[inside] = true + rng.normal(0, 0.3, 2)
        elif kind < 0.6:  # parts of it found
            found = np.kron(rng.random((CROP_H // 32, CROP_W // 32)) < 0.5, np.ones((16, 16), bool))
            motion[inside & found] = true
        elif kind < 0.75:  # noise
            noise = np.kron(rng.normal(0, 1, (CROP_H // 16, CROP_W // 16, 2)), np.ones((8, 8, 1))) * rng.uniform(4, 40)
            motion[inside] = (true + noise[inside]).astype(np.float32)
        # else: missed altogether, the scenery's motion stays


def hide_hardware(rng, motion):
    """Replaces the hardware's motion in some areas, so the network has to search for itself there."""
    height, width = motion.shape[:2]
    hidden = np.zeros((height, width), bool)
    if rng.random() < 0.3:
        hidden[:] = True
    else:
        for _ in range(rng.integers(1, 5)):
            w, h = int(rng.integers(12, width // 2)), int(rng.integers(12, height // 2))
            x, y = int(rng.integers(0, width - w)), int(rng.integers(0, height - h))
            hidden[y:y + h, x:x + w] |= shape_mask(rng, w, h) > 0.5
    kind = rng.random()
    if kind < 0.35:
        motion[hidden] = 0
    elif kind < 0.6:
        motion[hidden] = np.median(motion[::8, ::8].reshape(-1, 2), 0)
    elif kind < 0.8:
        motion[hidden] = rng.normal(0, 25, 2)
    else:
        noise = np.kron(rng.normal(0, 1, (height // 8, width // 8, 2)), np.ones((8, 8, 1))) * rng.uniform(4, 40)
        motion[hidden] += noise[hidden].astype(np.float32)


def cut(rng, frames, flow, phase, vary=True, source=None):
    """One training crop: a random place, sometimes with an extra camera turn, mirrored, reversed in time, recoloured."""
    turn = np.zeros(2, int)
    if vary and rng.random() < 0.25:
        for axis, reach in enumerate((192, 72)):  # only turns that put this moment on a whole number of pixels
            turns = 2 * np.arange(-reach // 2, reach // 2 + 1)  # even, because colour is stored at half size
            turn[axis] = rng.choice(turns[abs(phase * turns / 2 - np.round(phase * turns / 2)) < 0.05])
    shift_a = 2 * np.round(phase * turn / 2).astype(int)
    shift_b = shift_a - turn
    best = None
    for _ in range(2 if vary else 1):  # of two places take the one where more happens
        spot = []
        for axis, room in enumerate((W - CROP_W, H - CROP_H)):
            lo, hi = max(0, -shift_a[axis], -shift_b[axis]), min(room, room - shift_a[axis], room - shift_b[axis])
            spot.append(2 * int(rng.integers((lo + 1) // 2, hi // 2 + 1)) if vary else room // 2 // 2 * 2)
        x, y = spot
        a, b = crop(frames[0], x + shift_a[0], y + shift_a[1]), crop(frames[2], x + shift_b[0], y + shift_b[1])
        change = np.abs(a[0][::8, ::8].astype(int) - b[0][::8, ::8]).mean()
        if best is None or change > best[0]:
            best = change, a, crop(frames[1], x, y), b, x, y
    _, a, m, b, x, y = best
    pictures = [a, m, b]
    # 1/32 px at full size -> px at 1/4 size
    motion = flow[y // 2:(y + CROP_H) // 2, x // 2:(x + CROP_W) // 2].astype(np.float32) / 128 + turn.astype(np.float32) / 2
    truth = motion.copy()  # as far as the pictures confirm it, see loss()
    if vary and source is not None and rng.random() < PASTE:
        pictures = [(p.copy(), c.copy()) for p, c in pictures]
        paste_objects(rng, pictures, motion, truth, phase, source)
    if vary and rng.random() < HIDE:
        hide_hardware(rng, motion)
    colour = np.eye(3, dtype=np.float32)
    if vary:
        if rng.random() < 0.5:
            pictures, phase, motion, truth = pictures[::-1], 1 - phase, -motion, -truth
        for axis, chance, sign in ((-1, 0.5, (-1, 1)), (-2, 0.15, (1, -1))):
            if rng.random() < chance:
                pictures = [(np.flip(p, axis), np.flip(c, axis)) for p, c in pictures]
                motion, truth = [np.flip(v, axis - 1) * np.array(sign, np.float32) for v in (motion, truth)]
        colour = (colour[rng.permutation(3)] * rng.uniform(0.6, 1.25, 3)[:, None] * rng.uniform(0.8, 1.15)).astype(np.float32)
    return (np.stack([p for p, _ in pictures]), np.stack([c for _, c in pictures]), np.float32(phase), motion, truth, colour)


def to_rgb(luma, chroma, colour):
    n = luma.shape[0]
    y = (luma.astype(jnp.float32) - 16) * 1.16438 / 255
    u, v = [(upsample(chroma[:, :, i].reshape(n * 3, CROP_H // 2, CROP_W // 2, 1).astype(jnp.float32) - 128, 2)
             .reshape(n, 3, CROP_H, CROP_W) / 255) for i in (0, 1)]
    rgb = jnp.clip(jnp.stack([y + 1.59603 * v, y - 0.39176 * u - 0.81297 * v, y + 2.01723 * u], -1), 0, 1)
    return jnp.einsum("bfhwi,bio->bfhwo", rgb, colour)


def smooth_abs(d):
    return jnp.sqrt(d * d + 1e-6)


def decibels(error):
    return -10 * jnp.log10((error * error).mean((1, 2, 3)))


def loss(params, lessons, luma, chroma, phase, motion, truth, colour):
    """lessons: weight of teaching the motion itself, 0..1."""
    rgb = to_rgb(luma, chroma, colour)
    a, m, b = rgb[:, 0], rgb[:, 1], rgb[:, 2]
    qa, qm, qb = shrink(a, 2), shrink(m, 2), shrink(b, 2)
    steps, own, found = estimate(params, describe(params, qa), describe(params, qb), phase, motion)
    total = 0.0
    for n, (offset, weight) in enumerate(steps[:-1]):  # the coarse levels are judged at quarter size
        k = 16 >> n
        total += 0.05 * (n + 1) * smooth_abs(compose(qa, qb, upsample(offset, k) * k, upsample(weight, k), phase) - qm).mean()
    offset, weight = steps[-1]
    error = compose(a, b, upsample(offset, 2) * 2, upsample(weight, 2), phase) - m
    edges = smooth_abs(error[:, 1:] - error[:, :-1]).mean() + smooth_abs(error[:, :, 1:] - error[:, :, :-1]).mean()
    rough = sum(abs(o[:, 1:] - o[:, :-1]).mean() + abs(o[:, :, 1:] - o[:, :, :-1]).mean() for o, _ in steps)
    # Teach the motion itself, too. The picture alone cannot: more than a few pixels away from the right place it gives
    # no hint in which direction to go. Every part gets its own lesson, because the hardware is right nearly everywhere:
    # a network that only sees the final result learns to trust it blindly and never to search.
    t = phase[:, None, None, None]
    split = lambda v: jnp.concatenate([-t * v, (1 - t) * v], -1)
    off = abs(compose(qa, qb, split(truth), jnp.zeros(truth.shape[:3] + (1,)), phase) - qm).mean(-1, keepdims=True)
    known = (upsample(shrink(off, 4), 4) < 0.03).astype(jnp.float32)
    taught = 0.0
    for level, (offset, _), (mine, trust), (start, scores) in zip((3, 2, 1, 0), steps, own, found):
        def lesson(size):
            k = qa.shape[1] // size  # distances are in pixels of the 1/4-size picture
            share = shrink(known, k) if k > 1 else known
            true = shrink(truth * known, k) / jnp.maximum(share, 1e-3) if k > 1 else truth
            given = shrink(motion, k) if k > 1 else motion
            wrong = jnp.sqrt(((given - true) ** 2).sum(-1, keepdims=True)) > 2
            there = (share > 0.7).astype(jnp.float32)
            # The rare places where the hardware is wrong count as much as all the others together.
            even = lambda x: ((x * there * ~wrong).sum() / there.size
                              + (x * there * wrong).sum() / jnp.maximum((there * wrong).sum(), 0.02 * there.size))
            return k, true, given, even

        k, true, given, even = lesson(mine.shape[1])
        distance = lambda o: jnp.sqrt(((o - split(true)) ** 2).sum(-1, keepdims=True) + 0.01)
        d_mine, d_hardware = distance(mine * k), distance(split(given))
        taught += MOTION * even(distance(offset * k) + d_mine)
        gain = jax.lax.stop_gradient(d_mine - d_hardware)  # how much better the hardware's answer is here
        taught += TRUST * even(jnp.minimum(abs(gain), 4) * jnp.where(gain > 0, jax.nn.softplus(-trust), jax.nn.softplus(trust)))
        # The search has to pick the right place among all it tries. Asked only for the distance, it learned to find
        # everything alike and to answer zero, which is right for most of a picture.
        k, true, _, even = lesson(start.shape[1])
        left = jax.lax.stop_gradient(true / k - (start[..., 2:] - start[..., :2]))
        near = jnp.maximum(0, 1 - abs(left[..., None, :] - places(level))).prod(-1)
        reachable = (abs(left) <= SEARCH[level]).all(-1, keepdims=True)
        taught += PICK * even(-(near * jax.nn.log_softmax(scores, -1)).sum(-1, keepdims=True) * reachable)
    total += lessons * taught
    return total + smooth_abs(error).mean() + 0.5 * edges + 0.0002 * rough, decibels(error)


def hardware_only(luma, chroma, phase, motion, truth, colour):
    rgb, t = to_rgb(luma, chroma, colour), phase[:, None, None, None]
    v = upsample(motion, 2) * 2
    offset = jnp.concatenate([-t * v, (1 - t) * v], -1)
    return decibels(compose(rgb[:, 0], rgb[:, 2], offset, jnp.zeros(v.shape[:3] + (1,)), phase) - rgb[:, 1])


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("parts", nargs="+"); p.add_argument("--out", required=True)
    p.add_argument("--size", choices=SIZES, default="A"); p.add_argument("--steps", type=int, default=14000)
    p.add_argument("--batch", type=int, default=8); p.add_argument("--rate", type=float, default=6e-4)
    p.add_argument("--start", help="weights to continue from"); p.add_argument("--hold", type=ranges, default=[])
    p.add_argument("--polish", action="store_true", help="second run, with --start: mostly the picture, few hidden areas")
    a = p.parse_args()
    global HIDE
    if a.polish:
        HIDE = 0.1
    jax.config.update("jax_compilation_cache_dir", os.path.expanduser("~/.cache/ofg-neural"))
    parts = sorted({os.path.splitext(x)[0] for x in a.parts})
    data = Data(parts, a.hold)
    data.start(a.batch)
    params = pickle.load(open(a.start, "rb"))["params"] if a.start else init(jax.random.PRNGKey(0), a.size)
    print(f"{len(data.train)} examples, {len(data.held)} held back; %.2f + %.2f billion multiply-adds per 1440p frame" % cost(params), flush=True)
    rate = optax.warmup_cosine_decay_schedule(1e-5, a.rate, min(500, a.steps // 10), a.steps, 1e-5)
    optimiser = optax.chain(optax.clip_by_global_norm(1.0), optax.adamw(rate, weight_decay=1e-4))
    state, average = optimiser.init(params), params

    @jax.jit
    def step(params, average, state, i, *batch):
        lessons = 0.1 if a.polish else jnp.clip(2.6 - 3 * i / a.steps, 0.05, 1)
        (value, _), grad = jax.value_and_grad(loss, has_aux=True)(params, lessons, *batch)
        update, state = optimiser.update(grad, state, params)
        params = optax.apply_updates(params, update)
        k = jnp.minimum(0.999, (i + 1) / (i + 10))
        return params, jax.tree.map(lambda x, y: k * x + (1 - k) * y, average, params), state, value

    check = jax.jit(loss)
    rng = np.random.default_rng(1)
    held = [collate([cut(rng, *data.load(item), vary=False) for item in data.held[i:i + 8]])
            for i in range(0, len(data.held) - 7, 8)]
    if held:
        print("held back: hardware motion alone %.3f dB" % np.mean([hardware_only(*b) for b in held]), flush=True)
    start, values = time.time(), []
    for i in range(a.steps):
        params, average, state, value = step(params, average, state, i, *data.queue.get())
        values.append(value)
        if (i + 1) % max(1, a.steps // 20) == 0:
            mean = float(jnp.stack(values[-200:]).mean())
            print(f"{i + 1} loss {mean:.4f}, held back "
                  f"{np.mean([check(average, 1.0, *b)[1] for b in held]) if held else 0:.3f} dB, {time.time() - start:.0f} s", flush=True)
            if not np.isfinite(mean):
                raise SystemExit("training diverged")
            with open(a.out, "wb") as f:
                pickle.dump(dict(size=a.size, params=jax.tree.map(np.asarray, average)), f)


if __name__ == "__main__":
    main()
