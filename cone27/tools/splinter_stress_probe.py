#!/usr/bin/env python3
"""Stress probe: wood breaking as wood does. Files that say nothing of breaking but a material's name (a
pole, a leaning trunk, a plank, a beam) are made breakable kits, so the engine cuts them by itself.

Sections (each can be run alone: python splinter_stress_probe.py exe A B):
  A  each cut by its wood: strands, not lumps; a small blow leaves it standing, a big one part way up
     breaks it there: a stump stands, the top comes down
  B  a row of 200 poles blown over at once: frame costs, and all at rest after

One JSON object a step is printed; a failed check makes the exit code 1.
    python splinter_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import base64
import json
import math
import os
import struct
import sys
import tempfile
import time

from gate_common import Editor


def write_wood(path, name, size, lean=0.0, sides=12):
    """A round bar of `size` (thick, tall), leaning `lean` metres at its top; its material says wood."""
    thick, tall = size
    points, faces = [], []
    rings = 9
    for r in range(rings):
        y = tall * r / (rings - 1)
        for s in range(sides):
            a = 2 * math.pi * s / sides
            points.append((thick / 2 * math.cos(a) + lean * y / tall, y, thick / 2 * math.sin(a)))
    points += [(0.0, 0.0, 0.0), (lean, tall, 0.0)]
    for r in range(rings - 1):
        for s in range(sides):
            a, b = r * sides + s, r * sides + (s + 1) % sides
            faces += [(a, a + sides, b + sides), (a, b + sides, b)]
    top = (rings - 1) * sides
    for s in range(sides):
        faces.append((rings * sides, s, (s + 1) % sides))
        faces.append((rings * sides + 1, top + (s + 1) % sides, top + s))
    data = b"".join(struct.pack("<3f", *q) for q in points) + b"".join(struct.pack("<3I", *f) for f in faces)
    split = 12 * len(points)
    low, high = [min(q[i] for q in points) for i in range(3)], [max(q[i] for q in points) for i in range(3)]
    gltf = {
        "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0, "name": name}],
        "materials": [{"name": "oak_wood", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.35, 0.2, 1], "metallicFactor": 0}}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]}],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": len(points), "type": "VEC3", "min": low, "max": high},
                      {"bufferView": 1, "componentType": 5125, "count": 3 * len(faces), "type": "SCALAR"}],
        "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": split}, {"buffer": 0, "byteOffset": split, "byteLength": len(data) - split}],
        "buffers": [{"byteLength": len(data), "uri": "data:application/octet-stream;base64," + base64.b64encode(data).decode()}],
    }
    file = os.path.join(path, name + ".gltf")
    with open(file, "w", encoding="utf-8") as f:
        json.dump(gltf, f)
    return file


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    options, letters = [], []
    for a in sys.argv[2:]:
        if a.startswith("--") or (options and options[-1] == "--backend"):
            options.append(a)
        else:
            letters.append(a)
    sections = letters or ["A", "B"]
    folder = tempfile.mkdtemp(prefix="giant_splinters_")
    editor = Editor(sys.argv[1], options, "splinter_stress_probe", timeout=1800, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []

    def report(row):
        print("splinters:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("splinters: CHECK FAILED", what, flush=True)

    def height(x):
        hit = tool("raycast", {"origin": [x, 60, 0], "direction": [0, -1, 0]})
        return 60 - hit["distance"] if hit["hit"] else 0.0

    tool("create_entity", {"shape": "plane", "scale": [600, 1, 600]})
    tool("simulate", {"on": True})
    kinds = {"pole": (0.25, 8.0, 0.0), "trunk": (0.8, 14.0, 1.2), "post": (0.12, 1.4, 0.0), "mast": (0.4, 24.0, 0.0)}
    made = {}
    for name, (thick, tall, lean) in kinds.items():
        t = time.time()
        r = tool("create_kit", {"name": name, "from_file": write_wood(folder, name, (thick, tall), lean), "breakable": True})
        made[name] = r
        report({"step": f"cut_{name}", "cut": r.get("cut"), "problems": r.get("problems"), "seconds": round(time.time() - t, 2)})
        check((r.get("cut") or {}).get("break_style") == "grain", f"{name}: not cut as wood")

    if "A" in sections:
        for k, (name, (thick, tall, lean)) in enumerate(kinds.items()):
            x = 40.0 * k
            id_ = tool("create_entity", {"kit": name, "position": [x, 0, 0]})["id"]
            tool("step_physics", {"seconds": 0.5})
            at = 0.4 * tall
            here = x + lean * 0.4
            tool("impact", {"point": [here, at, thick], "radius": 1.2 * thick, "impulse": 700})
            tool("step_physics", {"seconds": 2})
            check(height(x + lean * 0.97) > 0.9 * tall or height(x + lean) > 0.9 * tall, f"A: {name}: a small blow brought it down")
            tool("impact", {"point": [here, at, thick], "radius": 2.5 * thick, "impulse": 12000})
            tool("step_physics", {"seconds": 8})
            p = tool("get_physics")
            tops = [height(x + lean * 0.4 * s + d * thick) for s in (0.0, 0.5, 1.0) for d in (-0.3, 0.0, 0.3)]
            report({"step": f"A_{name}", "loose": p["loose_pieces"], "chunks": p.get("chunks"), "stump": round(max(tops), 2), "tall": tall,
                    "active": p.get("active")})
            # (A post's strands reach the ground from where it was struck: it may leave no stump.)
            check((0.1 * tall if tall > 4 else -0.01) < max(tops) < 0.75 * tall, f"A: {name}: {max(tops)} of {tall} m stand")
            tool("delete_entities", {"ids": [id_]})
            tool("simulate", {"on": False})
            tool("simulate", {"on": True})

    if "B" in sections:
        ids = [tool("create_entity", {"kit": "pole", "position": [2.0 * (i % 20) - 20, 0, 2.0 * (i // 20) - 10]})["id"] for i in range(200)]
        tool("step_physics", {"seconds": 1})
        t = time.time()
        tool("impact", {"point": [0, 1, 0], "radius": 30, "impulse": 60000})
        blow = time.time() - t
        worst = 0.0
        for _ in range(60):
            t = time.time()
            tool("step_physics", {"seconds": 1 / 60})
            worst = max(worst, time.time() - t)
        tool("step_physics", {"seconds": 20})
        p = tool("get_physics")
        report({"step": "B_200_poles", "blow_ms": round(blow * 1000, 1), "worst_step_ms": round(worst * 1000, 1), "loose": p["loose_pieces"],
                "rubble": p["rubble"], "active": p.get("active")})
        check(p["loose_pieces"] + p["rubble"] > 1000, "B: the poles stand on")
        check((p.get("active") or 0) < 20, f"B: {p.get('active')} still moving after 20 s")
        tool("delete_entities", {"ids": ids})

    editor.close()
    print("splinters: failures", json.dumps(failures), flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
