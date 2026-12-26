"""A small network that corrects NVIDIA's motion vectors for an in-between frame (JAX).

It sees both real frames at a quarter of their size plus the hardware motion, and returns where each pixel comes
from in either frame and how to mix the two. It never paints pixels itself.

Everything is built from separable convolutions (a 3x3 filter per channel, then a mix of the channels per pixel):
as a D3D11 shader they run about 35 times faster than plain 3x3 convolutions of the same width.
"""
import jax
import jax.numpy as jnp
import numpy as np

# Four levels at 1/8, 1/16, 1/32 and 1/64 of the frame size, fine to coarse.
# enc: channels describing one frame; dec: channels while estimating motion; blocks: separable blocks in that step.
SIZES = {
    "A": dict(enc=(24, 32, 48, 64), enc_blocks=(1, 1, 1, 1), dec=(32, 48, 64, 64), blocks=(4, 5, 5, 4)),
    "B": dict(enc=(16, 24, 32, 48), enc_blocks=(1, 1, 1, 1), dec=(24, 32, 48, 64), blocks=(3, 4, 5, 4)),
    "C": dict(enc=(24, 40, 64, 64), enc_blocks=(2, 2, 2, 2), dec=(48, 64, 64, 64), blocks=(5, 6, 6, 4)),
    "D": dict(enc=(24, 40, 64, 64), enc_blocks=(1, 2, 2, 2), dec=(32, 48, 64, 64), blocks=(4, 6, 8, 6)),  # deeper where pixels are few
}
SEARCH = (1, 2, 3, 4)  # matching radius per level, in pixels of that level
OUT = 6  # motion into the frame before (xy) and after (xy), mix weight, trust in the hardware motion


def leaky(x):
    return jnp.where(x > 0, x, 0.1 * x)


def mix(p, x):
    """1x1 convolution: mixes the channels of each pixel."""
    return jnp.einsum("bhwi,io->bhwo", x, p["w"]) + p["b"]


def spread(w, x, stride=1):
    """3x3 filter on each channel by itself."""
    return jax.lax.conv_general_dilated(x, w, (stride, stride), [(1, 1), (1, 1)],
                                        dimension_numbers=("NHWC", "HWIO", "NHWC"), feature_group_count=x.shape[-1])


def block(p, x):
    return x + leaky(mix(p["p1"], spread(p["d"], x)))


def warp(image, offset):
    """Bilinear samples of image at each pixel's position plus offset (xy, in pixels), clamped at the border."""
    n, height, width, channels = image.shape
    h, w = offset.shape[1:3]
    y = jnp.clip(jnp.arange(h)[None, :, None] + offset[..., 1], 0, height - 1)
    x = jnp.clip(jnp.arange(w)[None, None, :] + offset[..., 0], 0, width - 1)
    y0, x0 = jnp.minimum(jnp.floor(y), height - 2), jnp.minimum(jnp.floor(x), width - 2)
    fy, fx = (y - y0)[..., None], (x - x0)[..., None]
    index = (y0 * width + x0).astype(jnp.int32).reshape(n, -1)
    flat = image.reshape(n, height * width, channels)

    def at(step):
        return jnp.take_along_axis(flat, (index + step)[..., None], 1).reshape(n, h, w, channels)

    return (at(0) * (1 - fx) + at(1) * fx) * (1 - fy) + (at(width) * (1 - fx) + at(width + 1) * fx) * fy


def upsample(x, k):
    """Bilinear, half-pixel centres, clamped edges: what a D3D linear sampler does."""
    def along(x, axis):
        n = x.shape[axis]
        p = jnp.clip((jnp.arange(n * k) + 0.5) / k - 0.5, 0, n - 1)
        i = jnp.minimum(jnp.floor(p).astype(int), n - 2)
        t = (p - i).reshape([-1 if a == axis else 1 for a in range(4)])
        return jnp.take(x, i, axis) * (1 - t) + jnp.take(x, i + 1, axis) * t
    return along(along(x, 1), 2)


