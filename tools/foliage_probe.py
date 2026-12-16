#!/usr/bin/env python3
"""Dense GPU foliage (PCG piece 3), to look at and to time: not a gate (it fails nothing).

    python foliage_probe.py giant_editor.exe [width height] [editor options...]

Builds the sandbox's town and woods (sandbox.py's build_town), then adds
dense scatter layers of grass clumps, pebbles and twigs (meshes written
here: a few dozen triangles each), and at a few places: the GPU's passes
with foliage on and off (measured next to each other, so drift cancels),
last_frame.foliage (kinds, grown, wanted, thin), and pictures. Then
simulates and stomps craters and footprints into the grass: the crushed
grass is pictured at once and again after it stood up (90 s). Last, the
grass masks: the grass unmasked (keep_out_of_water off) against the grass
held to an area, with an erased stroke and a lake in it (foliage_mask_*),
its GPU cost both ways.
Then the grass's shade (grass_shade 0 against 1) at two places: its GPU cost and pictures
(foliage_shade_*). FOLIAGE_STEPS (comma-separated: places, shade, stomp, masks; default all)
runs only those.
Pictures are saved as screenshots/foliage_<place>_<what>.png next to the editor.
"""
import json
import math
import os
import struct
import sys
import tempfile
import time

from gate_common import Editor
from n2_gate import set_resolution
import sandbox

PLACES = {
    # (position over the ground, looked at over the ground): metres from the town's middle.
    "field": ((60.0, 1.7, 40.0), (75.0, 0.6, 60.0)),
    "field_down": ((60.0, 1.7, 40.0), (62.0, 0.0, 43.0)),
    "edge": ((0.0, 1.7, 120.0), (0.0, 1.0, 160.0)),
    "high": ((40.0, 25.0, 20.0), (90.0, 5.0, 90.0)),
}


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


def twig(path, length=0.35, radius=0.008):
    positions, normals, indices = [], [], []
    for k in range(6):
        a = 2 * math.pi * k / 6
        n = (0.0, math.cos(a), math.sin(a))
        for x in (-length / 2, length / 2):
            positions.append((x, radius * n[1] + radius, radius * n[2]))
            normals.append(n)
    for k in range(6):
        a, b = 2 * k, 2 * ((k + 1) % 6)
        indices += [a, b, a + 1, a + 1, b, b + 1]
    return write_glb(path, positions, normals, indices)


def foliage_layers(tool, folder):
    grass = os.path.join(folder, "grass.glb").replace("\\", "/")
    stone = os.path.join(folder, "pebble.glb").replace("\\", "/")
    stick = os.path.join(folder, "twig.glb").replace("\\", "/")
    print(f"foliage_probe: grass clump {grass_clump(grass)} triangles, pebble {pebble(stone)}, twig {twig(stick)}")
    for path in (grass, stone, stick):
        tool("import_mesh", {"path": path})
    tool("add_scatter_layer", {"name": "grass", "dense": True, "reach": 40, "spacing": 0.3, "density": 0.85,
                               "jitter": 1.0, "clump_size": 6, "clumping": 0.4, "slope_max": 35, "seed": 3,
                               "items": [{"shape": "mesh", "mesh": grass, "scale": [0.7, 1.3],
                                          "base_color": [0.16, 0.3, 0.07], "roughness": 0.8, "sway": 2.5,
                                          "two_sided": True, "translucency": 0.4}]})
    tool("add_scatter_layer", {"name": "pebbles", "dense": True, "reach": 25, "spacing": 1.2, "density": 0.5,
                               "seed": 5, "items": [{"shape": "mesh", "mesh": stone, "scale": [0.6, 2.0], "align": 1,
                                                     "base_color": [0.35, 0.33, 0.3], "roughness": 0.9}]})
    tool("add_scatter_layer", {"name": "twigs", "dense": True, "reach": 20, "spacing": 1.5, "density": 0.4,
                               "seed": 9, "items": [{"shape": "mesh", "mesh": stick, "scale": [0.7, 1.4], "align": 1,
                                                     "base_color": [0.3, 0.2, 0.12], "roughness": 0.9}]})


