#!/usr/bin/env python3
"""The Scatter graph panel (PCG piece 5), to look at and to time: not a gate (it fails nothing).

    python scatter_panel_probe.py giant_editor.exe [width height] [editor options...]

Builds the sandbox's town (sandbox.py's build_town), adds a graph scatter
layer of stones in the field east of the town and a forest biome
(add_scatter_biome, of the town's tree kits and meshes written here) past
it, then opens the Scatter graph panel on the stones' graph with
show_scatter_graph (docked under the viewport in the "Big viewport"
layout), picks a node so its points are shown live, and reads the
preview's counts back. Pictures: the panel and the preview's markers, the
brush on with its circle put down (ring_at), and the stones after an
erase stroke (brush_scatter) through it (the preview shows a node's points
before the layer's erase dabs: get_scatter's count is what drops); then the biome's trees graph.
Frame times with the panel open and closed. Pictures are saved as
screenshots/scatter_panel_<what>.png next to the editor; a JSON summary
is printed last.
"""
import json
import math
import os
import struct
import sys
import tempfile

from gate_common import Editor, frame_stats
from n2_gate import set_resolution
import sandbox

STONES = "probe_stones"
AREA = ((92.0, -40.0), (124.0, 40.0))  # the stones: the field between the town and the forest
STROKE = [[100.0, -12.0], [108.0, 0.0], [116.0, 12.0]]
FOREST_AREA = ((128.0, -90.0), (230.0, 90.0))
CAMERA = ((70.0, 14.0, 0.0), (112.0, 0.0, 0.0))  # over the ground there, looked at over it


# The two meshes, as foliage_probe.py writes them: copied so this probe runs from the Windows
# package alone.
def write_glb(path, positions, normals, indices):
    vertex_bytes = b"".join(struct.pack("<6f", *p, *n) for p, n in zip(positions, normals))
    index_bytes = struct.pack(f"<{len(indices)}I", *indices)
    lo = [min(p[k] for p in positions) for k in range(3)]
    hi = [max(p[k] for p in positions) for k in range(3)]
    gltf = {
        "asset": {"version": "2.0"}, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2}]}],
        "buffers": [{"byteLength": len(vertex_bytes) + len(index_bytes)}],
        "bufferViews": [{"buffer": 0, "byteLength": len(vertex_bytes), "byteStride": 24},
                        {"buffer": 0, "byteOffset": len(vertex_bytes), "byteLength": len(index_bytes)}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": len(positions), "type": "VEC3", "min": lo, "max": hi},
            {"bufferView": 0, "byteOffset": 12, "componentType": 5126, "count": len(positions), "type": "VEC3"},
            {"bufferView": 1, "componentType": 5125, "count": len(indices), "type": "SCALAR"}],
    }
    text = json.dumps(gltf).encode()
    text += b" " * (-len(text) % 4)
    binary = vertex_bytes + index_bytes
    binary += b"\0" * (-len(binary) % 4)
    with open(path, "wb") as out:
        out.write(struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(text) + 8 + len(binary)))
        out.write(struct.pack("<II", len(text), 0x4E4F534A) + text)
        out.write(struct.pack("<II", len(binary), 0x004E4942) + binary)
    return len(indices) // 3


def grass_clump(path, blades=9, height=0.45):
    """Blades round a point, each a tapered strip of 3 segments leaning out: 5 triangles a blade."""
    positions, normals, indices = [], [], []
    for b in range(blades):
        yaw = 2.0 * math.pi * (b * 0.618034 % 1.0)
        out = 0.03 + 0.05 * ((b * 0.37) % 1.0)
        tall = height * (0.7 + 0.3 * ((b * 0.53) % 1.0))
        dx, dz = math.cos(yaw), math.sin(yaw)
        sx, sz = -dz, dx  # across the blade
        n = (dx, 0.3, dz)
        first = len(positions)
        for k in range(4):
            t = k / 3.0
            half = 0.012 * (1.0 - t) + 0.001
            lean = out + 0.12 * t * t
            cx, cy, cz = dx * lean, tall * t, dz * lean
            positions += [(cx - sx * half, cy, cz - sz * half), (cx + sx * half, cy, cz + sz * half)]
            normals += [n, n]
        for k in range(3):
            a = first + 2 * k
            indices += [a, a + 2, a + 1, a + 1, a + 2, a + 3]
    return write_glb(path, positions, normals, indices)