def shrink(x, k):
    n, h, w, c = x.shape
    return x.reshape(n, h // k, k, w // k, k, c).mean((2, 4))


def pack(x, k):
    n, h, w, c = x.shape
    return x.reshape(n, h // k, k, w // k, k, c).transpose(0, 1, 3, 2, 4, 5).reshape(n, h // k, w // k, k * k * c)


def unpack(x, k):
    n, h, w, c = x.shape
    return x.reshape(n, h, w, k, k, c // k // k).transpose(0, 1, 3, 2, 4, 5).reshape(n, h * k, w * k, c // k // k)


def init(key, size):
    s = SIZES[size]
    keys = iter(jax.random.split(key, 256))

    def new_mix(i, o, gain=1.0):
        return dict(w=jax.random.normal(next(keys), (i, o)) * np.sqrt(2 / i) * gain, b=jnp.zeros(o))

    def new_spread(c):
        return jax.random.normal(next(keys), (3, 3, 1, c)) * 0.12 + jnp.zeros((3, 3, 1, 1)).at[1, 1].set(0.9)

    def new_block(c, count):
        return dict(d=new_spread(c), p1=new_mix(c, c, 1 / np.sqrt(count)))

    params = dict(e=[], d=[])
    for level in range(4):
        i = 12 if level == 0 else s["enc"][level - 1]
        o = s["enc"][level]
        params["e"].append(dict(d=new_spread(i), i=new_mix(i, o),
                                b=[new_block(o, 2) for _ in range(s["enc_blocks"][level])]))
    for level in range(4):
        c, count = s["dec"][level], s["blocks"][level]
        inputs = 2 * s["enc"][level] + (2 * SEARCH[level] + 1) ** 2 + 14 + (s["dec"][level + 1] if level < 3 else 0)
        params["d"].append(dict(i=new_mix(inputs, c), b=[new_block(c, count) for _ in range(count)],
                                od=new_spread(c), o=new_mix(c, OUT * 4 if level == 0 else OUT + 1, 0.05),
                                sharp=jnp.float32(3.0)))
    return params


def describe(params, quarter):
    """Features of one frame, needed once per real frame. quarter: RGB 0..1 at 1/4 size."""
    x, features = pack(quarter - 0.45, 2), []
    for level, p in enumerate(params["e"]):
        x = leaky(mix(p["i"], spread(p["d"], x, 1 if level == 0 else 2)))
        for b in p["b"]:
            x = block(b, x)
        # Zero mean and the same length for every pixel: a plain product of two is then their correlation. Without
        # this everything resembles everything, and the search below sees nothing.
        x = x - x.mean(-1, keepdims=True)
        x = x / jnp.sqrt((x * x).mean(-1, keepdims=True) + 1e-4)
        features.append(x)
    return features


def places(level):
    """The displacements the search of a level tries, in pixels of that level."""
    r = SEARCH[level]
    return jnp.array([(x, y) for y in range(-r, r + 1) for x in range(-r, r + 1)], jnp.float32)


def estimate(params, before, after, phase, hardware):
    """before, after: describe() of both frames. phase: (n,), 0..1. hardware: motion before -> after as the app
    resolves it, at 1/4 size and in pixels of that size. Returns (offsets, mix) per level, coarse to fine; the last pair is at 1/4 size.
    For training also, per level: the network's own offsets with its trust in the hardware's, and where the search
    started with its scores for each of places()."""
    n = phase.shape[0]
    t = phase[:, None, None, None]
    motion = [hardware]
    for _ in range(4):
        motion.append(shrink(motion[-1], 2) / 2)

    def split(v):
        return jnp.concatenate([-t * v, (1 - t) * v], -1)

    results, own_results, found, state = [], [], [], None
    for level in (3, 2, 1, 0):
        a, b = before[level], after[level]
        h, w = a.shape[1:3]
        given = split(motion[level + 1])
        if state is None:
            own, weight, trust, carried = given * 0, jnp.zeros((n, h, w, 1)), jnp.zeros((n, h, w, 1)), []
        else:
            coarse = own, weight, trust
            own, weight, trust = upsample(own, 2) * 2, upsample(weight, 2), upsample(trust, 2)
            carried = [upsample(state, 2)]
        steps = places(level)
        match = jax.lax.map(lambda d: (warp(a, own[..., :2] - t * d) * warp(b, own[..., 2:] + (1 - t) * d)).mean(-1),
                            steps, batch_size=25)
        match = jnp.moveaxis(match, 0, -1)
        # Where the best match lies. Teaches the features to tell places apart, too.
        scores = match * jnp.exp(params["d"][level]["sharp"])
        peak = jax.nn.softmax(scores, -1) @ steps
        found.append((own, scores))
        given_match = (warp(a, given[..., :2]) * warp(b, given[..., 2:])).mean(-1, keepdims=True)
        scale = 2.0 ** level / 8
        x = jnp.concatenate([warp(a, own[..., :2]), warp(b, own[..., 2:]), match, peak,
                             own * scale, weight, jnp.broadcast_to(t, (n, h, w, 1)), (given - own) * scale,
                             given_match, trust] + carried, -1)
        p = params["d"][level]
        state = leaky(mix(p["i"], x))
        for b_ in p["b"]:
            state = block(b_, state)
        out = mix(p["o"], spread(p["od"], state))
        if level == 0:
            out = unpack(out, 2)
            own, weight, trust = upsample(coarse[0], 4) * 4, upsample(coarse[1], 4), upsample(coarse[2], 4)
            given = split(hardware)
        else:
            own = own + jax.nn.sigmoid(out[..., 6:]) * split(peak)
        # Two answers that stay independent: the network's own, and the hardware's. Starting from the hardware's would
        # carry its noise along even where the network knows better.
        own = own + out[..., :4] * 4
        weight = weight + out[..., 4:5]
        trust = trust + out[..., 5:6]
        keep = jax.nn.sigmoid(trust)
        results.append((keep * given + (1 - keep) * own, weight))
        own_results.append((own, trust))
    return results, own_results, found


def compose(before, after, offset, weight, phase):
    """The in-between picture. offset and weight have the size of the pictures."""
    t = phase[:, None, None, None]
    w = jax.nn.sigmoid(weight + jnp.log((1 - t) / t))
    return w * warp(before, offset[..., :2]) + (1 - w) * warp(after, offset[..., 2:])


def cost(params):
    """Billions of multiply-adds per 2560x1440 frame: (per real frame, per generated frame)."""
    def of(part):
        return sum(sum(x.size for x in jax.tree.leaves(p)) * 320 * 180 / 4 ** level for level, p in enumerate(part)) / 1e9
    return of(params["e"]), of(params["d"])
