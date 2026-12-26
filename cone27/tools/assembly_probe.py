#!/usr/bin/env python3
"""Assemblies (trees made as parts: "@assembly/<kind>/<seed>/<wood|leaves>") under load, to
look at, time and try to break: not a gate (it fails nothing, but says what looks wrong).

    python assembly_probe.py giant_editor.exe [spacing metres, default 6] [half the wood's side, default 300]
                             [--compare]

A wood of four assembly trees (two broadleaves, two conifers) as kits, scattered as falling trees
over gentle hills. From five views (under the trees, the wood's edge, over it, far off, a fast
flight through it) it prints the frame times, the GPU's passes and what the assemblies did: plants
drawn as parts, parts drawn, parts wanted past the room (the farthest then stay merged meshes).
Then, simulating, a giant's stomp fells a crater of trees (fallen ones are assemblies too) and it
times the frames after. Then the room is squeezed (render setting assembly_reach) and assemblies
turned off, to see the far meshes alone. --compare: the same wood as trees made whole
("@tree/...") first, for the frame times side by side. Pictures go to screenshots/assembly_<view>.png
next to the editor.
"""
import sys
import time

from gate_common import Editor, describe, frame_stats
from n2_gate import ALL_ON, set_resolution, settle

RESOLUTION = (3840, 2160)
TREES = [("broadleaf", 1), ("broadleaf", 2), ("conifer", 1), ("conifer", 2)]


def plant_wood(tool, prefix, spacing, half):
    items = []
    for kind, seed in TREES:
        name = f"{prefix.strip('@/')}_{kind}{seed}"
        began = time.perf_counter()
        sizes = []
        for part in ("wood", "leaves"):
            mesh = tool("import_mesh", {"path": f"{prefix}{kind}/{seed}/{part}"})
            a = mesh.get("assembly")
            extra = (f" (parts {a['parts']}, placed {a['placements']}, stored {a['stored_triangles']}, "
                     f"drawn near {a['drawn_triangles']})") if a else ""
            sizes.append(f"{part} {mesh.get('triangles', '?')} triangles{extra}")
        print(f"assembly_probe: {name}: {'; '.join(sizes)}; made in {time.perf_counter() - began:.1f} s")
        tool("create_kit", {"name": name, "pieces": [
            {"name": "wood", "mesh": f"{prefix}{kind}/{seed}/wood", "sway": 0.15},
            {"name": "leaves", "mesh": f"{prefix}{kind}/{seed}/leaves", "sway": 0.15},
        ]})
        items.append({"kit": name, "scale": [0.8, 1.25], "tree": {"trunk_radius": 0.25, "height": 12}})
    tool("add_scatter_layer", {"name": "wood", "items": items, "spacing": spacing, "density": 1, "jitter": 0.45,
                               "area": {"from": [-half, -half], "to": [half, half]}, "seed": 11})


def measure(editor, name, frames=8):
    recorded = editor.begin_frames()
    times = []
    for _ in range(frames):
        editor.hover(30)
        times, recorded = editor.read_frames(times, recorded)
    editor.end_frames(times)
    passes = editor.gpu_passes(40)
    most = sorted(passes.items(), key=lambda item: -item[1])[:8]
    frame = editor.last_frame()
    a = frame.get("assemblies", {})
    note = ""
    if a.get("wanted", 0) > a.get("parts", 0):
        note = f" (ROOM FULL: {a['wanted'] - a['parts']} parts wanted past it)"
    print(f"assembly_probe: {name}: {describe(frame_stats(times))}; assemblies: {a.get('plants', 0)} plants as "
          f"{a.get('parts', 0)} parts{note}; GPU ms: " + ", ".join(f"{n} {ms:.2f}" for n, ms in most)
          + f"; overflow {frame['overflow']}")
    return frame


