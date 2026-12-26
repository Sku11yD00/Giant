#!/usr/bin/env python3
"""Dense grass at its heaviest, to time and to look at: not a gate (it fails nothing).

    python grass_stress_probe.py giant_editor.exe [width height] [editor options...]

A meadow as thick as realistic open-world games draw it (short grass every 25 cm, the closest a layer may be, tall grass,
flowers, shrubs, out to 120 to 256 m: GRASS_REACH times that) on the sandbox town's ground, run with room for more and
more GPU foliage a frame (--foliage-instances: GRASS_ROOMS, default 65536,524288,2097152; the
editor is started again for each). At each room and at three views (in the grass, across the
field, from 25 m up): instances wanted and grown (and `thin`, the share of density grown when
they want more than the room), blades drawn (grown x blades a clump), triangles and clusters
drawn, the GPU's passes, and the frame times of a slow walk through the grass (average, 99th
percentile, worst, hitches); a picture of each view (screenshots/grass_stress_<room>_<view>.png),
and from up high again with far_grass off (..._high_bare.png: bare ground past the grass); then from up high with
the grass cut to a quarter of its reach, so it ends inside the clearing (..._high_near_end.png, and with far_grass
off ..._high_near_end_bare.png): the far grass's own look, where it takes over from the blades.
GRASS_SHORT_SPACING (default 0.25 m, the least allowed) sets the short grass's spacing.
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # (its neighbours, also under python -I)

from gate_common import Editor, frame_stats
from n2_gate import set_resolution
import sandbox
from foliage_probe import grass_clump, measure

BLADES = 9  # grass_clump's blades a clump

VIEWS = {
    # (position over the ground, looked at over the ground): metres from the town's middle.
    "in_grass": ((60.0, 1.7, 40.0), (75.0, 0.6, 60.0)),
    "across": ((40.0, 1.8, 20.0), (110.0, 1.0, 110.0)),
    "high": ((40.0, 25.0, 20.0), (90.0, 5.0, 90.0)),
}


def meadow(tool, folder):
    """Four dense layers: short and tall grass, flowers, shrubs (the same clump mesh, sized and tinted)."""
    clump = os.path.join(folder, "clump.glb").replace("\\", "/")
    triangles = grass_clump(clump, blades=BLADES)
    tool("import_mesh", {"path": clump})
    short = max(0.25, float(os.environ.get("GRASS_SHORT_SPACING", "0.25")))
    far = max(0.1, float(os.environ.get("GRASS_REACH", "1")))  # times each layer's reach (at most 256 m)
    layers = [
        ("short_grass", short, 0.9, 160, [0.5, 0.9], [0.18, 0.32, 0.08], 0.0, 0),
        ("tall_grass", 0.3, 0.7, 200, [1.2, 1.9], [0.22, 0.3, 0.1], 0.5, 8),
        ("flowers", 0.7, 0.5, 120, [0.8, 1.2], [0.6, 0.55, 0.2], 0.7, 5),
        ("shrubs", 2.0, 0.6, 256, [2.5, 4.0], [0.12, 0.22, 0.06], 0.6, 12),
    ]
    layers = [(n, sp, d, min(256, max(1, round(r * far))), sc, c, cl, cs) for n, sp, d, r, sc, c, cl, cs in layers]
    for k, (name, spacing, density, reach, scale, color, clumping, clump_size) in enumerate(layers):
        tool("add_scatter_layer", {"name": name, "dense": True, "reach": reach, "spacing": spacing,
                                   "density": density, "jitter": 1.0, "clumping": clumping,
                                   "clump_size": max(clump_size, 1), "slope_max": 40, "seed": 11 + k,
                                   "items": [{"shape": "mesh", "mesh": clump, "scale": scale, "base_color": color,
                                              "roughness": 0.8, "sway": 2.5, "two_sided": True,
                                              "translucency": 0.4}]})
    return triangles


def walk(tool, x, z, steps=120):
    """A slow walk (1.4 m/s at 60 frames a second) 10 m across the field, looking ahead."""
    path = []
    for k in range(steps):
        px, pz = x + 0.0233 * k, z + 0.0233 * k
        h = tool("get_terrain", {"points": [[px, pz]]})["heights"][0] if k % 20 == 0 else None
        path.append([px, pz, h])
    last = path[0][2]
    out = []
    for px, pz, h in path:
        last = h if h is not None else last
        out.append(([px, last + 1.7, pz], [px + 10.0, last + 0.8, pz + 10.0]))
    return out


def run(exe, size, args, room, triangles):
    editor = Editor(exe, args + ["--foliage-instances", str(room)], "grass_stress_probe", timeout=3600)
    try:
        tool = editor.tool
        width, height = set_resolution(editor, *size)
        print(f"grass_stress_probe: room {room}: {width}x{height} pixels, {tool('get_engine_info')['adapter']}")
        sandbox.build_town(tool)
        tool("set_time", {"on": False})
        with tempfile.TemporaryDirectory() as folder:
            meadow(tool, folder)
            editor.hover(120)
            for name, (at, look) in VIEWS.items():
                heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
                tool("set_camera", {"position": [at[0], heights[0] + at[1], at[2]],
                                    "look_at": [look[0], heights[1] + look[1], look[2]]})
                editor.hover(90)
                measure(editor, f"room {room} {name}")
                lf = editor.last_frame()
                f = lf.get("foliage", {})
                grown = f.get("grown", 0) or 0
                print(f"grass_stress_probe: room {room} {name}: foliage wanted {f.get('wanted')} grown {grown} "
                      f"(room {f.get('room')}) thin {f.get('thin')}; about {grown * BLADES:,} blades "
                      f"({grown * triangles:,} triangles of foliage) drawn; scene triangles {lf.get('triangles'):,} "
                      f"clusters {lf.get('clusters'):,} instances {lf.get('instances'):,} overflow {lf.get('overflow')}")
                tool("capture_screenshot", {"max_width": 3840, "file_name": f"grass_stress_{room}_{name}"})
                if name == "high":
                    # Far grass off: where the grass ends, bare ground (to compare).
                    tool("set_render_settings", {"far_grass": 0})
                    editor.hover(30)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"grass_stress_{room}_{name}_bare"})
                    tool("set_render_settings", {"far_grass": 1})
                    editor.hover(10)
                    # The grass ending inside the clearing (a quarter of its reach, 30 to 64 m): where far
                    # grass takes over shows in this view, with it and without.
                    tool("set_render_settings", {"foliage_distance": 0.25})
                    editor.hover(60)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"grass_stress_{room}_{name}_near_end"})
                    tool("set_render_settings", {"far_grass": 0})
                    editor.hover(30)
                    tool("capture_screenshot", {"max_width": 3840,
                                                "file_name": f"grass_stress_{room}_{name}_near_end_bare"})
                    tool("set_render_settings", {"far_grass": 1, "foliage_distance": 1})
                    editor.hover(60)
            times = editor.fly(walk(tool, 60.0, 40.0), lambda stop, frame: None)
            s = frame_stats(times)
            print(f"grass_stress_probe: room {room} walk: {s['frames']} frames, average {s['average_ms']:.2f} ms, "
                  f"median {s['median_ms']:.2f}, p99 {s['p99_ms']:.2f}, worst {s['worst_ms']:.2f}, "
                  f"hitches {s['hitches']}")
    finally:
        editor.close()


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    rooms = [int(r) for r in os.environ.get("GRASS_ROOMS", "65536,524288,2097152").split(",") if r.strip()]
    with tempfile.TemporaryDirectory() as folder:
        triangles = grass_clump(os.path.join(folder, "count.glb"), blades=BLADES)
    for room in rooms:
        run(sys.argv[1], size, args, room, triangles)
    return 0


if __name__ == "__main__":
    sys.exit(main())
