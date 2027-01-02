#!/usr/bin/env python3
"""Mesh memory probe: how much of a streamed world's meshes the editor keeps
in RAM, and whether that grows with the world or with what is near.

    python3 tools/mesh_memory_probe.py <path to giant_editor> [--meshes N] [--triangles T]
        [--materials M] [--radius METRES] [--rest SECONDS] [editor options...]

--radius: the load radius flown with (512 m); --rest: mesh_rest_seconds (10; 0: meshes never rest).
On Linux set MALLOC_MMAP_THRESHOLD_=131072 to see memory given back (glibc keeps it otherwise).

It writes N unique meshes (noisy spheres of about T triangles each, in M
materials: a file of 2 or more is drawn in parts) as .glb files, builds a
world of one mesh per 64 m cell on flat ground, saves it, and opens it again
in a fresh editor. It reports the program's memory before the world opens,
once it has opened and its first cells loaded, and while the camera flies
across the world at 90 m/s (the load radius keeps only the cells near it),
with the meshes' own share of the geometry worked out from their triangles.
Meshes whose memory follows the camera show up as memory that rises and
falls along the flight; meshes kept for the session as memory that is all
there at the open.

On the null device (--backend null --hidden) the memory is what the CPU
keeps, which is what this measures; frame times mean nothing there.
"""
import math
import os
import random
import struct
import sys
import tempfile
import time
import json

from gate_common import Editor

CELL = 64.0


