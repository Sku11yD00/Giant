#!/usr/bin/env python3
"""A grove of trees made from rules ("@tree/<kind>/<seed>/<wood|leaves>"), to
look at and to time: not a gate (it fails nothing).

    python trees_probe.py giant_editor.exe [spacing metres, default 7] [half the grove's side, default 200]

Five trees (three broadleaves, two conifers) as kits, scattered over the
grove on gentle hills. Prints how long the meshes took to make, what the
scatter placed, the GPU's passes and the frame times from four views (under
the trees, at the grove's edge, over it, far off), and saves a picture of
each as screenshots/trees_<view>.png next to the editor.
"""
import sys
import time

from gate_common import Editor, describe, frame_stats
from n2_gate import ALL_ON, set_resolution, settle

RESOLUTION = (3840, 2160)
TREES = [("broadleaf", 1), ("broadleaf", 2), ("broadleaf", 3), ("conifer", 1), ("conifer", 2)]


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    spacing = float(sys.argv[2]) if len(sys.argv) > 2 else 7.0
    half = float(sys.argv[3]) if len(sys.argv) > 3 else 200.0
    leaves = int(sys.argv[4]) if len(sys.argv) > 4 else 0  # TEST: diag_leaf_samples
    editor = Editor(sys.argv[1], [], "trees_probe", timeout=1500)
    try:
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"trees_probe: {info['adapter']} ({info['backend']})")
        width, height = set_resolution(editor, *RESOLUTION)
        print(f"trees_probe: {width}x{height} pixels")
        tool("new_scene")
        ground = half + 600.0
        tool("create_terrain", {"from": [-ground, -ground], "to": [ground - 1, ground - 1], "samples": 32,
                                "hills": {"base": 10, "amplitude": 12, "size": 500, "octaves": 3, "seed": 5}})
        tool("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
        items = []
        for kind, seed in TREES:
            name = f"{kind}{seed}"
            began = time.perf_counter()
            sizes = []
            for part in ("wood", "leaves"):
                mesh = tool("import_mesh", {"path": f"@tree/{kind}/{seed}/{part}"})
                sizes.append(f"{part} {mesh.get('triangles', '?')} triangles")
            print(f"trees_probe: {name}: {', '.join(sizes)}, made in {time.perf_counter() - began:.1f} s")
            tool("create_kit", {"name": name, "pieces": [
                {"name": "wood", "mesh": f"@tree/{kind}/{seed}/wood", "sway": 0.15},
                {"name": "leaves", "mesh": f"@tree/{kind}/{seed}/leaves", "sway": 0.15},
            ]})
            items.append({"kit": name, "scale": [0.8, 1.25]})
        tool("add_scatter_layer", {"name": "grove", "items": items, "spacing": spacing, "density": 1, "jitter": 0.45,
                                   "area": {"from": [-half, -half], "to": [half, half]}, "seed": 11})
        tool("set_render_settings", ALL_ON)
        tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
        tool("set_render_settings", {"diag_leaf_samples": leaves})
        h0 = tool("get_terrain", {"points": [[0.0, 0.0], [half + 40.0, 0.0], [half + 500.0, 0.0]]})["heights"]
        views = {
            "under": ([0.0, h0[0] + 1.7, 0.0], [30.0, h0[0] + 6.0, 10.0]),
            "edge": ([half + 40.0, h0[1] + 1.7, 0.0], [0.0, h0[1] + 6.0, 0.0]),
            "over": ([half * 0.5, h0[0] + 60.0, half * 0.5], [0.0, h0[0], 0.0]),
            "far": ([half + 500.0, h0[2] + 20.0, 0.0], [0.0, h0[0] + 6.0, 0.0]),
        }
        for name, (position, look_at) in views.items():
            tool("set_camera", {"position": position, "look_at": look_at})
            last, settled = settle(editor, 6000)
            if name == "under":
                scatter = tool("get_scatter")
                print(f"trees_probe: the scatter placed {scatter['points']} trees ({scatter['instances']} instances, "
                      f"{scatter['cells']} cells, {scatter['cells_cut_short']} cut short or left out)")
            recorded = editor.begin_frames()
            times = []
            for _ in range(8):
                editor.hover(30)
                times, recorded = editor.read_frames(times, recorded)
            editor.end_frames(times)
            passes = editor.gpu_passes(40)
            most = sorted(passes.items(), key=lambda item: -item[1])[:8]
            frame = editor.last_frame()
            print(f"trees_probe: {name}: settled {settled}; {describe(frame_stats(times))}; GPU ms: "
                  + ", ".join(f"{n} {ms:.2f}" for n, ms in most)
                  + f"; voxels pending {frame['voxels']['pending']}, overflow {frame['overflow']}")
            tool("capture_screenshot", {"max_width": 3840, "file_name": f"trees_{name}"})
        log = tool("get_log")
        lines = [entry for entry in log.get("entries", []) if entry.get("level") in ("warning", "error")]
        for entry in lines[-12:]:
            print(f"trees_probe: log {entry.get('level')}: {entry.get('text')}")
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