def pebble(path, segments=8, rings=4):
    positions, normals, indices = [], [], []
    for r in range(rings + 1):
        theta = math.pi * r / rings
        for s in range(segments + 1):
            phi = 2 * math.pi * s / segments
            n = (math.sin(theta) * math.cos(phi), math.cos(theta), math.sin(theta) * math.sin(phi))
            bump = 1.0 + 0.15 * math.sin(phi * 3 + r)
            positions.append((0.06 * n[0] * bump, 0.03 * n[1] * bump + 0.01, 0.045 * n[2] * bump))
            normals.append(n)
    row = segments + 1
    for r in range(rings):
        for s in range(segments):
            a = r * row + s
            indices += [a, a + row, a + 1, a + 1, a + row, a + row + 1]
    return write_glb(path, positions, normals, indices)


def stones_graph():
    (x0, z0), (x1, z1) = AREA
    return {"nodes": [
        {"id": "sample", "op": "sample", "spacing": 2.5, "seed": 4},
        {"id": "field", "op": "area", "inputs": ["sample"], "from": [x0, z0], "to": [x1, z1]},
        {"id": "clumps", "op": "noise", "inputs": ["field"], "size": 24, "amount": 0.8},
        {"id": "keep", "op": "keep", "inputs": ["clumps"], "share": 0.7},
        {"id": "apart", "op": "prune", "inputs": ["keep"], "distance": 1.5},
    ]}


def add_layers(tool, folder):
    grass = os.path.join(folder, "grass.glb").replace("\\", "/")
    stone = os.path.join(folder, "pebble.glb").replace("\\", "/")
    grass_clump(grass)
    pebble(stone)
    for path in (grass, stone):
        tool("import_mesh", {"path": path})
    tool("add_scatter_layer", {"name": STONES, "graph": stones_graph(), "items": [
        {"shape": "mesh", "mesh": stone, "scale": [6.0, 14.0], "base_color": [0.4, 0.38, 0.35], "roughness": 0.9}]})
    trees = [{"kit": sandbox.tree_kit(kind, seed), "scale": [0.8, 1.2],
              "tree": {"trunk_radius": radius, "height": height, "strength": strength}}
             for kind, seed, radius, height, strength in sandbox.TREES]
    (x0, z0), (x1, z1) = FOREST_AREA
    return tool("add_scatter_biome", {"preset": "forest", "prefix": "probe", "seed": 5,
                                      "area": {"from": [x0, z0], "to": [x1, z1]},
                                      "items": {"trees": trees,
                                                "rocks": [{"shape": "mesh", "mesh": stone, "scale": [8.0, 20.0],
                                                           "base_color": [0.4, 0.38, 0.35]}],
                                                "grass": [{"shape": "mesh", "mesh": grass, "scale": [0.7, 1.3],
                                                           "base_color": [0.16, 0.3, 0.07], "two_sided": True}]}})


