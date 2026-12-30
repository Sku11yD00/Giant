#!/usr/bin/env python3
"""Makes the high clouds' three textures (engine/render/assets/cirrus_*.bc4) from three greyscale
pictures of ice density seen from below (black: clear sky): wispy, streaky, round, in that order.

    python3 tools/make_cirrus_textures.py wispy.png streaky.png round.png [folder for previews]

(The ones in the repository: three pictures the owner generated for it, 2026-12-30.)

Each: its black floor taken off, its edges cross-faded so it repeats without a seam, 2048 a side,
its mips from 2048 down to 4 (square roots of the density: a smaller copy the root of the mean), each BC4 (one channel, 8 bytes a block of 4 by 4), the largest first:
what rhi::Device::create_texture takes as a texture's contents. Needs numpy and Pillow.
"""
import sys
import numpy as np
from PIL import Image

SIZE = 2048
NAMES = ["wispy", "streaky", "round"]


def seamless(a, margin):
    """`a` cropped by `margin` each way, its first `margin` rows and columns faded into what lay past its end."""
    n = a.shape[0] - margin
    ramp = np.linspace(0.0, 1.0, margin, dtype=np.float32)
    ramp = ramp * ramp * (3.0 - 2.0 * ramp)
    out = a[:, :n].copy()
    out[:, :margin] = a[:, :margin] * ramp[None, :] + a[:, n:n + margin] * (1.0 - ramp[None, :])
    a = out
    out = a[:n].copy()
    out[:margin] = a[:margin] * ramp[:, None] + a[n:n + margin] * (1.0 - ramp[:, None])
    return out


def bc4(a):
    """An array of 0 to 1, a multiple of 4 each way, as BC4 blocks."""
    h, w = a.shape
    v = np.clip(np.rint(a * 255.0), 0, 255).astype(np.int32)
    blocks = v.reshape(h // 4, 4, w // 4, 4).transpose(0, 2, 1, 3).reshape(-1, 16)
    high = blocks.max(1)
    low = blocks.min(1)
    span = np.maximum(high - low, 1)
    # (First end above the second: eight levels, 0 the first end, 1 the second, 2 to 7 between.)
    step = np.rint((high[:, None] - blocks) * 7.0 / span[:, None]).astype(np.int64)
    index = np.where(step == 0, 0, np.where(step == 7, 1, step + 1))
    index[high == low] = 0
    bits = np.zeros(len(blocks), dtype=np.uint64)
    for i in range(16):
        bits |= index[:, i].astype(np.uint64) << np.uint64(3 * i)
    out = np.zeros((len(blocks), 8), dtype=np.uint8)
    out[:, 0] = high
    out[:, 1] = low
    for i in range(6):
        out[:, 2 + i] = ((bits >> np.uint64(8 * i)) & np.uint64(255)).astype(np.uint8)
    return out.tobytes()


def main():
    if len(sys.argv) not in (4, 5):
        sys.exit(__doc__)
    made = []
    for name, path in zip(NAMES, sys.argv[1:4]):
        a = np.asarray(Image.open(path).convert("L"), dtype=np.float32) / 255.0
        side = min(a.shape)
        a = seamless(a[:side, :side], side // 8)
        # The floor (a generator's "black" is seldom 0: what a fifth of the picture is under) off, the
        # brightest two-thousandth to 1.
        floor = np.percentile(a, 20.0)
        top = np.percentile(a, 99.95)
        a = np.clip((a - floor) / max(top - floor, 1e-3), 0.0, 1.0)
        a = np.asarray(Image.fromarray(a).resize((SIZE, SIZE), Image.LANCZOS), dtype=np.float32).clip(0.0, 1.0)
        data = b""
        level = a
        while level.shape[0] >= 4:
            data += bc4(level)
            # (Kept as square roots of the density, for the dark end's sake; a smaller copy is the root
            # of the mean density, so what is read far off is as much ice as near.)
            n = level.shape[0] // 2
            level = np.sqrt((level * level).reshape(n, 2, n, 2).mean((1, 3)))
        out = f"engine/render/assets/cirrus_{name}.bc4"
        made.append((out, data))
        print(f"{out}: {len(data)} bytes; floor {floor:.3f}, top {top:.3f}, mean {a.mean():.4f}, mean of its square {(a * a).mean():.4f}, clear {(a < 0.02).mean():.2f}")
        if len(sys.argv) == 5:
            Image.fromarray((a * 255).astype(np.uint8)).save(f"{sys.argv[4]}/{name}.png")
    # (All three or none: a picture that fails leaves no half-made set.)
    for out, data in made:
        with open(out, "wb") as f:
            f.write(data)


if __name__ == "__main__":
    main()