def main() -> int:
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not args:
        print(__doc__)
        return 2
    spacing = float(args[1]) if len(args) > 1 else 6.0
    half = float(args[2]) if len(args) > 2 else 300.0
    compare = "--compare" in sys.argv
    editor = Editor(args[0], [], "assembly_probe", timeout=2400)
    try:
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"assembly_probe: {info['adapter']} ({info['backend']})")
        width, height = set_resolution(editor, *RESOLUTION)
        print(f"assembly_probe: {width}x{height} pixels")
        rounds = (["@tree/"] if compare else []) + ["@assembly/"]
        for prefix in rounds:
            tool("new_scene")
            ground = half + 600.0
            tool("create_terrain", {"from": [-ground, -ground], "to": [ground - 1, ground - 1], "samples": 32,
                                    "hills": {"base": 10, "amplitude": 12, "size": 500, "octaves": 3, "seed": 5}})
            tool("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
            plant_wood(tool, prefix, spacing, half)
            tool("set_render_settings", ALL_ON)
            tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
            h = tool("get_terrain", {"points": [[0.0, 0.0], [half + 40.0, 0.0], [half + 500.0, 0.0]]})["heights"]
            views = {
                "under": ([0.0, h[0] + 1.7, 0.0], [30.0, h[0] + 6.0, 10.0]),
                "edge": ([half + 40.0, h[1] + 1.7, 0.0], [0.0, h[1] + 6.0, 0.0]),
                "over": ([half * 0.5, h[0] + 60.0, half * 0.5], [0.0, h[0], 0.0]),
                "far": ([half + 500.0, h[2] + 20.0, 0.0], [0.0, h[0] + 6.0, 0.0]),
            }
            tag = "whole" if prefix == "@tree/" else "assembly"
            for name, (position, look_at) in views.items():
                tool("set_camera", {"position": position, "look_at": look_at})
                settle(editor, 6000)
                if name == "under":
                    scatter = tool("get_scatter")
                    print(f"assembly_probe: {tag}: the scatter placed {scatter['points']} trees "
                          f"({scatter['instances']} instances)")
                measure(editor, f"{tag} {name}")
                tool("capture_screenshot", {"max_width": 3840, "file_name": f"{tag}_{name}"})
            # A fast flight through the wood at 90 m/s, 3 m over the ground: parts swapping in and out.
            start = time.perf_counter()
            recorded = editor.begin_frames()
            times = []
            x = -half
            while x < half:
                tool("set_camera", {"position": [x, h[0] + 4.0, 0.0], "look_at": [x + 50.0, h[0] + 4.0, 0.0]})
                editor.hover(1)
                times, recorded = editor.read_frames(times, recorded)
                x += 90.0 / 60.0
            editor.end_frames(times)
            print(f"assembly_probe: {tag} flight at 90 m/s: {describe(frame_stats(times))} "
                  f"({time.perf_counter() - start:.0f} s)")
        # Destruction: a stomp fells a crater of assembly trees; they fall as parts.
        tool("set_camera", {"position": [60.0, h[0] + 30.0, 60.0], "look_at": [0.0, h[0], 0.0]})
        settle(editor, 2000)
        tool("simulate", {"on": True})
        hit = tool("impact", {"point": [0.0, h[0], 0.0], "radius": 60.0, "impulse": 2.0e6})
        print(f"assembly_probe: a stomp felled {hit.get('felled', '?')} trees")
        measure(editor, "assembly felling", frames=12)
        tool("capture_screenshot", {"max_width": 3840, "file_name": "assembly_felled"})
        tool("simulate", {"on": False})
        # Squeezed: parts only out to 30 m; then none at all (merged meshes everywhere).
        tool("set_camera", {"position": [0.0, h[0] + 1.7, 0.0], "look_at": [30.0, h[0] + 6.0, 10.0]})
        for setting, label in (({"assembly_reach": 30.0}, "reach 30 m"), ({"assemblies": False}, "off")):
            tool("set_render_settings", setting)
            settle(editor, 600)
            measure(editor, f"assembly {label}")
            tool("capture_screenshot", {"max_width": 3840, "file_name": f"assembly_{label.replace(' ', '_')}"})
        log = tool("get_log")
        lines = [entry for entry in log.get("entries", []) if entry.get("level") in ("warning", "error")]
        for entry in lines[-12:]:
            print(f"assembly_probe: log {entry.get('level')}: {entry.get('text')}")
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