def wait_preview(editor, layer, node, frames=600):
    """Hovers until the panel took the last request and its preview of `layer`'s `node` is in (not building)."""
    view = {}
    for _ in range(frames // 5):
        editor.hover(5)
        view = editor.tool("show_scatter_graph")
        p = view.get("preview")
        if view["taken"] and p and p["layer"] == layer and p["node"].endswith(node) and not p["building"]:
            return view
    print(f"scatter_panel_probe: the preview of {layer}'s {node} was not in after {frames} frames: {json.dumps(view)}")
    return view


def placed(editor, layer, frames=600):
    """The layer's points placed (get_scatter's), once nothing is being placed."""
    for _ in range(frames // 5):
        scatter = editor.tool("get_scatter")
        if scatter.get("building", 0) == 0:
            break
        editor.hover(5)
    return next((l.get("points") for l in scatter["layers"] if l["name"] == layer), None)


def frame_times(editor, frames=240):
    editor.hover(frames)
    times = editor.tool("get_engine_info")["frame_times"]["recent_ms"][-frames:]
    stats = frame_stats(times)
    return {k: round(v, 3) if isinstance(v, float) else v for k, v in stats.items()}


def shot(tool, what):
    saved = tool("capture_screenshot", {"max_width": 3840, "file_name": f"scatter_panel_{what}"}).get("saved_to")
    print(f"scatter_panel_probe: {what}: {saved}")
    return saved


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    editor = Editor(sys.argv[1], args, "scatter_panel_probe", timeout=1800)
    summary = {}
    try:
        tool = editor.tool
        info = tool("get_engine_info")
        summary["adapter"] = f"{info['adapter']} ({info['backend']})"
        width, height = set_resolution(editor, *size)
        summary["pixels"] = [width, height]
        town_h = sandbox.build_town(tool)
        tool("set_time", {"on": False})
        with tempfile.TemporaryDirectory() as folder:
            biome = add_layers(tool, folder)
            summary["biome_layers"] = biome.get("layers", biome)
            (at, look) = CAMERA
            heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
            tool("set_camera", {"position": [at[0], heights[0] + at[1], at[2]],
                                "look_at": [look[0], heights[1] + look[1], look[2]]})
            editor.hover(120)  # its cells placed, meshes streamed

            # The panel closed: frame times to compare with.
            tool("set_editor_layout", {"preset": "Big viewport"})
            tool("show_panel", {"name": "Scatter graph", "open": False})
            summary["frames_panel_closed"] = frame_times(editor)

            # (a) The panel on the stones' graph, docked under the viewport, a node picked: its points shown.
            tool("show_scatter_graph", {"layer": STONES, "node": "keep"})
            tool("set_editor_layout", {"redock": True})
            view = wait_preview(editor, STONES, "keep")
            summary["preview_keep"] = view.get("preview")
            summary["frames_panel_open"] = frame_times(editor)
            shot(tool, "graph")

            # (b) The brush on, its circle put down where the stroke goes (no mouse needed).
            mid = STROKE[1]
            tool("show_scatter_graph", {"node": "apart", "brush": {"enabled": True, "mode": "erase", "radius": 6.0,
                                                                   "ring_at": mid}})
            view = wait_preview(editor, STONES, "apart")
            summary["preview_before_erase"] = view.get("preview")
            summary["brush"] = view.get("brush")
            shot(tool, "brush")

            # (c) An erase stroke through the preview. (The preview shows the node's points before the
            # layer's erase dabs, which act after the output: the stones placed are what lessen.)
            summary["stones_placed_before_erase"] = placed(editor, STONES)
            erased = tool("brush_scatter", {"layer": STONES, "mode": "erase", "points": STROKE, "radius": 6.0})
            summary["erase"] = erased
            editor.hover(5)
            view = wait_preview(editor, STONES, "apart")
            summary["preview_after_erase"] = view.get("preview")
            summary["stones_placed_after_erase"] = placed(editor, STONES)
            shot(tool, "erased")

            # (d) The biome's trees graph, its last node picked.
            trees = next((l for l in tool("get_scatter")["layers"] if l["name"] == "probe_trees"), None)
            if trees and trees.get("graph"):
                last = trees["graph"]["nodes"][-1]["id"]
                tool("show_scatter_graph", {"layer": "probe_trees", "node": last,
                                            "brush": {"enabled": False, "ring_at": None}})
                view = wait_preview(editor, "probe_trees", last)
                summary["preview_biome_trees"] = view.get("preview")
                shot(tool, "biome")
        summary["town_height"] = town_h
        print(json.dumps(summary, indent=2))
        return 0
    finally:
        editor.close()


if __name__ == "__main__":
    sys.exit(main())
