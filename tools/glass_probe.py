#!/usr/bin/env python3
"""Glass probe: pictures and cost of glass. Not a gate: it fails nothing, but says what it saw.

    python glass_probe.py giant_editor.exe [width height] [editor options...]

Scenes, on flat ground under a clear sky:
  table   a glass tumbler, a green bottle and a wine glass on a wooden table, a checkerboard and
          coloured fruit behind them (refraction, the cup's far wall, the rim, the thick base),
          by a low morning sun and in shade
  windows a small house: clear, frosted, bronze-tinted and double-glazed windows in wooden
          frames, seen from outside (sky in them), at a glancing angle and from inside looking out
  tower   a glass-fronted tower, a glass wall inside behind its panes (glass seen through glass),
          filling the screen: the GPU's passes timed with glass on and off in turns
  cups    400 tumblers on tables, timed the same way
  parts   the tower face again: the glass pass timed with one part of its lighting off at a time
          (voxel reflections, bounce light, shadows, the sky's air, lamps), to see what it spends on
  mirrors a bathroom with a wall mirror over a basin and a gym wall of mirrors: pictures, and the GPU's
          passes timed with planar reflections on and off
  stress  (only when named) trying to break glass: the tower worn to the full and clean, timed with grime
          on and off; worn panes close, at 3 m and 30 m (twice, 2 cm apart, to see shimmer); rain, snow
          and night through windows; a 400 x 200 m pane, a 4 mm bead, glass 3 km off, the camera 1 cm
          from a pane and inside a glass box; a city of 6,000 panes; 2,000 cups each worn differently
          (as many materials); a cup's wear changed every frame and glass switched on and off every
          frame (worst frames told)
  coated  five panes coated 0 to 1 (their metallic) before a red bar, a green wall behind the viewer:
          face on, at a glance and from behind (how much each mirrors and lets through), and the cost
  sharp   a shop window with coloured things on the street before it, seen along the pane, with
          windows mirroring the street (glass_reflections) on and off, and their cost there and on the tower
  frost   a clean pane frosted 0.45, 0.7 and 1 (its feathers) at 30 cm, 1.5 m and 6 m, and its cost
  facade  a modular building of 96 wall pieces with 192 windows: its windows mirroring the street, on and
          off, and the cost from the street, looking up and from 40 m
  shards  (only when named) broken glass on the ground: a window pane, the bathroom mirror and a glass
          slab on a table made breakable and struck; pictures of the shards lying there (do they
          reflect the sky, the room?) close, at 3 m and from above, and the frame's cost with them

Pictures go to screenshots/glass_<view>.png next to the editor; the window is sized to width x height
(default 3840 2160). GLASS_ONLY: scene names, comma separated. GLASS_ROUNDS: timing rounds (default 3).
"""
import json
import math
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import set_resolution  # noqa: E402

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

GROUND = 10.0
TABLE_TOP = GROUND + 0.75


