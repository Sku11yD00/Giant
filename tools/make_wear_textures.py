#!/usr/bin/env python3
"""Makes the three pictures grime lays on walls (engine/render/assets/wear_*.bc4) from greyscale masks
on black: clinging snow, rain streaks, algae, in that order.

    python3 tools/make_wear_textures.py snow.png streaks.png algae.png [folder for previews]

(The ones in the repository: three masks the owner generated for it, 2026-12-30.)

The pictures repeat as they come (across, the algae up and down too: ask the generator for that). Each is
2048 a side, its mips from 2048 down to 4 the mean, each BC4 (tools/make_cirrus_textures.py's bc4), the
largest first. The snow repeats along the wall alone: its height is
the height up the wall (thick at the bottom, sparse at the top). The streaks all start at the picture's top: they
are cut apart down the dark gaps between them and each moved to a height of its own, so that repeated up a
tall wall they do not start in rows. Needs numpy and Pillow.
"""
import sys

import numpy as np
from PIL import Image

from make_cirrus_textures import SIZE, bc4


def ramp(n):
    r = np.linspace(0.0, 1.0, n, dtype=np.float32)
    return r * r * (3.0 - 2.0 * r)


def scatter_streaks(a, seed=7):
    """Streaks each at a height of its own: cut down the darkest column every 100 to 220 texels."""
    n = a.shape[1]
    column = a.mean(0)
    cuts = [int(np.argmin(column[:200]))]
    while cuts[-1] + 320 < cuts[0] + n:
        near = np.arange(cuts[-1] + 100, cuts[-1] + 220)
        cuts.append(int(near[np.argmin(column[near % n])]))
    rng = np.random.default_rng(seed)
    soft = 6
    out = np.zeros_like(a)
    for k, first in enumerate(cuts):
        last = cuts[k + 1] if k + 1 < len(cuts) else cuts[0] + n
        x = np.arange(first - soft, last + soft)
        w = np.minimum(np.clip((x - (first - soft)) / (2.0 * soft), 0.0, 1.0), np.clip((last + soft - x) / (2.0 * soft), 0.0, 1.0))
        strip = a[:, x % n].copy()
        # (Its head comes in over a hand's width, not in a cut line; its foot ends dark by the picture's own.)
        head = ramp(n // 16)
        strip[: len(head)] *= head[:, None]
        strip[-len(head):] *= head[::-1, None]
        strip = np.roll(strip, int(rng.integers(0, n)), 0)
        out[:, x % n] += strip * w[None, :].astype(np.float32)
    return out


def main():
    if len(sys.argv) not in (4, 5):
        sys.exit(__doc__)
    made = []
    for name, path in zip(("snow", "streaks", "algae"), sys.argv[1:4]):
        a = np.asarray(Image.open(path).convert("L"), dtype=np.float32) / 255.0
        side = min(a.shape)
        a = a[:side, :side]
        floor = np.percentile(a, 20.0)
        a = np.clip((a - floor - 0.01) / max(np.percentile(a, 99.5) - floor - 0.01, 1e-3), 0.0, 1.0)
        a = np.asarray(Image.fromarray(a).resize((SIZE, SIZE), Image.LANCZOS), dtype=np.float32).clip(0.0, 1.0)
        if name == "streaks":
            a = scatter_streaks(a)
        data = b""
        level = a
        while level.shape[0] >= 4:
            data += bc4(level)
            n = level.shape[0] // 2
            level = level.reshape(n, 2, n, 2).mean((1, 3))
        made.append((f"engine/render/assets/wear_{name}.bc4", data))
        rows = a.mean(1)
        print(f"wear_{name}: {len(data)} bytes, mean {a.mean():.3f}, by rows {rows.min():.3f} to {rows.max():.3f}")
        if len(sys.argv) == 5:
            Image.fromarray((np.tile(a, (2, 2)) * 255).astype(np.uint8)).resize((1400, 1400), Image.LANCZOS).save(f"{sys.argv[4]}/{name}.png")
    # (All three or none: a picture that fails leaves no half-made set.)
    for out, data in made:
        with open(out, "wb") as f:
            f.write(data)


if __name__ == "__main__":
    main()