def foliage_now(editor):
    f = editor.last_frame().get("foliage", {})
    return f"kinds {f.get('kinds')} grown {f.get('grown')} wanted {f.get('wanted')} " \
           f"thin {round(f.get('thin', 1.0), 3) if isinstance(f.get('thin'), float) else f.get('thin')} " \
           f"waiting {f.get('ground_waiting')}"


def measure(editor, label):
    passes = editor.gpu_passes(40)
    keys = ("foliage", "culling", "raster", "shading", "shadows", "end_frame")
    total = sum(v for v in passes.values() if isinstance(v, (int, float)))
    print(f"foliage_probe: {label}: GPU total {total:.2f} ms; " +
          ", ".join(f"{k} {passes[k]:.2f}" for k in keys if k in passes) + f"; {foliage_now(editor)}")
    return total, passes


def grass_masks(editor, tool):
    """A dense layer held by an area, an erased stroke and a lake: pictured from above and from the
    ground, and its foliage cost against the same grass unmasked."""
    at, look = PLACES["field"]
    heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]], [75.0, 60.0]]})["heights"]
    ground = heights[2]
    eye = [at[0], heights[0] + at[1], at[2]]
    look_at = [look[0], heights[1] + look[1], look[2]]
    above = ([75.0, ground + 30.0, 35.0], [75.0, ground, 62.0])

    def shoot(what):
        for name, (position, target) in (("ground", (eye, look_at)), ("above", above)):
            tool("set_camera", {"position": position, "look_at": target})
            editor.hover(40)
            tool("capture_screenshot", {"max_width": 3840, "file_name": f"foliage_mask_{what}_{name}"})
        tool("set_camera", {"position": eye, "look_at": look_at})
        editor.hover(30)
        return measure(editor, f"grass {what}")[0]

    tool("set_scatter_layer", {"name": "grass", "keep_out_of_water": False})
    plain = shoot("plain")
    # The same grass masked but allowed everywhere (no water near): what the mask's lookup costs alone.
    tool("set_scatter_layer", {"name": "grass", "keep_out_of_water": True})
    everywhere = shoot("everywhere")
    print(f"foliage_probe: grass masks: the lookup costs {everywhere - plain:+.2f} ms GPU (same grass grown)")
    tool("set_scatter_layer", {"name": "grass", "keep_out_of_water": True,
                               "area": {"from": [50.0, 30.0], "to": [100.0, 90.0]}})
    tool("brush_scatter", {"layer": "grass", "mode": "erase", "radius": 1.5,
                           "points": [[64.0, 50.0], [70.0, 53.0], [76.0, 52.0], [82.0, 56.0]]})
    tool("create_water", {"name": "probe_pond", "kind": "lake", "level": ground + 0.4,
                          "outline": [[78.0, 62.0], [90.0, 60.0], [93.0, 70.0], [84.0, 76.0], [76.0, 71.0]]})
    masked = shoot("held")
    print(f"foliage_probe: grass masks: {plain:.2f} ms GPU unmasked, {masked:.2f} ms held (area, stroke, lake); "
          f"{masked - plain:+.2f} ms")
    tool("set_render_settings", {"foliage": False})
    editor.hover(10)
    off = measure(editor, "grass masks foliage off")[0]
    print(f"foliage_probe: grass masks: foliage costs {plain - off:.2f} ms unmasked, {masked - off:.2f} ms held "
          f"(fewer grown: the area holds less ground)")
    tool("set_render_settings", {"foliage": True})


