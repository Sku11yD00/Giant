#!/usr/bin/env python3
"""Modular buildings to look at: not a gate (it fails nothing, but says what looks or goes wrong).

    python building_probe.py giant_editor.exe [--small] [editor options, as --backend null --hidden]

At 3840 x 2160 (or 1920 x 1080 with --small) it builds, with the commands the editor's Build tool and
Building panel run:
  1. the Add menu's grey-box house (add_grey_box_building), seen from outside and from inside by its stairs
  2. a block of five storeys round an L-shaped outline, and a row of houses of every roof
  3. swaps: a wall of the house made a window, then a door, then the wall again; variants of a set made
     from a folder stepped through (swap_building_pieces)
  4. a set made from a folder of mesh files written here (make_building_set), and a house of it
  5. a blast in the block's ground storey while simulating: what stands after it
  6. the editor with the Building panel open and a piece picked (the Building piece card)
It prints what each step returned and the frame times, and saves pictures as screenshots/building_<n>_<name>.png
next to the editor.
"""
import json
import os
import struct
import sys
import tempfile
import time

from gate_common import Editor, describe, frame_stats
from n2_gate import ALL_ON, set_resolution, settle


def box_glb(lo, hi, name, material):
    """A GLB of one box from `lo` to `hi`, of one material."""
    x0, y0, z0 = lo
    x1, y1, z1 = hi
    pos = [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0), (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]
    tris = [(0, 2, 1), (0, 3, 2), (4, 5, 6), (4, 6, 7), (0, 1, 5), (0, 5, 4), (2, 3, 7), (2, 7, 6), (1, 2, 6), (1, 6, 5),
            (0, 4, 7), (0, 7, 3)]
    p = b"".join(struct.pack("<3f", *q) for q in pos)
    t = b"".join(struct.pack("<3I", *q) for q in tris)
    gltf = {"asset": {"version": "2.0"}, "buffers": [{"byteLength": len(p) + len(t)}],
            "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(p)},
                            {"buffer": 0, "byteOffset": len(p), "byteLength": len(t)}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 8, "type": "VEC3",
                           "min": [x0, y0, z0], "max": [x1, y1, z1]},
                          {"bufferView": 1, "componentType": 5125, "count": 36, "type": "SCALAR"}],
            "materials": [{"name": material}],
            "meshes": [{"name": name, "primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]}],
            "nodes": [{"name": name, "mesh": 0}], "scenes": [{"nodes": [0]}], "scene": 0}
    text = json.dumps(gltf, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    body = p + t
    body += b"\0" * (-len(body) % 4)
    total = 12 + 8 + len(text) + 8 + len(body)
    return (struct.pack("<3I", 0x46546C67, 2, total) + struct.pack("<2I", len(text), 0x4E4F534A) + text
            + struct.pack("<2I", len(body), 0x004E4942) + body)


def write_kit_folder(folder):
    """A folder of modular pieces of a 3 x 3 m module, named as an art pack names them."""
    w, h, t = 3.0, 3.0, 0.2
    files = {
        "SM_Wall_Brick_A.glb": ((0, 0, -t / 2), (w, h, t / 2), "brick"),
        "SM_Wall_Brick_B.glb": ((0, 0, -t / 2), (w, h, t / 2), "plaster"),
        "SM_Wall_Brick_C.glb": ((0, 0, -t / 2), (w, h, t / 2), "concrete"),
        "SM_Wall_Window_A.glb": ((0, 0, -t / 2), (w, 1.0, t / 2), "brick"),
        "SM_Wall_Door_A.glb": ((0, 2.2, -t / 2), (w, h, t / 2), "brick"),
        "SM_Corner_Post.glb": ((-t / 2, 0, -t / 2), (t / 2, h, t / 2), "concrete"),
        "SM_Floor_Wood.glb": ((0, -0.2, 0), (w, 0, w), "wood"),
        "SM_Roof_Tile.glb": ((0, 0, 0), (w, 0.15, w), "roof tiles"),
        "SM_Stairs_A.glb": ((0, 0, 0), (w, 0.3, w / 2), "wood"),
        "Panel_Unknown.glb": ((0, 0, 0), (1, 1, 1), "metal"),
    }
    for name, (lo, hi, material) in files.items():
        with open(os.path.join(folder, name), "wb") as f:
            f.write(box_glb(lo, hi, name[:-4], material))
    return len(files)


class Probe:
    def __init__(self, editor):
        self.editor = editor
        self.tool = editor.tool
        self.shot = 0
        self.wrong = []

    def say(self, text):
        print(f"building_probe: {text}", flush=True)

    def bad(self, text):
        self.wrong.append(text)
        self.say(f"LOOKS WRONG: {text}")

    def run(self, name, args):
        """A command, timed; a failure is said and None returned."""
        began = time.perf_counter()
        try:
            value = self.tool(name, args)
        except RuntimeError as error:
            self.bad(f"{name} failed: {error}")
            return None
        ms = (time.perf_counter() - began) * 1000.0
        short = {k: (len(v) if isinstance(v, (list, dict)) else v) for k, v in value.items()}
        self.say(f"{name} ({ms:.0f} ms): {json.dumps(short)[:400]}")
        return value

    def look(self, name, position, look_at, frames=1500):
        self.tool("set_camera", {"position": position, "look_at": look_at})
        settle(self.editor, frames)
        recorded = self.editor.begin_frames()
        times = []
        for _ in range(4):
            self.editor.hover(30)
            times, recorded = self.editor.read_frames(times, recorded)
        self.editor.end_frames(times)
        frame = self.editor.last_frame()
        self.shot += 1
        file_name = f"building_{self.shot:02d}_{name}"
        self.tool("capture_screenshot", {"max_width": 3840, "file_name": file_name})
        self.say(f"picture {file_name}: {describe(frame_stats(times))}; instances {frame.get('instances', '?')}, "
                 f"overflow {frame.get('overflow', '?')}")


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    options = [a for a in sys.argv[2:] if a != "--small"]  # (the rest go to the editor: --backend null --hidden)
    size = (1920, 1080) if "--small" in sys.argv else (3840, 2160)
    editor = Editor(sys.argv[1], options, "building_probe", timeout=1500)
    probe = Probe(editor)
    tool, run, say = probe.tool, probe.run, probe.say
    try:
        info = tool("get_engine_info")
        say(f"{info['adapter']} ({info['backend']}), version {info.get('version', '?')}")
        width, height = set_resolution(editor, *size)
        say(f"{width}x{height} pixels")
        tool("new_scene")
        tool("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
        tool("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
        tool("set_render_settings", ALL_ON)

        # 1. The Add menu's house.
        house = run("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
        if house:
            ys = [tool("get_entity", {"id": i})["position"][1] for i in house["ids"][:40]]
            if min(ys) > 0.05 or min(ys) < -0.05:
                probe.bad(f"the house's lowest piece is at {min(ys):.2f} m, not on the ground")
            if house.get("no_stairs"):
                probe.bad(f"no stairs: {house['no_stairs']}")
        probe.look("house_front", [0.0, 4.0, 6.0], [0.0, 3.0, -16.0])
        probe.look("house_corner", [-16.0, 9.0, -2.0], [0.0, 3.0, -16.0])
        probe.look("house_inside", [-3.0, 1.7, -14.5], [4.0, 2.0, -18.0])
        probe.look("house_upstairs", [-3.0, 4.7, -14.5], [4.0, 4.0, -18.0])

        # 2. A block of five storeys round an L, and a row of houses of every roof.
        w = 4.0
        ell = [[40, 0, -40], [40 + 6 * w, 0, -40], [40 + 6 * w, 0, -40 + 3 * w], [40 + 3 * w, 0, -40 + 3 * w],
               [40 + 3 * w, 0, -40 + 6 * w], [40, 0, -40 + 6 * w]]
        block = run("build_building", {"set": "grey box", "points": ell, "storeys": 5})
        probe.look("block", [20.0, 14.0, 10.0], [52.0, 7.0, -28.0])
        probe.look("block_far", [-60.0, 30.0, 80.0], [52.0, 7.0, -28.0])
        for n, (roof, storeys) in enumerate((("gable", 1), ("flat", 2), ("gable", 3), ("auto", 2), ("none", 1))):
            x = -70.0 + 16.0 * n
            pts = [[x, 0, 40], [x + 3 * w, 0, 40], [x + 3 * w, 0, 40 + 2 * w], [x, 0, 40 + 2 * w]]
            run("build_building", {"set": "grey box", "points": pts, "storeys": storeys, "roof": roof, "pitch": 30 + 5 * n,
                                   "windows": n % 3})
        probe.look("row", [-40.0, 12.0, 80.0], [-38.0, 3.0, 44.0])

        # 3. Swaps on the first house: a wall made a window, a door, a wall again.
        if house:
            walls = [i for i in house["ids"] if tool("get_entity", {"id": i}).get("name") == "wall"][:6]
            for role in ("window", "door", "wall"):
                run("swap_building_pieces", {"ids": walls, "role": role})
                if role != "wall":
                    probe.look(f"swapped_{role}", [0.0, 4.0, 6.0], [0.0, 3.0, -16.0], frames=600)
            undone = run("undo", {})
            say(f"undo after the swaps: {undone}")
            run("redo", {})

        # 4. A set made from a folder of files, a house of it, its variants stepped through.
        folder = tempfile.mkdtemp(prefix="giant_building_probe_")
        count = write_kit_folder(folder)
        made = run("make_building_set", {"name": "brick kit", "folder": folder.replace("\\", "/")})
        if made:
            say(f"of {count} files: {len(made.get('pieces', []))} pieces, unsorted {made.get('unsorted')}, "
                f"module {made.get('width')} x {made.get('height')} x {made.get('thickness')} m")
            if abs(made.get("width", 0) - 3.0) > 0.01:
                probe.bad(f"the set's module width is {made.get('width')}, the walls are 3 m")
            pts = [[-60, 0, -40], [-60 + 12, 0, -40], [-60 + 12, 0, -40 + 9], [-60, 0, -40 + 9]]
            kit_house = run("build_building", {"set": "brick kit", "points": pts, "storeys": 3})
            probe.look("kit_house", [-75.0, 9.0, -18.0], [-54.0, 4.0, -36.0])
            if kit_house:
                walls = [i for i in kit_house["ids"] if tool("get_entity", {"id": i}).get("name") == "wall"][:8]
                for step in range(2):
                    run("swap_building_pieces", {"ids": walls})
                probe.look("kit_house_variants", [-75.0, 9.0, -18.0], [-54.0, 4.0, -36.0], frames=600)
                if kit_house.get("no_stairs"):
                    say(f"(its stairs were left out: {kit_house['no_stairs']})")

        # 5. A blast in the block's ground storey.
        if block:
            tool("set_camera", {"position": [20.0, 14.0, 10.0], "look_at": [52.0, 7.0, -28.0]})
            run("simulate", {"on": True})
            run("explode", {"position": [46.0, 1.0, -34.0], "kilograms": 40.0})
            editor.hover(240)
            probe.look("block_blast", [20.0, 14.0, 10.0], [52.0, 7.0, -28.0], frames=300)
            editor.hover(600)
            probe.look("block_after", [20.0, 14.0, 10.0], [52.0, 7.0, -28.0], frames=300)
            run("simulate", {"on": False})

        # 6. The editor's places: the Building panel open, the Build tool on, a piece picked.
        run("show_panel", {"name": "Building"})
        run("show_panel", {"name": "Details"})
        run("set_viewport_tool", {"tool": "build", "build_mode": "building", "build_storeys": 3})
        if house:
            run("select_entity", {"id": house["ids"][0]})
        probe.look("editor_panels", [0.0, 4.0, 6.0], [0.0, 3.0, -16.0], frames=300)

        scene = tool("get_scene")
        say(f"the scene: {len(scene.get('entities', []))} things, {len(tool('get_building_sets').get('sets', []))} building sets")
        log = tool("get_log")
        for entry in [e for e in log.get("entries", []) if e.get("level") in ("warning", "error")][-15:]:
            say(f"log {entry.get('level')}: {entry.get('text')}")
        say(f"{len(probe.wrong)} things look wrong" + ("" if not probe.wrong else ": " + "; ".join(probe.wrong)))
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