def noisy_sphere_glb(seed, triangles, materials, radius=4.0):
    """A .glb of a bumpy sphere of about `triangles` triangles, split into
    `materials` bands (one primitive and material each); unique by `seed`."""
    rng = random.Random(seed)
    seg = max(8, int(math.sqrt(triangles)))
    rings = max(4, seg // 2)
    bumps = [(rng.uniform(0.5, 3.0), rng.uniform(0.5, 3.0), rng.uniform(0, 6.28), rng.uniform(0.02, 0.12)) for _ in range(4)]
    pos = []
    for r in range(rings + 1):
        v = math.pi * r / rings
        for s in range(seg + 1):
            u = 2.0 * math.pi * s / seg
            k = 1.0
            for a, b, ph, amp in bumps:
                k += amp * math.sin(a * u + ph) * math.sin(b * v)
            pos.append((radius * k * math.sin(v) * math.cos(u), radius * k * math.cos(v) + radius,
                        radius * k * math.sin(v) * math.sin(u)))
    bands = [[] for _ in range(materials)]
    for r in range(rings):
        band = bands[min(materials - 1, r * materials // rings)]
        for s in range(seg):
            a = r * (seg + 1) + s
            b = a + seg + 1
            band.append((a, b, a + 1))
            band.append((a + 1, b, b + 1))
    # Smooth normals and uvs, as a real asset has: without normals a glTF is flat shaded, and
    # every triangle then has three vertices of its own (three times the memory of a real rock).
    normals = [(0.0, 0.0, 0.0)] * len(pos)
    for tris in bands:
        for a, b, c in tris:
            pa, pb, pc = pos[a], pos[b], pos[c]
            e1 = [pb[k] - pa[k] for k in range(3)]
            e2 = [pc[k] - pa[k] for k in range(3)]
            n = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0])
            for i in (a, b, c):
                normals[i] = tuple(normals[i][k] + n[k] for k in range(3))
    def unit(n):
        length = math.sqrt(sum(x * x for x in n)) or 1.0
        return tuple(x / length for x in n)
    normals = [unit(n) for n in normals]
    uvs = [(s / seg, r / rings) for r in range(rings + 1) for s in range(seg + 1)]
    p = b"".join(struct.pack("<3f", *q) for q in pos)
    nb = b"".join(struct.pack("<3f", *q) for q in normals)
    ub = b"".join(struct.pack("<2f", *q) for q in uvs)
    views = [{"buffer": 0, "byteOffset": 0, "byteLength": len(p)},
             {"buffer": 0, "byteOffset": len(p), "byteLength": len(nb)},
             {"buffer": 0, "byteOffset": len(p) + len(nb), "byteLength": len(ub)}]
    accessors = [{"bufferView": 0, "componentType": 5126, "count": len(pos), "type": "VEC3",
                  "min": [min(q[k] for q in pos) for k in range(3)], "max": [max(q[k] for q in pos) for k in range(3)]},
                 {"bufferView": 1, "componentType": 5126, "count": len(pos), "type": "VEC3"},
                 {"bufferView": 2, "componentType": 5126, "count": len(pos), "type": "VEC2"}]
    body = p + nb + ub
    prims = []
    for m, tris in enumerate(bands):
        t = b"".join(struct.pack("<3I", *q) for q in tris)
        views.append({"buffer": 0, "byteOffset": len(body), "byteLength": len(t)})
        accessors.append({"bufferView": len(views) - 1, "componentType": 5125, "count": len(tris) * 3, "type": "SCALAR"})
        prims.append({"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": len(accessors) - 1, "material": m})
        body += t
    gltf = {"asset": {"version": "2.0"}, "buffers": [{"byteLength": len(body)}], "bufferViews": views,
            "accessors": accessors, "materials": [{"name": f"band{m}"} for m in range(materials)],
            "meshes": [{"name": f"rock{seed}", "primitives": prims}],
            "nodes": [{"name": f"rock{seed}", "mesh": 0}], "scenes": [{"nodes": [0]}], "scene": 0}
    text = json.dumps(gltf, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    body += b"\0" * (-len(body) % 4)
    total = 12 + 8 + len(text) + 8 + len(body)
    return (struct.pack("<3I", 0x46546C67, 2, total) + struct.pack("<2I", len(text), 0x4E4F534A) + text
            + struct.pack("<2I", len(body), 0x004E4942) + body), sum(len(b) for b in bands)


def take(arg, default):
    if arg in sys.argv:
        i = sys.argv.index(arg)
        value = int(sys.argv[i + 1])
        del sys.argv[i:i + 2]
        return value
    return default


def memory(editor, label):
    """The program's private memory and memory in RAM (MB), as the OS counts them."""
    totals = editor.tool("take_snapshot", {"label": label, "largest": 0})["totals"]

    def mb(name):
        v = totals.get(name, 0)
        v = v.get("bytes", 0) if isinstance(v, dict) else v
        return v / 1048576.0
    return mb("program memory (private)"), mb("program memory (in RAM)")


def close(editor):
    """Quits the editor (so a memory profiler around it writes its report), killed if it will not."""
    try:
        editor.tool("quit_editor")
        editor.process.wait(timeout=600)
    except Exception:
        editor.process.kill()


def wait_loaded(editor, frames):
    world = None
    for _ in range(max(frames // 10, 1)):
        world = editor.tool("get_world")
        if world["reading"] == 0 and world["waiting"] == 0:
            return world, True
        editor.hover(10)
    return world, False


def main() -> int:
    count = take("--meshes", 400)
    triangles = take("--triangles", 20000)
    materials = take("--materials", 1)
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    rest = take("--rest", 10)
    load_radius = take("--radius", 512)
    executable, options = sys.argv[1], sys.argv[2:]
    side = int(math.ceil(math.sqrt(count)))
    half = side * CELL / 2.0
    folder = tempfile.TemporaryDirectory()
    failures = []
    began = time.monotonic()
    files = []
    made = 0
    for i in range(count):
        data, tris = noisy_sphere_glb(1000 + i, triangles, materials)
        path = os.path.join(folder.name, f"rock{i:05d}.glb")
        with open(path, "wb") as f:
            f.write(data)
        files.append(path)
        made += tris
    print(f"mesh_memory_probe: {count} unique meshes of about {made // count} triangles in {materials} "
          f"material(s), {made / 1e6:.1f} million triangles, one per cell over {side} x {side} cells "
          f"({side * CELL / 1000:.1f} km a side); written in {time.monotonic() - began:.0f} s")
    world_folder = os.path.join(folder.name, "world")

    # 1. The world, built and saved.
    editor = Editor(executable, options, "mesh_memory_probe", timeout=3600)
    try:
        tool = editor.tool
        tool("new_scene")
        tool("create_terrain", {"from": [-half, -half], "to": [half - 1.0, half - 1.0], "height": 0.0})
        entities = []
        for i, path in enumerate(files):
            tool("import_mesh", {"path": path})
            x = -half + (i % side + 0.5) * CELL
            z = -half + (i // side + 0.5) * CELL
            entities.append({"mesh": path, "position": [x, 0.0, z]})
            if len(entities) == 256 or i == len(files) - 1:
                tool("create_entities", {"entities": entities})
                entities = []
        saved = tool("save_world", {"folder": world_folder})
        print(f"mesh_memory_probe: saved {saved['cells']} cells")
    finally:
        close(editor)

    # 2. Opened again in a fresh editor, then flown across.
    editor = Editor(executable, options, "mesh_memory_probe", timeout=3600)
    try:
        tool = editor.tool
        editor.hover(30)
        empty, _ = memory(editor, "empty")
        start = [-half + CELL * 0.5, 30.0, -half + CELL * 0.5]
        tool("set_camera", {"position": start, "look_at": [0.0, 0.0, 0.0]})
        opened_at = time.monotonic()
        tool("open_world", {"folder": world_folder})
        open_s = time.monotonic() - opened_at
        # Meshes nothing near uses rest after `rest` seconds (0: never), cells load within `radius` metres.
        tool("set_world_streaming", {"mesh_rest_seconds": rest, "load_radius": load_radius})
        world, loaded = wait_loaded(editor, 3000)
        if not loaded:
            failures.append("the first cells did not load in 3000 frames")
        at_open, _ = memory(editor, "opened")
        largest = tool("take_snapshot", {"label": "opened rows", "largest": 20})
        for row in largest.get("largest", largest.get("rows_largest", [])):
            print(f"mesh_memory_probe:   held: {row}")
        radius = world.get("streaming", {}).get("load_radius", 0.0)
        print(f"mesh_memory_probe: open_world took {open_s:.1f} s; {world['loaded']} cells loaded "
              f"(load radius {radius:.0f} m); program memory {empty:.0f} MB empty, {at_open:.0f} MB opened "
              f"({at_open - empty:.0f} MB more, {(at_open - empty) * 1048576 / max(made, 1):.0f} bytes a triangle "
              f"of the world's)")
        # Across the world's diagonal at 90 m/s, 60 frames a second: a stop a frame.
        end = [half - CELL * 0.5, 30.0, half - CELL * 0.5]
        length = math.dist(start, end)
        stops = int(length / 1.5)
        most, least = at_open, at_open
        samples = []
        for stop in range(stops + 1):
            t = stop / max(stops, 1)
            p = [start[k] + (end[k] - start[k]) * t for k in range(3)]
            ahead = [p[0] + 50.0, 20.0, p[2] + 50.0]
            tool("set_camera", {"position": p, "look_at": ahead})
            if stop % 200 == 0 or stop == stops:
                now, _ = memory(editor, f"stop {stop}")
                w = tool("get_world")
                most, least = max(most, now), min(least, now)
                kept = w.get("meshes") or {}
                samples.append((stop, now, w["loaded"], kept.get("resting", 0), kept.get("woken", 0)))
        wait_loaded(editor, 3000)
        if rest > 0:
            editor.hover(int(rest * 60) + 240) # (past the wait: those of the cells left behind rest)
        final, _ = memory(editor, "end")
        w = tool("get_world")
        largest = tool("take_snapshot", {"label": "end rows", "largest": 30})
        for row in largest.get("largest", largest.get("rows_largest", [])):
            print(f"mesh_memory_probe:   held at the end: {row}")
        for stop, mb, cells, resting, woken in samples:
            print(f"mesh_memory_probe:   {stop * 1.5:6.0f} m along: {mb:7.0f} MB, {cells} cells loaded, "
                  f"{resting} meshes resting, {woken} woken so far")
        print(f"mesh_memory_probe: at the end {w['loaded']} cells loaded, meshes: {w.get('meshes')}")
        print(f"mesh_memory_probe: over the flight memory ran {least:.0f} to {most:.0f} MB, {final:.0f} MB at the end")
        # What would be left if meshes followed the loaded cells: their share of the world.
        share = world["loaded"] / max(saved["cells"], 1)
        print(f"mesh_memory_probe: loaded cells are {share * 100:.1f}% of the world's; meshes that followed them "
              f"would keep about that share of the {at_open - empty:.0f} MB")
    finally:
        close(editor)
    for f in failures:
        print("mesh_memory_probe: FAIL: " + f)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
