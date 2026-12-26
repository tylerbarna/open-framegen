"""Finds the exact moment of every middle frame. Writes <part>.fit (float32 per example).

  python timing.py data/part*

prepare.py rounds the position between the neighbours to 1/3, 1/2 or 2/3. Games don't: the true value is often 0.03
to 0.1 away, which at fast motion is several pixels and more than the network could ever gain. This takes the moment
at which NVIDIA's motion explains the whole picture best. train.py needs it.
"""
import os
import sys

import jax
import jax.numpy as jnp
import numpy as np

from model import compose, shrink, upsample
from prepare import EXAMPLE, FRAME, H, W

TRIED = jnp.arange(0.12, 0.881, 0.02)


def rgb(luma, chroma):
    y = (luma.astype(jnp.float32) - 16) * 1.16438
    u, v = [upsample(chroma[:, i][..., None].astype(jnp.float32) - 128, 2)[..., 0] for i in (0, 1)]
    return jnp.clip(jnp.stack([y + 1.59603 * v, y - 0.39176 * u - 0.81297 * v, y + 2.01723 * u], -1), 0, 255) / 255


@jax.jit
def fit(frames, flow):
    a, m, b = jnp.split(shrink(rgb(frames[:, :W * H].reshape(3, H, W), frames[:, W * H:].reshape(3, 2, H // 2, W // 2)), 2), 3)
    motion = flow[None].astype(jnp.float32) / 128

    def score(t):
        offset = jnp.concatenate([-t * motion, (1 - t) * motion], -1)
        return -jnp.log(((compose(a, b, offset, motion[..., :1] * 0, t[None]) - m) ** 2).mean() + 1e-10)

    s = jax.lax.map(score, TRIED)
    i = jnp.clip(jnp.argmax(s), 1, len(TRIED) - 2)
    bend = jnp.minimum(s[i - 1] - 2 * s[i] + s[i + 1], -1e-6)
    return TRIED[i] + 0.02 * jnp.clip(0.5 * (s[i - 1] - s[i + 1]) / bend, -1, 1)  # peak of a parabola through three


def main():
    for part in sorted({os.path.splitext(x)[0] for x in sys.argv[1:]}):
        examples = np.fromfile(part + ".examples", EXAMPLE)
        frames = np.memmap(part + ".yuv", np.uint8, "r").reshape(-1, FRAME)
        flow = np.memmap(part + ".flow", np.int16, "r").reshape(-1, H // 2, W // 2, 2)
        times = [float(fit(np.ascontiguousarray(frames[e["first"]:e["first"] + 3]), np.ascontiguousarray(flow[i])))
                 for i, e in enumerate(examples)]
        np.array(times, np.float32).tofile(part + ".fit")
        print(f"{part}: {len(times)} examples, moved by {np.median(abs(np.array(times) - examples['phase'])):.3f} (median)", flush=True)


if __name__ == "__main__":
    main()