def grass_shade(editor, tool):
    """The grass's shade off and on, from the ground and looking down: pictures and GPU cost."""
    for name in ("field", "field_down"):
        at, look = PLACES[name]
        heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
        tool("set_camera", {"position": [at[0], heights[0] + at[1], at[2]],
                            "look_at": [look[0], heights[1] + look[1], look[2]]})
        editor.hover(60)
        totals = {}
        for shade in (0.0, 1.0, 0.0, 1.0):
            tool("set_render_settings", {"grass_shade": shade})
            editor.hover(20)
            total, _ = measure(editor, f"{name} grass_shade {shade:g}")
            totals.setdefault(shade, []).append(total)
            if len(totals[shade]) == 1:
                tool("capture_screenshot", {"max_width": 3840, "file_name": f"foliage_shade_{name}_{shade:g}"})
        off = sum(totals[0.0]) / len(totals[0.0])
        on = sum(totals[1.0]) / len(totals[1.0])
        print(f"foliage_probe: {name}: the grass's shade costs {on - off:+.2f} ms GPU")
    tool("set_render_settings", {"grass_shade": 1.0})


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    editor = Editor(sys.argv[1], args, "foliage_probe", timeout=3600)
    try:
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"foliage_probe: {info['adapter']} ({info['backend']})")
        width, height = set_resolution(editor, *size)
        print(f"foliage_probe: {width}x{height} pixels")
        town_h = sandbox.build_town(tool)
        tool("set_time", {"on": False})
        steps = set(os.environ.get("FOLIAGE_STEPS", "places,shade,stomp,masks").replace(" ", "").split(","))
        with tempfile.TemporaryDirectory() as folder:
            foliage_layers(tool, folder)
            editor.hover(60)
            for name, (at, look) in PLACES.items() if "places" in steps else ():
                heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
                position = [at[0], heights[0] + at[1], at[2]]
                look_at = [look[0], heights[1] + look[1], look[2]]
                tool("set_camera", {"position": position, "look_at": look_at})
                editor.hover(90)  # its ground uploaded, meshes streamed
                on, _ = measure(editor, f"{name} foliage on")
                tool("capture_screenshot", {"max_width": 3840, "file_name": f"foliage_{name}_on"})
                tool("set_render_settings", {"foliage": False})
                editor.hover(10)
                off, _ = measure(editor, f"{name} foliage off")
                tool("set_render_settings", {"foliage": True})
                editor.hover(10)
                again, _ = measure(editor, f"{name} foliage on again")
                print(f"foliage_probe: {name}: foliage costs {((on + again) / 2 - off):.2f} ms GPU")
                if name == "field":
                    tool("set_render_settings", {"foliage_distance": 2.0})
                    editor.hover(30)
                    measure(editor, f"{name} reach x2")
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"foliage_{name}_reach2"})
                    tool("set_render_settings", {"foliage_distance": 1.0})
                    tool("set_render_settings", {"debug_view": "lighting"})
                    editor.hover(20)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"foliage_{name}_lighting"})
                    tool("set_render_settings", {"debug_view": "lit"})
                    editor.hover(10)
            if "shade" in steps:
                grass_shade(editor, tool)
            if "stomp" in steps:
                stomps(editor, tool)
            if "masks" in steps:
                grass_masks(editor, tool)
        return 0
    finally:
        editor.close()


def stomps(editor, tool):
    """A crater and a line of footprints in the field, seen from above it, as it stands again."""
    h = tool("get_terrain", {"points": [[70.0, 55.0]]})["heights"][0]
    tool("set_camera", {"position": [62.0, h + 9.0, 40.0], "look_at": [70.0, h, 55.0]})
    tool("simulate", {"on": True})
    tool("dent_ground", {"point": [70.0, 0.0, 55.0], "radius": 4.0, "depth": 1.0})
    for k in range(6):
        tool("dent_ground", {"point": [64.0 + 2.2 * k, 0.0, 47.0 + 1.5 * k], "radius": 0.5, "depth": 0.06,
                             "stretch": 2.2, "yaw": 34})
    editor.hover(30)
    measure(editor, "stomped")
    tool("capture_screenshot", {"max_width": 3840, "file_name": "foliage_stomp_now"})
    started = time.monotonic()
    while time.monotonic() - started < 45:
        editor.hover(10)
    tool("capture_screenshot", {"max_width": 3840, "file_name": "foliage_stomp_45s"})
    while time.monotonic() - started < 100:
        editor.hover(10)
    measure(editor, "stood up")
    tool("capture_screenshot", {"max_width": 3840, "file_name": "foliage_stomp_100s"})
    tool("simulate", {"on": False})


if __name__ == "__main__":
    sys.exit(main())
