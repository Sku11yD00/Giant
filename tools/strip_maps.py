"""Turns road textures laid along the image (the road running left to right, a whole road wide) into what a
Giant road samples: along the image's height, its middle at the image's edge. Local test files only.

    python strip_maps.py roadtex roadtex_strip"""
import os
import sys

import numpy as np
from PIL import Image

Image.MAX_IMAGE_PIXELS = None
source, out = sys.argv[1], sys.argv[2]
for name in sorted(os.listdir(source)):
    folder = os.path.join(source, name)
    if not os.path.isdir(folder):
        continue
    os.makedirs(os.path.join(out, name), exist_ok=True)
    for file in sorted(os.listdir(folder)):
        if file.lower() not in ("basecolor.png", "normal.png", "roughness.png", "ao.png"):
            continue
        image = Image.open(os.path.join(folder, file))
        image = image.convert("L" if file.lower() in ("roughness.png", "ao.png") else "RGB")
        a = np.asarray(image)
        a = np.swapaxes(a, 0, 1)
        if file.lower() == "normal.png":  # (turned with its image: right is what was down, up what was left)
            a = np.stack([255 - a[..., 1], 255 - a[..., 0], a[..., 2]], axis=-1)
        a = np.roll(a, a.shape[1] // 2, axis=1)
        Image.fromarray(np.ascontiguousarray(a)).save(os.path.join(out, name, file))
        print(name, file, a.shape)