def lathe_glb(path, profile, segments=64, name="Vessel"):
    """A GLB of a turned shape: `profile` is (radius, height) points from the outside's foot round the
    rim to the inside's floor; smooth normals around, and across the profile."""
    pos, nrm, tris = [], [], []
    count = len(profile)
    # The profile's normals: square to its runs, averaged at each point, pointing out of the solid.
    run_n = []
    for k in range(count - 1):
        (r0, y0), (r1, y1) = profile[k], profile[k + 1]
        dr, dy = r1 - r0, y1 - y0
        length = math.hypot(dr, dy) or 1.0
        run_n.append((dy / length, -dr / length))  # (radial, up)
    for k in range(count):
        a = run_n[max(k - 1, 0)]
        b = run_n[min(k, count - 2)]
        nr, ny = a[0] + b[0], a[1] + b[1]
        length = math.hypot(nr, ny) or 1.0
        nr, ny = nr / length, ny / length
        r, y = profile[k]
        for s in range(segments + 1):
            t = 2.0 * math.pi * s / segments
            c, si = math.cos(t), math.sin(t)
            pos.append((r * c, y, r * si))
            nrm.append((nr * c, ny, nr * si))
    ring = segments + 1
    for k in range(count - 1):
        for s in range(segments):
            a, b = k * ring + s, k * ring + s + 1
            c, d = a + ring, b + ring
            tris += [(a, c, b), (b, c, d)]
    # The foot's disc and the inside floor's (the profile starts and ends on the axis).
    p = b"".join(struct.pack("<3f", *q) for q in pos)
    n = b"".join(struct.pack("<3f", *q) for q in nrm)
    t = b"".join(struct.pack("<3I", *q) for q in tris)
    views, accessors, blob = [], [], b""
    for data, kind, count_of in ((p, "VEC3", len(pos)), (n, "VEC3", len(pos)), (t, "SCALAR", len(tris) * 3)):
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)})
        acc = {"bufferView": len(views) - 1, "componentType": 5126 if kind == "VEC3" else 5125, "count": count_of, "type": kind}
        if data is p:
            acc["min"] = [min(q[i] for q in pos) for i in range(3)]
            acc["max"] = [max(q[i] for q in pos) for i in range(3)]
        accessors.append(acc)
        blob += data
    gltf = {"asset": {"version": "2.0"}, "buffers": [{"byteLength": len(blob)}], "bufferViews": views,
            "accessors": accessors, "materials": [{"name": name + "_Glass"}],
            "meshes": [{"name": name, "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2, "material": 0}]}],
            "nodes": [{"name": name, "mesh": 0}], "scenes": [{"nodes": [0]}], "scene": 0}
    text = json.dumps(gltf, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    blob += b"\0" * (-len(blob) % 4)
    total = 12 + 8 + len(text) + 8 + len(blob)
    with open(path, "wb") as f:
        f.write(struct.pack("<3I", 0x46546C67, 2, total) + struct.pack("<2I", len(text), 0x4E4F534A) + text
                + struct.pack("<2I", len(blob), 0x004E4942) + blob)
    return path.replace("\\", "/")


def tumbler():
    """8.5 cm across, 10 cm high, walls 2.5 mm, a 9 mm base."""
    r, h, wall, base = 0.0425, 0.10, 0.0025, 0.009
    out = [(0.0, 0.0), (r - 0.004, 0.0), (r - 0.001, 0.001), (r, 0.004)]
    out += [(r + 0.002 * (y / h), y) for y in (0.02, 0.05, 0.08)]
    out += [(r + 0.002, h - 0.001), (r + 0.002 - wall / 2, h), (r + 0.002 - wall, h - 0.001)]
    out += [(r - wall + 0.002 * (y / h), y) for y in (0.08, 0.05, 0.02)]
    out += [(r - wall - 0.001, base + 0.002), (r - wall - 0.004, base), (0.0, base)]
    return out


def bottle():
    """A wine bottle: 7.5 cm across, 30 cm high, a 3 mm wall."""
    r, wall = 0.0375, 0.003
    outer = [(0.0, 0.004), (r - 0.006, 0.0), (r, 0.006), (r, 0.19), (r * 0.8, 0.215), (r * 0.5, 0.235),
             (0.0145, 0.25), (0.0145, 0.29), (0.016, 0.292), (0.016, 0.30)]
    inner = [(0.0145 - wall, 0.30), (0.0145 - wall, 0.25), (r * 0.5 - wall, 0.235), (r * 0.8 - wall, 0.215),
             (r - wall, 0.19), (r - wall, 0.012), (0.0, 0.02)]
    return outer + [(0.0125, 0.30)] + inner


def wine_glass():
    """A stemmed glass: foot 7 cm, stem 8 cm, bowl 8.5 cm across, 21 cm high."""
    return [(0.0, 0.0), (0.035, 0.0), (0.035, 0.002), (0.006, 0.006), (0.0035, 0.015), (0.0035, 0.085),
            (0.012, 0.095), (0.034, 0.12), (0.042, 0.16), (0.038, 0.21), (0.0368, 0.21), (0.0408, 0.16),
            (0.0328, 0.121), (0.0115, 0.098), (0.0, 0.094)]


def cube(name, at, size, color, roughness=0.8, surface="standard", **more):
    return {"name": name, "shape": "cube", "position": [round(v, 4) for v in at],
            "scale": [round(v, 4) for v in size], "base_color": color, "roughness": roughness,
            "surface": surface, **more}


def pane(name, at, size, color=(0.96, 0.98, 0.97), roughness=0.02, refraction=0.05, yaw=0.0, wear=None):
    out = {"name": name, "shape": "cube", "position": [round(v, 4) for v in at], "scale": list(size),
           "rotation": {"yaw": yaw}, "base_color": list(color), "roughness": roughness, "glass": True,
           "refraction": refraction, "surface": "glass", "body": "none"}
    if wear is not None:
        out["grime"] = {"smudges": wear, "prints": wear, "dust": wear, "spots": wear}
    return out


def fresh(tool, hours):
    tool("new_scene")
    tool("create_terrain", {"from": [-128, -128], "to": [127, 127], "samples": 64, "height": GROUND})
    tool("set_terrain_material", {"base_color": [0.28, 0.3, 0.2], "roughness": 0.95})
    try:
        tool("set_weather", {"preset": "clear", "changes": 0})
    except RuntimeError:
        pass
    tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 40})


def table_scene(tool, folder):
    files = {"tumbler": lathe_glb(os.path.join(folder, "tumbler.glb"), tumbler(), name="Tumbler"),
             "bottle": lathe_glb(os.path.join(folder, "bottle.glb"), bottle(), name="Bottle"),
             "wine": lathe_glb(os.path.join(folder, "wine.glb"), wine_glass(), name="Wine")}
    things = [cube("table", (0, TABLE_TOP - 0.03, 0), (1.6, 0.06, 0.9), [0.36, 0.22, 0.12], 0.55, "wood")]
    for x in (-0.7, 0.7):
        for z in (-0.38, 0.38):
            things.append(cube("leg", (x, GROUND + 0.36, z), (0.06, 0.72, 0.06), [0.36, 0.22, 0.12], 0.6, "wood"))
    # A checkerboard standing behind (5 cm squares), coloured fruit and a lit wall further back.
    for i in range(12):
        for j in range(8):
            c = [0.85, 0.85, 0.82] if (i + j) % 2 == 0 else [0.04, 0.04, 0.04]
            things.append(cube("check", (-0.3 + 0.05 * i + 0.025, TABLE_TOP + 0.025 + 0.05 * j, -0.3),
                               (0.05, 0.05, 0.01), c, 0.6, body="none"))
    for k, (x, z, col) in enumerate(((0.42, -0.1, [0.6, 0.05, 0.03]), (0.5, 0.05, [0.85, 0.65, 0.05]), (-0.45, -0.12, [0.15, 0.4, 0.05]))):
        things.append({"name": f"fruit{k}", "shape": "sphere", "position": [x, TABLE_TOP + 0.04, z],
                       "scale": [0.08, 0.08, 0.08], "base_color": col, "roughness": 0.4, "body": "none"})
    things.append(cube("wall", (0, GROUND + 1.5, -1.6), (4.0, 3.0, 0.2), [0.7, 0.66, 0.6], 0.9, "concrete"))
    vessels = [("tumbler", (0.0, 0.05), [0.97, 0.99, 0.98], 0.02, 0.5),
               ("wine", (-0.18, 0.02), [0.98, 0.99, 0.99], 0.01, 0.5),
               ("bottle", (0.2, -0.08), [0.25, 0.5, 0.2], 0.03, 0.5),
               ("tumbler", (0.12, 0.17), [0.95, 0.97, 0.96], 0.35, 0.5)]  # (a frosted one)
    for k, (kind, (x, z), col, rough, refr) in enumerate(vessels):
        things.append({"name": f"{kind}{k}", "mesh": files[kind], "position": [x, TABLE_TOP, z], "base_color": col,
                       "roughness": rough, "glass": True, "refraction": refr, "surface": "glass", "body": "none"})
    tool("create_entities", {"entities": things})
    return files


def house_scene(tool):
    """A 6 x 4 m room, 3 m high, open at the back for light: four windows in its front wall."""
    things, wall, t = [], [0.75, 0.72, 0.66], 0.25
    z = 0.0
    things.append(cube("floor", (0, GROUND + 0.05, -2), (6.4, 0.1, 4.4), [0.4, 0.3, 0.2], 0.6, "wood"))
    things.append(cube("roof", (0, GROUND + 3.1, -2), (6.4, 0.2, 4.4), wall, 0.9, "concrete"))
    things.append(cube("left", (-3.1, GROUND + 1.5, -2), (t, 3.0, 4.4), wall, 0.9, "concrete"))
    things.append(cube("right", (3.1, GROUND + 1.5, -2), (t, 3.0, 4.4), wall, 0.9, "concrete"))
    things.append(cube("back", (0, GROUND + 1.5, -4.1), (6.4, 3.0, t), wall, 0.9, "concrete"))
    # Front wall: piers, sill and head around four openings 1 m wide, 1.4 m high, sill at 0.9 m.
    xs = [-2.25, -0.75, 0.75, 2.25]
    things.append(cube("sill", (0, GROUND + 0.45, z), (6.4, 0.9, t), wall, 0.9, "concrete"))
    things.append(cube("head", (0, GROUND + 2.65, z), (6.4, 0.9, t), wall, 0.9, "concrete"))
    for px in (-3.0, -1.5, 0.0, 1.5, 3.0):
        things.append(cube("pier", (px, GROUND + 1.6, z), (0.5, 1.4, t), wall, 0.9, "concrete"))
    frame = [0.92, 0.9, 0.85]
    kinds = [("clear", [0.96, 0.98, 0.97], 0.02, False), ("frosted", [0.95, 0.97, 0.96], 0.5, False),
             ("bronze", [0.55, 0.42, 0.3], 0.03, False), ("double", [0.96, 0.98, 0.97], 0.02, True)]
    for x, (kind, col, rough, double) in zip(xs, kinds):
        for dx in (-0.48, 0.48):
            things.append(cube("frame", (x + dx, GROUND + 1.6, z), (0.04, 1.4, 0.08), frame, 0.5, "wood"))
        for y in (0.92, 2.28):
            things.append(cube("frame", (x, GROUND + y, z), (1.0, 0.04, 0.08), frame, 0.5, "wood"))
        things.append(cube("bar", (x, GROUND + 1.6, z), (0.92, 0.03, 0.06), frame, 0.5, "wood"))
        offsets = (-0.012, 0.012) if double else (0.0,)
        for k, dz in enumerate(offsets):
            things.append(pane(f"{kind}{k}", (x, GROUND + 1.6, z + dz), (0.92, 1.32, 0.006), col, rough))
    # Inside: a table, a chair-ish block and a red lamp shade; outside: a tree-ish post and a bench.
    things.append(cube("table_in", (0.5, GROUND + 0.4, -1.5), (1.2, 0.8, 0.7), [0.45, 0.3, 0.15], 0.6, "wood"))
    things.append({"name": "shade", "shape": "sphere", "position": [-1.0, GROUND + 1.2, -2.5], "scale": [0.4, 0.4, 0.4],
                   "base_color": [0.7, 0.08, 0.05], "roughness": 0.5})
    things.append(cube("post", (-4.5, GROUND + 2.0, 6.0), (0.3, 4.0, 0.3), [0.3, 0.2, 0.12], 0.8, "wood"))
    things.append(cube("bench", (2.5, GROUND + 0.25, 5.0), (2.0, 0.5, 0.5), [0.2, 0.3, 0.6], 0.5))
    tool("create_entities", {"entities": things})


def tower_scene(tool, wear=None):
    """A glass-fronted tower 30 m wide, 20 storeys, panes 1.5 x 3.5 m in thin mullions, an inner
    glass wall 4 m behind its front, a lit floor slab every storey."""
    things, width, storeys = [], 30.0, 20
    z = 0.0
    for s in range(storeys):
        y = GROUND + 3.75 * s
        things.append(cube("slab", (0, y + 0.1, -6), (width, 0.2, 12.0), [0.55, 0.55, 0.52], 0.8, "concrete"))
        for i in range(20):
            x = -width / 2 + 1.5 * i + 0.75
            things.append(pane("front", (x, y + 2.0, z), (1.46, 3.5, 0.012), [0.75, 0.82, 0.85], 0.02, 0.03, wear=wear))
            if i % 2 == 0:
                things.append(pane("inner", (x + 0.75, y + 2.0, z - 4.0), (2.96, 3.5, 0.012), [0.95, 0.97, 0.96], 0.03, 0.03))
            things.append(cube("mullion", (x - 0.75, y + 2.0, z + 0.03), (0.04, 3.55, 0.08), [0.2, 0.2, 0.22], 0.4, "metal", metallic=1.0))
        things.append(cube("desk", (0, y + 0.6, -7), (20.0, 0.8, 1.0), [0.5, 0.35, 0.2], 0.6, "wood"))
    things.append(cube("core", (0, GROUND + 37.5, -11.5), (width, 75.0, 1.0), [0.5, 0.48, 0.45], 0.9, "concrete"))
    tool("create_entities", {"entities": things})


def cups_scene(tool, files):
    things = []
    for i in range(10):
        for j in range(5):
            x, z = -9.0 + 2.0 * i, -2.0 - 2.0 * j
            things.append(cube("t", (x, TABLE_TOP - 0.03, z), (1.6, 0.06, 0.9), [0.36, 0.22, 0.12], 0.55, "wood"))
            for k in range(8):
                things.append({"name": "c", "mesh": files["tumbler"], "position": [x - 0.6 + 0.17 * k, TABLE_TOP, z + (0.15 if k % 2 else -0.15)],
                               "base_color": [0.97, 0.99, 0.98], "roughness": 0.02, "glass": True, "refraction": 0.5,
                               "surface": "glass", "body": "none"})
    tool("create_entities", {"entities": things})


def mirrors_scene(tool):
    """A room 5 x 4 m, 2.8 m high, lit by its open side: a 1.2 x 0.9 m mirror over a basin on its back
    wall, a red and a blue column and a lamp before it; beside it a gym room, its 8 m wall all mirror."""
    wall, t, things = [0.8, 0.78, 0.74], 0.2, []
    things.append(cube("floor", (0, GROUND + 0.05, -2), (5.4, 0.1, 4.4), [0.35, 0.33, 0.3], 0.4, "stone"))
    things.append(cube("ceiling", (0, GROUND + 2.9, -2), (5.4, 0.2, 4.4), wall, 0.9, "concrete"))
    things.append(cube("back", (0, GROUND + 1.4, -4.1), (5.4, 2.8, t), [0.2, 0.35, 0.4], 0.5, "stone"))
    for x in (-2.6, 2.6):
        things.append(cube("side", (x, GROUND + 1.4, -2), (t, 2.8, 4.4), wall, 0.9, "concrete"))
    things.append({**cube("mirror", (0, GROUND + 1.6, -3.99), (1.2, 0.9, 0.02), [0.92, 0.92, 0.92], 0.03, "glass", metallic=1.0),
                   "mirror": {"on": True, "offset": [0, 0, 0.5]}})
    things.append(cube("basin", (0, GROUND + 0.85, -3.75), (0.7, 0.15, 0.45), [0.92, 0.92, 0.9], 0.15, "stone"))
    things.append(cube("red", (-0.9, GROUND + 0.9, -1.0), (0.3, 1.8, 0.3), [0.7, 0.08, 0.05], 0.5))
    things.append(cube("blue", (0.9, GROUND + 0.6, -0.6), (0.3, 1.2, 0.3), [0.05, 0.15, 0.7], 0.5))
    things.append({"name": "lamp", "shape": "sphere", "position": [0.0, GROUND + 2.6, -1.5], "scale": [0.25, 0.25, 0.25],
                   "base_color": [1, 0.9, 0.7], "emissive": [8, 7, 5], "roughness": 0.5, "body": "none"})
    # The gym: 8 m of mirror on its back wall, 2 m high.
    gx = 12.0
    things.append(cube("gym_floor", (gx, GROUND + 0.05, -3), (9.0, 0.1, 6.4), [0.3, 0.2, 0.12], 0.5, "wood"))
    things.append(cube("gym_back", (gx, GROUND + 1.5, -6.1), (9.0, 3.0, t), wall, 0.9, "concrete"))
    things.append({**cube("gym_mirror", (gx, GROUND + 1.3, -5.99), (8.0, 2.0, 0.02), [0.93, 0.93, 0.93], 0.03, "glass", metallic=1.0),
                   "mirror": {"on": True, "offset": [0, 0, 0.5]}})
    for k in range(6):
        things.append(cube("rack", (gx - 3.5 + 1.4 * k, GROUND + 0.5, -4.5), (0.6, 1.0, 0.4), [0.15, 0.15, 0.17], 0.35, "metal", metallic=1.0))
    tool("create_entities", {"entities": things})


def shards_scene(editor, tool, shot, rounds):
    """A window pane in a frame, the bathroom mirror and a glass slab on a table, all made breakable as
    glass, struck, and their shards looked at where they lie."""
    things = [cube("floor", (0, GROUND + 0.05, 0), (12.0, 0.1, 8.0), [0.35, 0.33, 0.3], 0.6, "stone")]
    # (Fixed bodies: what does not collide is left as it is by make_breakable.)
    things.append({**pane("window", (-3.0, GROUND + 1.5, 0.0), (1.4, 1.2, 0.008)), "body": "fixed"})
    things.append({**cube("mirror", (0.0, GROUND + 1.5, -1.0), (1.2, 0.9, 0.02), [0.92, 0.92, 0.92], 0.03, "glass", metallic=1.0),
                   "mirror": {"on": True, "offset": [0, 0, 0.5]}})
    things.append(cube("back", (0.0, GROUND + 1.4, -1.12), (3.0, 2.8, 0.2), [0.2, 0.35, 0.4], 0.5, "stone"))
    things.append(cube("table", (3.0, GROUND + 0.75, 0.0), (1.2, 0.05, 0.8), [0.5, 0.32, 0.18], 0.6, "wood"))
    things.append({**pane("slab", (3.0, GROUND + 0.9, 0.0), (0.4, 0.25, 0.01)), "body": "fixed"})
    things.append(cube("red", (-1.2, GROUND + 0.9, 1.5), (0.3, 1.8, 0.3), [0.7, 0.08, 0.05], 0.5))
    made = tool("create_entities", {"entities": things})
    ids = made.get("ids") or [e.get("id") for e in made.get("entities", [])]
    names = [t["name"] for t in things]
    glass = [i for i, n in zip(ids, names) if n in ("window", "mirror", "slab")]
    out = tool("make_breakable", {"ids": glass, "surface": "glass"})
    print(f"glass_probe: shards: make_breakable {json.dumps(out)[:300]}", flush=True)
    editor.hover(120)
    shot("shards_before", (0.0, GROUND + 1.6, 3.5), (0.0, GROUND + 1.0, -1.0))
    tool("simulate", {"on": True})
    editor.hover(30)
    for label, at in (("window", (-3.0, GROUND + 1.5, 0.05)), ("mirror", (0.0, GROUND + 1.5, -0.95)),
                      ("slab", (3.0, GROUND + 0.9, 0.05))):
        hit = tool("impact", {"point": list(at), "radius": 0.8, "impulse": 4.0e3})
        print(f"glass_probe: shards: struck the {label}: {json.dumps(hit)[:200]}", flush=True)
        editor.hover(20)
    editor.hover(400)  # (lying still)
    shot("shards_room", (0.0, GROUND + 1.6, 3.5), (0.0, GROUND + 0.3, -0.5), 30)
    shot("shards_window_close", (-3.0, GROUND + 0.6, 1.2), (-3.0, GROUND, -0.2), 30)
    shot("shards_mirror_close", (0.0, GROUND + 0.6, 0.6), (0.0, GROUND, -0.9), 30)
    shot("shards_above", (0.0, GROUND + 4.0, 1.0), (0.0, GROUND, -0.2), 30)
    shot("shards_low_sun", (2.0, GROUND + 0.4, 2.0), (-1.0, GROUND, -0.5), 30)
    timed(editor, tool, "shards lying on the floor", rounds)
    tool("set_render_settings", {"reflections": False})
    shot("shards_mirror_close_no_voxel_reflections", (0.0, GROUND + 0.6, 0.6), (0.0, GROUND, -0.9), 30)
    tool("set_render_settings", {"reflections": True})
    tool("simulate", {"on": False})


def worst_frames(editor, tool, label, frames, each):
    """Calls each(frame) before each of `frames` frames; tells the median, 99th percentile and worst."""
    recorded = editor.begin_frames()
    times = []
    for k in range(frames):
        each(k)
        editor.call("ping")  # (a frame)
        if k % 100 == 99 or k == frames - 1:
            times, recorded = editor.read_frames(times, recorded)
    if times:
        t = sorted(times)
        print(f"glass_probe: {label}: {len(t)} frames, median {t[len(t) // 2]:.2f} ms, 99th {t[int(len(t) * 0.99)]:.2f} ms, "
              f"worst {t[-1]:.2f} ms", flush=True)


def stress(editor, tool, shot, rounds, files):
    def step(label, fn):
        try:
            fn()
        except Exception as e:  # (one experiment failing must not stop the rest: told)
            print(f"glass_probe: stress: {label} FAILED: {e}", flush=True)

    def worn_tower():
        for wear, name in ((0.0, "clean"), (1.0, "worn to the full")):
            fresh(tool, 15.0)
            tower_scene(tool, wear)
            tool("set_render_settings", {"auto_exposure": False})
            tool("set_camera", {"position": [0.0, GROUND + 9.0, 7.0], "look_at": [0.0, GROUND + 9.0, 0.0]})
            editor.hover(200)
            timed(editor, tool, f"stress: tower face {name}", rounds, "grime")
        y = GROUND + 9.0  # (the full wear standing, built last)
        tool("set_render_settings", {"auto_exposure": True})  # (the rooms behind are dark: the wear would not show)
        editor.hover(200)
        for name, d in (("close", 0.3), ("3m", 3.0), ("30m", 30.0)):
            shot(f"stress_worn_{name}", (0.3, y + 0.1, d), (0.3, y, 0.0))
            if name != "close":
                shot(f"stress_worn_{name}_b", (0.32, y + 0.1, d), (0.32, y, 0.0), 10)
    step("worn tower", worn_tower)

    def weather():
        fresh(tool, 11.0)
        house_scene(tool)
        tool("set_render_settings", {"auto_exposure": True})
        editor.hover(200)
        # A skylight (snow lies on it) and a worn pane out in the open beside the house.
        tool("create_entities", {"entities": [pane("skylight", (4.5, GROUND + 1.0, 3.0), (1.2, 0.01, 1.2)),
                                              pane("worn", (-4.5, GROUND + 1.6, 3.0), (1.2, 1.4, 0.01), wear=0.8),
                                              cube("behind_worn", (-4.5, GROUND + 1.6, 2.0), (1.6, 1.8, 0.1), [0.05, 0.05, 0.06], 0.6)]})
        worn_eye, worn_at = (-4.5, GROUND + 1.6, 3.35), (-4.5, GROUND + 1.6, 3.0)
        for preset in ("rain", "snow"):
            tool("set_weather", {"preset": preset, "changes": 0})
            editor.hover(200)
            shot(f"stress_{preset}_out", (0.0, GROUND + 1.6, 6.0), (0.0, GROUND + 1.6, 0.0))
            shot(f"stress_{preset}_in", (0.0, GROUND + 1.6, -3.2), (0.0, GROUND + 1.6, 3.0))
            shot(f"stress_{preset}_close", worn_eye, worn_at)
            if preset == "rain":
                tool("set_render_settings", {"auto_exposure": False})
                tool("set_camera", {"position": list(worn_eye), "look_at": list(worn_at)})
                editor.hover(30)
                timed(editor, tool, "stress: raining on a pane close up", rounds)
                tool("set_render_settings", {"auto_exposure": True})
        tool("set_camera", {"position": [4.5, GROUND + 2.6, 4.2], "look_at": [4.5, GROUND + 1.0, 3.0]})
        editor.hover(30)
        shot("stress_snow_skylight", (4.5, GROUND + 2.6, 4.2), (4.5, GROUND + 1.0, 3.0))
        # What the weather leaves: rinsed, spotted, frost, each on its own (set by hand), then the
        # weather's clock run on so it does it by itself (an hour of rain, a dry day, a cold night).
        for name, ground in (("rinsed", {"rinsed": 1, "spotted": 0, "frost": 0}), ("spotted", {"rinsed": 0, "spotted": 1, "frost": 0}),
                             ("frost", {"rinsed": 0, "spotted": 0, "frost": 1})):
            tool("set_weather", {"preset": "clear", "changes": 0, "wetness": 0, "snow_cover": 0, **ground})
            editor.hover(60)
            shot(f"stress_left_{name}", worn_eye, worn_at)
        tool("set_weather", {"preset": "clear", "changes": 0, "wetness": 0, "snow_cover": 0, "rinsed": 0, "spotted": 0, "frost": 0})
        for name, weather, hours in (("after_rain", {"preset": "rain"}, 1.0), ("dry_day", {"preset": "clear"}, 12.0),
                                     ("cold_night", {"preset": "clear", "temperature": -6}, 1.0)):
            tool("set_weather", {**weather, "changes": 0, "advance_seconds": hours * 3600})
            editor.hover(60)
            g = tool("get_weather").get("ground", {})
            print(f"glass_probe: stress: weather {name}: ground {json.dumps(g)}", flush=True)
            shot(f"stress_by_itself_{name}", worn_eye, worn_at)
        tool("set_weather", {"preset": "clear", "changes": 0, "rinsed": 0, "spotted": 0, "frost": 0})
        tool("set_time", {"on": True, "hours": 23.0, "day": 172, "latitude": 40})
        tool("create_entities", {"entities": [{"name": "lamp_in", "shape": "sphere", "position": [0.0, GROUND + 2.4, -2.0],
                                               "scale": [0.2, 0.2, 0.2], "emissive": [20, 16, 10], "body": "none",
                                               "lamp": {"on": True, "intensity": 4.0, "range": 12.0}}]})
        editor.hover(300)
        shot("stress_night_out", (0.0, GROUND + 1.6, 6.0), (0.0, GROUND + 1.6, 0.0))
    step("weather", weather)

    def extremes():
        fresh(tool, 15.0)
        things = [pane("huge", (0.0, GROUND + 100.0, -300.0), (400.0, 200.0, 0.05)),
                  pane("far", (0.0, GROUND + 50.0, -3000.0), (60.0, 100.0, 0.05)),
                  {"name": "bead", "shape": "sphere", "position": [20.0, TABLE_TOP, 0.0], "scale": [0.004, 0.004, 0.004],
                   "glass": True, "refraction": 0.5, "surface": "glass", "body": "none", "roughness": 0.02},
                  cube("stand", (20.0, TABLE_TOP - 0.03, 0.0), (0.3, 0.06, 0.3), [0.8, 0.2, 0.1], 0.5),
                  pane("touch", (40.0, GROUND + 1.6, 0.0), (2.0, 2.0, 0.01), wear=1.0),
                  cube("behind", (40.0, GROUND + 1.6, -1.0), (2.0, 2.0, 0.1), [0.1, 0.3, 0.8], 0.5)]
        for k, (at, size) in enumerate((((60.0, GROUND + 3.0, 0.0), (4.0, 0.02, 4.0)), ((60.0, GROUND + 1.0, 0.0), (4.0, 0.02, 4.0)),
                                        ((58.0, GROUND + 2.0, 0.0), (0.02, 2.0, 4.0)), ((62.0, GROUND + 2.0, 0.0), (0.02, 2.0, 4.0)),
                                        ((60.0, GROUND + 2.0, -2.0), (4.0, 2.0, 0.02)), ((60.0, GROUND + 2.0, 2.0), (4.0, 2.0, 0.02)))):
            things.append(pane(f"box{k}", at, size))
        tool("create_entities", {"entities": things})
        tool("set_render_settings", {"auto_exposure": True})
        editor.hover(300)
        shot("stress_huge", (0.0, GROUND + 2.0, 60.0), (0.0, GROUND + 60.0, -300.0))
        shot("stress_far", (0.0, GROUND + 30.0, 0.0), (0.0, GROUND + 50.0, -3000.0))
        shot("stress_bead", (20.0, TABLE_TOP + 0.01, 0.06), (20.0, TABLE_TOP, 0.0))
        shot("stress_touch", (40.0, GROUND + 1.6, 0.012), (40.0, GROUND + 1.6, -1.0))
        shot("stress_in_box", (60.0, GROUND + 2.0, 0.0), (61.0, GROUND + 2.2, -1.5))
        tool("set_render_settings", {"auto_exposure": False})
        tool("set_camera", {"position": [0.0, GROUND + 2.0, 60.0], "look_at": [0.0, GROUND + 60.0, -300.0]})
        editor.hover(60)
        timed(editor, tool, "stress: 400 x 200 m pane", rounds)
    step("extremes", extremes)

    def city():
        fresh(tool, 15.0)
        things = []
        for tx in range(10):
            for tz in range(6):
                bx, bz = -90.0 + 20.0 * tx, -20.0 - 20.0 * tz
                for s in range(10):
                    for side in range(10):
                        things.append(pane("p", (bx - 7.5 + 1.5 * side + 0.75, GROUND + 3.5 * s + 1.75, bz), (1.46, 3.4, 0.012),
                                           [0.7, 0.8, 0.85]))
                things.append(cube("core", (bx, GROUND + 17.5, bz - 5.0), (15.0, 35.0, 9.0), [0.5, 0.5, 0.48], 0.9, "concrete"))
        tool("create_entities", {"entities": things})
        tool("set_render_settings", {"auto_exposure": False})
        tool("set_camera", {"position": [0.0, GROUND + 15.0, 60.0], "look_at": [0.0, GROUND + 15.0, -60.0]})
        editor.hover(300)
        shot("stress_city", (0.0, GROUND + 15.0, 60.0), (0.0, GROUND + 15.0, -60.0), 10)
        timed(editor, tool, "stress: city of 6,000 panes", rounds)
    step("city", city)

    def many_materials():
        if not files:
            return
        fresh(tool, 10.0)
        things = []
        for k in range(2000):
            x, z = -22.0 + 0.5 * (k % 90), -2.0 - 0.5 * (k // 90)
            things.append({"name": "c", "mesh": files["tumbler"], "position": [x, GROUND, z], "glass": True, "refraction": 0.05,
                           "surface": "glass", "body": "none", "roughness": 0.02,
                           "grime": {"prints": round((k % 1000) / 1000.0, 3), "smudges": round((k // 1000) * 0.5, 3)}})
        cup_ids = tool("create_entities", {"entities": things}).get("ids", [])
        tool("set_render_settings", {"auto_exposure": False})
        tool("set_camera", {"position": [0.0, GROUND + 2.0, 4.0], "look_at": [0.0, GROUND, -6.0]})
        editor.hover(200)
        lf = editor.last_frame()
        print(f"glass_probe: stress: 2,000 cups each worn its own way: instances {lf.get('instances')}, materials "
              f"{lf.get('materials')}", flush=True)
        worst_frames(editor, tool, "stress: 2,000 differently worn cups, still", 240, lambda k: None)
        ids = cup_ids[:50]
        worst_frames(editor, tool, "stress: 50 cups' fingerprints changed every frame", 240,
                     lambda k: tool("set_entity", {"id": ids[k % len(ids)], "grime": {"prints": (k % 7) / 7.0}}) if ids else None)
        worst_frames(editor, tool, "stress: glass switched on and off every frame", 240,
                     lambda k: tool("set_render_settings", {"glass": k % 2 == 0}))
        tool("set_render_settings", {"glass": True})
    step("many materials", many_materials)


def timed(editor, tool, label, rounds, setting="glass"):
    totals, glass, shading = {True: [], False: []}, {True: [], False: []}, {True: [], False: []}
    for _ in range(rounds):
        for on in (True, False):
            tool("set_render_settings", {setting: on})
            editor.hover(20)
            passes = editor.gpu_passes(40)
            totals[on].append(sum(v for v in passes.values() if isinstance(v, (int, float))))
            glass[on].append(passes.get("glass", 0.0))
            shading[on].append(passes.get("shading", 0.0))
            if on:
                last = passes
    tool("set_render_settings", {setting: True})

    def mid(v):
        return sorted(v)[len(v) // 2]
    print(f"glass_probe: {label}: GPU total {setting} on {mid(totals[True]):.3f} ms, off {mid(totals[False]):.3f} ms "
          f"(difference {mid(totals[True]) - mid(totals[False]):+.3f}); glass pass {mid(glass[True]):.3f} ms; "
          f"shading on {mid(shading[True]):.3f}, off {mid(shading[False]):.3f}", flush=True)
    top = sorted(((v, k) for k, v in last.items() if isinstance(v, (int, float))), reverse=True)[:12]
    print(f"glass_probe: {label}: passes (glass on) " + ", ".join(f"{k} {v:.3f}" for v, k in top), flush=True)
    lf = editor.last_frame()
    print(f"glass_probe: {label}: instances {lf.get('instances')}, triangles {lf.get('triangles')}; "
          f"mirrored view: {json.dumps(lf.get('planar_reflection'))}, its pass {last.get('mirror', 0.0):.3f} ms", flush=True)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    exe, rest = sys.argv[1], sys.argv[2:]
    size = (3840, 2160)
    if len(rest) >= 2 and rest[0].isdigit() and rest[1].isdigit():
        size = (int(rest[0]), int(rest[1]))
        rest = rest[2:]
    only = [s for s in os.environ.get("GLASS_ONLY", "").split(",") if s]
    rounds = max(1, int(os.environ.get("GLASS_ROUNDS", "3")))
    editor = Editor(exe, rest, "glass_probe", timeout=2400)
    tool = editor.tool

    def shot(name, eye, look, settle=60):
        tool("set_camera", {"position": list(eye), "look_at": list(look)})
        editor.hover(settle)
        tool("capture_screenshot", {"max_width": 3840, "file_name": "glass_" + name})
        print(f"glass_probe: picture glass_{name}", flush=True)

    try:
        width, height = set_resolution(editor, *size)
        print(f"glass_probe: {width}x{height} pixels, {tool('get_engine_info')['adapter']}", flush=True)
        with tempfile.TemporaryDirectory() as folder:
            files = None
            if not only or "table" in only or "cups" in only:
                fresh(tool, 8.5)
                files = table_scene(tool, folder)
                tool("set_render_settings", {"auto_exposure": True})
                editor.hover(300)
                if not only or "table" in only:
                    y = TABLE_TOP + 0.08
                    shot("table_front", (0.02, y + 0.03, 0.55), (0.0, y - 0.02, 0.0))
                    shot("table_close", (0.0, y + 0.02, 0.28), (0.0, y - 0.03, 0.05))
                    shot("table_above", (0.05, y + 0.35, 0.45), (0.0, TABLE_TOP, 0.0))
                    shot("table_bottle", (0.25, y + 0.1, 0.3), (0.2, TABLE_TOP + 0.12, -0.08))
                    shot("table_wine", (-0.2, y + 0.06, 0.3), (-0.18, TABLE_TOP + 0.13, 0.02))
                    tool("set_render_settings", {"glass": False})
                    shot("table_front_glass_off", (0.02, y + 0.03, 0.55), (0.0, y - 0.02, 0.0))
                    tool("set_render_settings", {"glass": True})
                    # The far walls (glass_back_walls) off, the same views: a cup a single film.
                    tool("set_render_settings", {"glass_back_walls": False})
                    shot("table_close_no_back", (0.0, y + 0.02, 0.28), (0.0, y - 0.03, 0.05))
                    shot("table_bottle_no_back", (0.25, y + 0.1, 0.3), (0.2, TABLE_TOP + 0.12, -0.08))
                    shot("table_wine_no_back", (-0.2, y + 0.06, 0.3), (-0.18, TABLE_TOP + 0.13, 0.02))
                    tool("set_render_settings", {"glass_back_walls": True})
                    tool("set_camera", {"position": [0.0, y + 0.02, 0.28], "look_at": [0.0, y - 0.03, 0.05]})
                    editor.hover(30)
                    timed(editor, tool, "the table's glasses close up, far walls", rounds, "glass_back_walls")
                    tool("set_time", {"on": True, "hours": 19.6, "day": 172, "latitude": 40})
                    editor.hover(200)
                    shot("table_dusk", (0.02, y + 0.03, 0.55), (0.0, y - 0.02, 0.0))
            if not only or "windows" in only:
                fresh(tool, 11.0)
                house_scene(tool)
                editor.hover(300)
                shot("windows_out", (0.0, GROUND + 1.6, 6.0), (0.0, GROUND + 1.6, 0.0))
                shot("windows_near", (0.0, GROUND + 1.6, 2.2), (0.0, GROUND + 1.6, 0.0))
                shot("windows_glancing", (5.5, GROUND + 1.7, 2.0), (-1.0, GROUND + 1.6, 0.0))
                shot("windows_in", (0.0, GROUND + 1.6, -3.2), (0.0, GROUND + 1.6, 3.0), 150)
                shot("windows_double", (2.25, GROUND + 1.6, 0.8), (2.25, GROUND + 1.6, 0.0))
                tool("set_time", {"on": True, "hours": 17.8, "day": 172, "latitude": 40})
                editor.hover(200)
                shot("windows_evening", (1.0, GROUND + 1.6, 6.0), (0.0, GROUND + 1.6, 0.0))
            if not only or "tower" in only:
                fresh(tool, 15.0)
                tower_scene(tool)
                tool("set_render_settings", {"auto_exposure": False})
                editor.hover(300)
                shot("tower_far", (12.0, GROUND + 20.0, 70.0), (0.0, GROUND + 35.0, 0.0))
                shot("tower_face", (0.0, GROUND + 9.0, 7.0), (0.0, GROUND + 9.0, 0.0))
                timed(editor, tool, "tower face (screen full of glass, glass behind glass)", rounds)
                timed(editor, tool, "tower face, far walls (panes are too large: the second drawing alone)", rounds, "glass_back_walls")
                tool("set_camera", {"position": [-25.0, GROUND + 2.0, 20.0], "look_at": [5.0, GROUND + 30.0, 0.0]})
                editor.hover(60)
                timed(editor, tool, "tower up from the street", rounds)
            if not only or "coated" in only:
                # Five panes in a row before a red column and a back wall, coated 0 to 1 (their metallic),
                # a green column on the viewer's side for them to mirror: looked at face on and at a glance.
                fresh(tool, 14.0)
                things = [cube("floor", (0, GROUND + 0.05, 0), (16.0, 0.1, 12.0), [0.35, 0.33, 0.3], 0.6, "stone"),
                          cube("back", (0, GROUND + 1.5, -3.0), (12.0, 3.0, 0.2), [0.75, 0.72, 0.66], 0.8, "plaster"),
                          cube("red", (0.0, GROUND + 0.9, -1.5), (9.0, 0.5, 0.3), [0.7, 0.08, 0.05], 0.5),
                          cube("green", (0.0, GROUND + 0.9, 3.0), (9.0, 1.8, 0.3), [0.08, 0.6, 0.1], 0.5)]
                for k, coat in enumerate((0.0, 0.15, 0.3, 0.6, 1.0)):
                    things.append({**pane(f"coated {coat}", (-4.0 + 2.0 * k, GROUND + 1.2, 0.0), (1.6, 2.0, 0.008)), "metallic": coat})
                tool("create_entities", {"entities": things})
                tool("set_render_settings", {"auto_exposure": True})
                editor.hover(300)
                shot("coated_front", (0.0, GROUND + 1.4, 2.2), (0.0, GROUND + 1.2, 0.0))
                shot("coated_glance", (-6.5, GROUND + 1.5, 1.2), (2.0, GROUND + 1.2, 0.0))
                shot("coated_behind", (0.0, GROUND + 1.4, -2.0), (0.0, GROUND + 1.2, 0.0))
                timed(editor, tool, "five coated panes", rounds)
            if not only or "sharp" in only:
                # A shop front: a dark room behind a wide window, coloured things on the street before it,
                # seen along the pane so the things and their copies in the glass are both on screen. The
                # same view with glass's sharp reflections off (the voxel cone's soft copy), and the cost
                # there and on the tower's face.
                fresh(tool, 15.0)
                things = [cube("street", (0, GROUND + 0.05, 2.0), (24.0, 0.1, 16.0), [0.3, 0.3, 0.32], 0.7, "stone"),
                          cube("shop back", (0, GROUND + 1.6, -4.0), (8.4, 3.2, 0.2), [0.08, 0.08, 0.09], 0.8, "plaster"),
                          cube("shop left", (-4.2, GROUND + 1.6, -2.0), (0.2, 3.2, 4.2), [0.08, 0.08, 0.09], 0.8, "plaster"),
                          cube("shop right", (4.2, GROUND + 1.6, -2.0), (0.2, 3.2, 4.2), [0.08, 0.08, 0.09], 0.8, "plaster"),
                          cube("shop roof", (0, GROUND + 3.3, -2.0), (8.6, 0.2, 4.4), [0.2, 0.2, 0.2], 0.8, "plaster"),
                          cube("sill", (0, GROUND + 0.3, 0.0), (8.4, 0.5, 0.2), [0.5, 0.48, 0.44], 0.8, "stone"),
                          cube("red post", (-2.0, GROUND + 1.1, 1.6), (0.25, 2.0, 0.25), [0.8, 0.06, 0.04], 0.5),
                          cube("yellow box", (0.2, GROUND + 0.6, 2.2), (1.0, 1.0, 1.0), [0.9, 0.75, 0.05], 0.6),
                          cube("blue van", (2.6, GROUND + 0.9, 3.0), (2.2, 1.6, 1.2), [0.05, 0.2, 0.8], 0.4),
                          cube("white sign", (1.4, GROUND + 2.2, 1.4), (0.8, 0.5, 0.05), [0.95, 0.95, 0.95], 0.6),
                          pane("shop window", (0, GROUND + 1.8, 0.0), (8.2, 2.6, 0.01))]
                tool("create_entities", {"entities": things})
                tool("set_render_settings", {"auto_exposure": True})
                editor.hover(300)
                for on in (True, False):
                    tool("set_render_settings", {"glass_reflections": on})
                    tag = "on" if on else "off"
                    shot(f"sharp_along_{tag}", (-5.5, GROUND + 1.6, 3.2), (1.5, GROUND + 1.4, 0.0))
                    shot(f"sharp_slant_{tag}", (-1.5, GROUND + 1.6, 6.5), (1.0, GROUND + 1.5, 0.0))
                tool("set_render_settings", {"glass_reflections": True})
                tool("set_camera", {"position": [-5.5, GROUND + 1.6, 3.2], "look_at": [1.5, GROUND + 1.4, 0.0]})
                editor.hover(60)
                timed(editor, tool, "shop window, mirrored view", rounds, "glass_reflections")
                fresh(tool, 15.0)
                tower_scene(tool)
                editor.hover(300)
                tool("set_camera", {"position": [0.0, GROUND + 9.0, 7.0], "look_at": [0.0, GROUND + 9.0, 0.0]})
                editor.hover(60)
                timed(editor, tool, "tower face, mirrored view", rounds, "glass_reflections")
                tool("set_camera", {"position": [-25.0, GROUND + 2.0, 20.0], "look_at": [5.0, GROUND + 30.0, 0.0]})
                editor.hover(60)
                timed(editor, tool, "tower up from the street, mirrored view", rounds, "glass_reflections")
            if not only or "facade" in only:
                # A modular building: one wall piece (a kit: plaster round two windows, a dark room's back 3 m
                # behind them, as real windows have: over a bright wall no reflection shows) placed 12 wide and
                # 8 floors high, 192 windows in one face, with coloured things on the street. Its windows
                # mirror the street by themselves; the same with it off, and the cost, close and from afar.
                fresh(tool, 15.0)
                tool("create_kit", {"name": "wall piece", "replace": True, "pieces": [
                    cube("under", (0, 0.375, -0.12), (4.0, 0.75, 0.2), [0.78, 0.74, 0.66], 0.8, "plaster"),
                    cube("over", (0, 2.725, -0.12), (4.0, 0.55, 0.2), [0.78, 0.74, 0.66], 0.8, "plaster"),
                    cube("left pier", (-1.825, 1.6, -0.12), (0.35, 1.7, 0.2), [0.78, 0.74, 0.66], 0.8, "plaster"),
                    cube("middle pier", (0, 1.6, -0.12), (0.7, 1.7, 0.2), [0.78, 0.74, 0.66], 0.8, "plaster"),
                    cube("right pier", (1.825, 1.6, -0.12), (0.35, 1.7, 0.2), [0.78, 0.74, 0.66], 0.8, "plaster"),
                    cube("floor", (0, 0.05, -1.7), (4.0, 0.1, 3.0), [0.25, 0.2, 0.16], 0.8),
                    cube("room", (0, 1.5, -3.2), (4.0, 3.0, 0.1), [0.12, 0.12, 0.14], 0.8),
                    pane("left window", (-1.0, 1.6, 0.0), (1.3, 1.7, 0.012)),
                    pane("right window", (1.0, 1.6, 0.0), (1.3, 1.7, 0.012))]})
                things = [cube("street", (0, GROUND + 0.05, 10.0), (80.0, 0.1, 40.0), [0.3, 0.3, 0.32], 0.7, "stone"),
                          cube("red post", (-3.0, GROUND + 1.6, 3.0), (0.3, 3.0, 0.3), [0.8, 0.06, 0.04], 0.5),
                          cube("yellow box", (1.0, GROUND + 0.8, 4.0), (1.4, 1.4, 1.4), [0.9, 0.75, 0.05], 0.6),
                          cube("blue van", (6.0, GROUND + 1.0, 5.0), (4.5, 1.9, 2.0), [0.05, 0.2, 0.8], 0.4),
                          cube("house across", (0, GROUND + 6.0, 24.0), (30.0, 12.0, 6.0), [0.6, 0.3, 0.25], 0.8, "plaster")]
                for floor in range(8):
                    for bay in range(12):
                        things.append({"kit": "wall piece", "name": f"bay {floor}-{bay}",
                                       "position": [(bay - 5.5) * 4.0, GROUND + 0.1 + floor * 3.0, 0.0]})
                tool("create_entities", {"entities": things})
                tool("set_render_settings", {"auto_exposure": True})
                editor.hover(300)
                for on in (True, False):
                    tool("set_render_settings", {"glass_reflections": on})
                    tag = "on" if on else "off"
                    shot(f"facade_street_{tag}", (-9.0, GROUND + 1.7, 7.0), (4.0, GROUND + 3.0, 0.0))
                    shot(f"facade_up_{tag}", (-14.0, GROUND + 1.7, 5.0), (8.0, GROUND + 16.0, 0.0))
                    # (Along the wall, where glass gives back most of the light: the surest sign of the image.)
                    shot(f"facade_along_{tag}", (-11.0, GROUND + 2.0, 1.2), (3.0, GROUND + 1.9, 0.0))
                    shot(f"facade_far_{tag}", (-20.0, GROUND + 6.0, 18.0), (4.0, GROUND + 9.0, 0.0))
                tool("set_render_settings", {"glass_reflections": True})
                for label, at, to in (("facade from the street", (-9.0, GROUND + 1.7, 7.0), (4.0, GROUND + 3.0, 0.0)),
                                      ("facade looking up", (-14.0, GROUND + 1.7, 5.0), (8.0, GROUND + 16.0, 0.0)),
                                      ("facade from 30 m", (-20.0, GROUND + 6.0, 18.0), (4.0, GROUND + 9.0, 0.0))):
                    tool("set_camera", {"position": list(at), "look_at": list(to)})
                    editor.hover(60)
                    timed(editor, tool, label + ", mirrored view", rounds, "glass_reflections")
            if not only or "frost" in only:
                # Frost's feathers (a picture of window frost, src/frost_map.h): a clean pane in the open before a dark board, frosted 0.45, 0.7 and 1
                # (set by hand), seen at 30 cm, 1.5 m and 6 m, and the cost of a frosted pane close up.
                fresh(tool, 11.0)
                tool("create_entities", {"entities": [cube("ground", (0, GROUND + 0.05, 0), (12.0, 0.1, 12.0), [0.3, 0.3, 0.3], 0.8, "stone"),
                                                      pane("frosted", (0.0, GROUND + 1.6, 0.0), (1.6, 1.6, 0.01)),
                                                      cube("board", (0.0, GROUND + 1.6, -1.0), (2.4, 2.2, 0.1), [0.04, 0.05, 0.08], 0.6)]})
                tool("set_render_settings", {"auto_exposure": True})
                editor.hover(200)
                for amount in (0.45, 0.7, 1.0):
                    tool("set_weather", {"preset": "clear", "changes": 0, "wetness": 0, "snow_cover": 0, "rinsed": 0, "spotted": 0, "frost": amount})
                    editor.hover(60)
                    tag = f"{int(amount * 100)}"
                    shot(f"frost_{tag}_close", (0.0, GROUND + 1.6, 0.3), (0.0, GROUND + 1.6, 0.0))
                    shot(f"frost_{tag}_near", (0.3, GROUND + 1.6, 1.5), (0.0, GROUND + 1.6, 0.0))
                    shot(f"frost_{tag}_far", (1.0, GROUND + 1.6, 6.0), (0.0, GROUND + 1.6, 0.0))
                tool("set_camera", {"position": [0.0, GROUND + 1.6, 0.3], "look_at": [0.0, GROUND + 1.6, 0.0]})
                editor.hover(30)
                timed(editor, tool, "a frosted pane filling the screen", rounds)
                tool("set_weather", {"preset": "clear", "changes": 0, "frost": 0})
                editor.hover(30)
                timed(editor, tool, "the same pane clean", rounds)
            if "frost_sides" in only:
                # A frosted window (0.7) of a dim room and a pane in the open: from both sides, the sun behind it and before it.
                y = GROUND
                room = [cube("floor", (0, y + 0.05, 0), (4.2, 0.1, 3.2), [0.35, 0.3, 0.25], 0.8), cube("roof", (0, y + 2.65, 0), (4.2, 0.1, 3.2), [0.6, 0.6, 0.6], 0.8),
                        cube("back", (-2.05, y + 1.35, 0), (0.1, 2.7, 3.2), [0.6, 0.6, 0.6], 0.8),
                        cube("side1", (0, y + 1.35, 1.55), (4.2, 2.7, 0.1), [0.6, 0.6, 0.6], 0.8), cube("side2", (0, y + 1.35, -1.55), (4.2, 2.7, 0.1), [0.6, 0.6, 0.6], 0.8),
                        cube("under", (2.05, y + 0.5, 0), (0.1, 0.9, 3.2), [0.6, 0.6, 0.6], 0.8), cube("over", (2.05, y + 2.4, 0), (0.1, 0.5, 3.2), [0.6, 0.6, 0.6], 0.8),
                        cube("left", (2.05, y + 1.55, 1.1), (0.1, 1.2, 1.0), [0.6, 0.6, 0.6], 0.8), cube("right", (2.05, y + 1.55, -1.1), (0.1, 1.2, 1.0), [0.6, 0.6, 0.6], 0.8),
                        pane("window", (2.05, y + 1.55, 0), (0.01, 1.2, 1.2)), pane("open", (2.05, y + 1.6, 6.0), (0.01, 1.6, 1.6))]
                for hours in (8.0, 17.0):
                    fresh(tool, hours)
                    tool("create_entities", {"entities": room})
                    tool("set_render_settings", {"auto_exposure": True})
                    tool("set_weather", {"preset": "clear", "changes": 0, "wetness": 0, "snow_cover": 0, "rinsed": 0, "spotted": 0, "frost": 0.7})
                    editor.hover(200)
                    tag = f"sides_{int(hours)}h_"
                    shot(tag + "room_outside", (4.0, y + 1.6, 0.4), (2.05, y + 1.55, 0.0))
                    shot(tag + "room_inside", (0.4, y + 1.6, 0.3), (2.05, y + 1.55, 0.0))
                    shot(tag + "open_east", (4.0, y + 1.6, 6.3), (2.05, y + 1.6, 6.0))
                    shot(tag + "open_west", (0.1, y + 1.6, 6.3), (2.05, y + 1.6, 6.0))
                    shot(tag + "open_sky", (4.0, y + 0.7, 6.3), (2.05, y + 1.7, 6.0))
            if "parts" in only:
                fresh(tool, 15.0)
                tower_scene(tool)
                tool("set_render_settings", {"auto_exposure": False})
                tool("set_camera", {"position": [0.0, GROUND + 9.0, 7.0], "look_at": [0.0, GROUND + 9.0, 0.0]})
                editor.hover(300)
                base = {"reflections": True, "gi": True, "shadows": True, "physical_sky": True, "local_lights": True,
                        "screen_space_reflections": True}
                for label, change in (("all on", {}), ("no voxel reflections", {"reflections": False}), ("no bounce light", {"gi": False}),
                                      ("no smooth reflections", {"smooth_reflections": False}),
                                      ("no shadows", {"shadows": False}), ("no physical sky", {"physical_sky": False}),
                                      ("no lamps", {"local_lights": False}), ("all on again", {})):
                    tool("set_render_settings", {**base, **change})
                    editor.hover(30)
                    glass_ms = sorted(editor.gpu_passes(40).get("glass", 0.0) for _ in range(rounds))[rounds // 2]
                    print(f"glass_probe: parts: {label}: glass pass {glass_ms:.3f} ms", flush=True)
                tool("set_render_settings", base)
            if files and (not only or "cups" in only):
                fresh(tool, 8.5)
                table_scene(tool, folder)
                cups_scene(tool, files)
                tool("set_render_settings", {"auto_exposure": False})
                editor.hover(300)
                shot("cups", (0.0, TABLE_TOP + 1.0, 2.5), (0.0, TABLE_TOP, -4.0))
                timed(editor, tool, "400 cups", rounds)
                timed(editor, tool, "400 cups, far walls", rounds, "glass_back_walls")
            if "shards" in only:
                fresh(tool, 15.0)
                tool("set_render_settings", {"auto_exposure": True})
                shards_scene(editor, tool, shot, rounds)
            if not only or "mirrors" in only:
                fresh(tool, 10.0)
                mirrors_scene(tool)
                tool("set_render_settings", {"auto_exposure": True})
                editor.hover(300)
                shot("mirror_bathroom", (0.3, GROUND + 1.65, -0.2), (0.0, GROUND + 1.5, -4.0))
                shot("mirror_close", (0.15, GROUND + 1.6, -3.0), (0.0, GROUND + 1.55, -4.0))
                shot("mirror_side", (-1.8, GROUND + 1.6, -2.4), (0.3, GROUND + 1.5, -4.0))
                shot("mirror_gym", (12.0, GROUND + 1.6, 0.5), (12.0, GROUND + 1.3, -6.0))
                tool("set_render_settings", {"auto_exposure": False})
                tool("set_camera", {"position": [0.1, GROUND + 1.6, -2.6], "look_at": [0.0, GROUND + 1.55, -4.0]})
                editor.hover(60)
                timed(editor, tool, "wall mirror filling the screen", rounds, "planar_reflections")
                tool("set_camera", {"position": [12.0, GROUND + 1.6, 0.5], "look_at": [12.0, GROUND + 1.3, -6.0]})
                editor.hover(60)
                timed(editor, tool, "gym mirror wall", rounds, "planar_reflections")
            if "stress" in only:
                if files is None:
                    files = {"tumbler": lathe_glb(os.path.join(folder, "tumbler.glb"), tumbler(), name="Tumbler")}
                stress(editor, tool, shot, rounds, files)
        print("glass_probe: pictures in screenshots/glass_*.png", flush=True)
        return 0
    finally:
        editor.close()


if __name__ == "__main__":
    sys.exit(main())
