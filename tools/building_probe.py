#!/usr/bin/env python3
"""Modular buildings to look at: not a gate (it fails nothing, but says what looks or goes wrong).

    python building_probe.py giant_editor.exe [--small] [--quick] [editor options, as --backend null --hidden]

At 3840 x 2160 (or 1920 x 1080 with --small) it builds, with the commands the editor's Build tool and
Building panel run:
  1. the Add menu's grey-box house (add_grey_box_building), seen from outside and from inside by its stairs
  2. a block of five storeys round an L-shaped outline, and a row of houses of every roof
  3. swaps: a wall of the house made a window, then a door, then the wall again; variants of a set made
     from a folder stepped through (swap_building_pieces)
  4. a set made from a folder of mesh files written here (make_building_set), and a house of it
     (its files read in the background, the frames timed meanwhile), and one of heavy files
  5. a blast in the block's ground storey while simulating: what stands after it
  6. the editor with the Building panel open and a piece picked (the Building piece card)
It prints what each step returned and the frame times, and saves pictures as screenshots/building_<n>_<name>.png
next to the editor.
"""
import json
import math
import os
import struct
import sys
import tempfile
import time
import zlib

from gate_common import Editor, describe, frame_stats, worst_frame
from n2_gate import ALL_ON, set_resolution, settle


def boxes_glb(boxes, name, material):
    """A GLB of one mesh of `boxes` ((lo, hi) each), of one material."""
    pos, tris = [], []
    for (x0, y0, z0), (x1, y1, z1) in boxes:
        n = len(pos)
        pos += [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0), (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]
        tris += [tuple(n + k for k in t) for t in ((0, 2, 1), (0, 3, 2), (4, 5, 6), (4, 6, 7), (0, 1, 5), (0, 5, 4), (2, 3, 7),
                                                    (2, 7, 6), (1, 2, 6), (1, 6, 5), (0, 4, 7), (0, 7, 3))]
    p = b"".join(struct.pack("<3f", *q) for q in pos)
    t = b"".join(struct.pack("<3I", *q) for q in tris)
    gltf = {"asset": {"version": "2.0"}, "buffers": [{"byteLength": len(p) + len(t)}],
            "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(p)},
                            {"buffer": 0, "byteOffset": len(p), "byteLength": len(t)}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": len(pos), "type": "VEC3",
                           "min": [min(q[k] for q in pos) for k in range(3)], "max": [max(q[k] for q in pos) for k in range(3)]},
                          {"bufferView": 1, "componentType": 5125, "count": len(tris) * 3, "type": "SCALAR"}],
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


def png(width, height, pixel):
    """A PNG of `pixel(x, y)` -> (r, g, b), 8 bits each."""
    rows = b"".join(b"\0" + bytes(c for x in range(width) for c in pixel(x, y)) for y in range(height))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def brick_pixel(x, y):
    """Six bricks across and eight courses, each other course half a brick along; a pale mortar line round each."""
    course = y // 16
    along = (x + (32 if course % 2 else 0)) % 64
    if y % 16 < 2 or along < 2:
        return (196, 190, 178)
    shade = 12 * ((x + (32 if course % 2 else 0)) // 64 * 7 + course * 3) % 5
    return (150 + shade, 62 + shade // 2, 48)


def tile_pixel(x, y):
    """Four courses of roof tiles, each darkening towards its lower edge (so which way up it lies shows), a dark
    gap between tiles, each other course half a tile along."""
    course = y // 32
    along = (x + (16 if course % 2 else 0)) % 32
    if along < 2:
        return (40, 22, 18)
    down = (y % 32) / 32.0
    return (int(176 - 90 * down), int(84 - 40 * down), int(58 - 26 * down))


def pictured_glb(lo, hi, name, material, picture, repeat_u, repeat_v):
    """A GLB of one box from `lo` to `hi` with `picture` (a PNG) laid on it by the metre: one picture every
    `repeat_u` m along x and `repeat_v` m down the wall (a slab, wider than it is high: along x and z)."""
    (x0, y0, z0), (x1, y1, z1) = lo, hi
    flat = (y1 - y0) < (z1 - z0)
    faces = [((0, 0, 1), [(x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]),
             ((0, 0, -1), [(x1, y0, z0), (x0, y0, z0), (x0, y1, z0), (x1, y1, z0)]),
             ((1, 0, 0), [(x1, y0, z1), (x1, y0, z0), (x1, y1, z0), (x1, y1, z1)]),
             ((-1, 0, 0), [(x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0)]),
             ((0, 1, 0), [(x0, y1, z1), (x1, y1, z1), (x1, y1, z0), (x0, y1, z0)]),
             ((0, -1, 0), [(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)])]
    pos, nor, uvs, tris = [], [], [], []
    for normal, corners in faces:
        n = len(pos)
        for (x, y, z) in corners:
            pos.append((x, y, z))
            nor.append(normal)
            if flat:
                uvs.append((x / repeat_u, (z if normal[1] else y) / repeat_v))
            else:
                uvs.append(((x if not normal[0] else z) / repeat_u, (y1 - (y if not normal[1] else z)) / repeat_v))
        tris += [(n, n + 1, n + 2), (n, n + 2, n + 3)]
    parts = [b"".join(struct.pack("<3f", *q) for q in pos), b"".join(struct.pack("<3f", *q) for q in nor),
             b"".join(struct.pack("<2f", *q) for q in uvs), b"".join(struct.pack("<3I", *q) for q in tris),
             picture + b"\0" * (-len(picture) % 4)]
    views, at = [], 0
    for part in parts:
        views.append({"buffer": 0, "byteOffset": at, "byteLength": len(part)})
        at += len(part)
    views[4]["byteLength"] = len(picture)
    gltf = {"asset": {"version": "2.0"}, "buffers": [{"byteLength": at}], "bufferViews": views,
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": len(pos), "type": "VEC3",
                           "min": [min(q[k] for q in pos) for k in range(3)], "max": [max(q[k] for q in pos) for k in range(3)]},
                          {"bufferView": 1, "componentType": 5126, "count": len(pos), "type": "VEC3"},
                          {"bufferView": 2, "componentType": 5126, "count": len(pos), "type": "VEC2"},
                          {"bufferView": 3, "componentType": 5125, "count": len(tris) * 3, "type": "SCALAR"}],
            "images": [{"bufferView": 4, "mimeType": "image/png"}], "samplers": [{"wrapS": 10497, "wrapT": 10497}],
            "textures": [{"source": 0, "sampler": 0}],
            "materials": [{"name": material, "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.85}}],
            "meshes": [{"name": name, "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
            "nodes": [{"name": name, "mesh": 0}], "scenes": [{"nodes": [0]}], "scene": 0}
    text = json.dumps(gltf, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    body = b"".join(parts)
    total = 12 + 8 + len(text) + 8 + len(body)
    return (struct.pack("<3I", 0x46546C67, 2, total) + struct.pack("<2I", len(text), 0x4E4F534A) + text
            + struct.pack("<2I", len(body), 0x004E4942) + body)


def write_pictured_folder(folder):
    """A folder of a 3 x 3 m module whose wall and roof carry a picture: brick walls (a picture 1.5 m wide and
    1 m high) and tiled roof slabs (1.5 m each way), and a plain floor. No gable and no hip piece: those are made."""
    files = {
        "SM_Wall_Brick.glb": pictured_glb((0, 0, -0.1), (3.0, 3.0, 0.1), "SM_Wall_Brick", "brick", png(192, 128, brick_pixel), 1.5, 1.0),
        "SM_Roof_Tile.glb": pictured_glb((0, -0.15, 0), (3.0, 0, 3.0), "SM_Roof_Tile", "roof tiles", png(128, 128, tile_pixel), 1.5, 1.5),
        "SM_Gutter.glb": pictured_glb((0, -0.14, 0), (3.0, 0, 0.12), "SM_Gutter", "zinc", png(192, 128, brick_pixel), 1.5, 1.0),
        "SM_Fascia.glb": boxes_glb([((0, -0.2, 0), (3.0, 0, 0.05))], "SM_Fascia", "white board"),
        "SM_Floor_Wood.glb": boxes_glb([((0, -0.2, 0), (3.0, 0, 3.0))], "SM_Floor_Wood", "wood"),
    }
    for name, data in files.items():
        with open(os.path.join(folder, name), "wb") as f:
            f.write(data)
    return len(files)


def write_kit_folder(folder):
    """A folder of modular pieces of a 3 x 3 m module, named as an art pack names them: whole walls, a wall
    round a window, a wall round a doorway, a post, a floor, a roof slab, a flight of steps, and one file
    whose name says nothing."""
    w, h, t = 3.0, 3.0, 0.2
    a, b = -t / 2, t / 2
    wall = [((0, 0, a), (w, h, b))]
    window = [((0, 0, a), (w, 0.9, b)), ((0, 2.1, a), (w, h, b)), ((0, 0.9, a), (0.9, 2.1, b)), ((2.1, 0.9, a), (w, 2.1, b))]
    door = [((0, 2.1, a), (w, h, b)), ((0, 0, a), (1.0, 2.1, b)), ((2.0, 0, a), (w, 2.1, b))]
    steps = [((w * k / 12, 0, 0), (w * (k + 1) / 12, h * (k + 1) / 12, w / 2)) for k in range(12)]
    files = {
        "SM_Wall_Brick_A.glb": (wall, "brick"),
        "SM_Wall_Brick_B.glb": (wall, "plaster"),
        "SM_Wall_Brick_C.glb": (wall, "concrete"),
        "SM_Wall_Window_A.glb": (window, "brick"),
        "SM_Wall_Door_A.glb": (door, "brick"),
        "SM_Corner_Post.glb": ([((a, 0, a), (b, h, b))], "concrete"),
        "SM_Floor_Wood.glb": ([((0, -0.2, 0), (w, 0, w))], "wood"),
        "SM_Roof_Tile.glb": ([((0, -0.15, 0), (w, 0, w))], "roof tiles"),
        "SM_Stairs_A.glb": (steps, "wood"),
        "Panel_Unknown.glb": ([((0, 0, 0), (1, 1, 1))], "metal"),
    }
    for name, (boxes, material) in files.items():
        with open(os.path.join(folder, name), "wb") as f:
            f.write(boxes_glb(boxes, name[:-4], material))
    return len(files)


def write_heavy_folder(folder, walls, rows):
    """`walls` wall files of `rows` rows of `rows` bricks each, every brick a box of its own, all different, a floor and a roof."""
    files = {
        "SM_Floor_Heavy.glb": boxes_glb([((0, -0.2, 0), (3.0, 0, 3.0))], "SM_Floor_Heavy", "wood"),
        "SM_Roof_Heavy.glb": boxes_glb([((0, -0.15, 0), (3.0, 0, 3.0))], "SM_Roof_Heavy", "roof tiles"),
    }
    step = 3.0 / rows
    for wall in range(walls):
        bricks = []
        for row in range(rows):
            for column in range(rows):
                out = 0.09 + 0.01 * ((row * 7 + column * 3 + wall) % 5) / 4.0
                bricks.append(((column * step, row * step, -out), ((column + 1) * step, (row + 1) * step, out)))
        files[f"SM_Wall_Heavy_{wall:02d}.glb"] = boxes_glb(bricks, f"SM_Wall_Heavy_{wall:02d}", "brick")
    for name, data in files.items():
        with open(os.path.join(folder, name), "wb") as f:
            f.write(data)
    return len(files)


QUICK = "--quick" in sys.argv  # (to try the script itself: hardly any waiting)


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

    def run_behind(self, name, args):
        """A building command whose files are read in the background, asked again until it is done, as the
        editor does each frame; the frames timed all the while."""
        began = time.perf_counter()
        recorded = self.editor.begin_frames()
        times = []
        asked = 0
        value = None
        try:
            while True:
                value = self.tool(name, {**args, "background": True})
                asked += 1
                self.editor.hover(4)
                times, recorded = self.editor.read_frames(times, recorded)
                if not value.get("loading"):
                    break
                if time.perf_counter() - began > 600.0:
                    self.bad(f"{name} still loads after ten minutes: {json.dumps(value)[:300]}")
                    value = None
                    break
        except RuntimeError as error:
            self.bad(f"{name} failed: {error}")
            value = None
        self.editor.end_frames(times)
        self.say(f"{name} in the background ({(time.perf_counter() - began) * 1000.0:.0f} ms, asked {asked} times): {describe(frame_stats(times))}")
        worst = worst_frame(self.editor.slow, self.editor.typicals)
        if worst:
            self.say(f"  {worst}")
        return value

    def look(self, name, position, look_at, frames=1500):
        self.tool("set_camera", {"position": position, "look_at": look_at})
        settle(self.editor, 30 if QUICK else frames)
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
    options = [a for a in sys.argv[2:] if a not in ("--small", "--quick")]  # (the rest go to the editor: --backend null --hidden)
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
            things = [tool("get_entity", {"id": i}) for i in house["ids"]]
            names = [str(e.get("name")) for e in things]
            say("the house: " + ", ".join(f"{names.count(n)} {n}" for n in sorted(set(names))))
            for e in things:
                if e.get("name") in ("door", "stairs", "gable"):
                    say(f"  {e['name']} at {[round(v, 2) for v in e['position']]}, kit {e.get('kit')}")
            if names.count("door") != 1 or names.count("stairs") != 1 or names.count("gable") != 2:
                probe.bad("the house should have 1 door, 1 flight of stairs and 2 gable ends")
        # (The house is 12 x 8 m round (0, -16): its long sides face -z and +z, its gable ends -x and +x.)
        probe.look("house_gable_end", [-22.0, 5.0, -16.0], [0.0, 4.5, -16.0])
        probe.look("house_long_side", [0.0, 4.0, 6.0], [0.0, 3.0, -16.0])
        probe.look("house_other_side", [2.0, 5.0, -40.0], [0.0, 3.0, -16.0])
        probe.look("house_corner", [-16.0, 9.0, -2.0], [0.0, 3.0, -16.0])
        probe.look("house_inside", [-5.0, 1.7, -13.5], [5.0, 1.5, -19.0])
        probe.look("house_inside_back", [5.0, 1.7, -18.5], [-5.0, 1.5, -13.0])
        probe.look("house_upstairs", [-5.0, 4.7, -13.5], [5.0, 4.5, -19.0])
        probe.look("house_under_roof", [0.0, 4.2, -16.0], [-6.0, 7.0, -16.0])
        # (What a fault along the gable's roof line is made by: the same view with the light's parts off, then
        # with culling off, then with no antialiasing. Where it goes, that part makes it.)
        for name, off in (("no_light", {"gi": False, "reflections": False, "screen_space_reflections": False,
                                        "ambient_occlusion": False, "contact_shadows": False}),
                          ("no_culling", {"gpu_culling": False, "occlusion_culling": False}),
                          ("no_antialiasing", {"antialiasing": False, "specular_antialiasing": False})):
            tool("set_render_settings", off)
            probe.look("house_upstairs_" + name, [-5.0, 4.7, -13.5], [5.0, 4.5, -19.0], frames=300)
            tool("set_render_settings", ALL_ON)

        # (Its stairs in daylight: the same house of two storeys with no roof, looked into from above.)
        open_pts = [[100, 0, 40], [112, 0, 40], [112, 0, 48], [100, 0, 48]]
        open_house = run("build_building", {"set": "grey box", "points": open_pts, "storeys": 2, "roof": "none"})
        if open_house:
            flights = [tool("get_entity", {"id": i}) for i in open_house["ids"]]
            flights = [e for e in flights if e.get("name") == "stairs"]
            say(f"the open house: {len(flights)} flights of stairs" + (f", left out: {open_house['no_stairs']}" if open_house.get("no_stairs") else ""))
            if len(flights) != 1:
                probe.bad("the open house of two storeys should have 1 flight of stairs")
            # (Straight down over the house: the flight may be turned any way round its tile.)
            probe.look("stairs_from_above", [106.0, 22.0, 44.4], [106.0, 0.0, 44.0])
            for e in flights:
                x, _, z = e["position"]
                say(f"  its stairs at {[round(v, 2) for v in e['position']]}, yaw {round(e['rotation']['yaw'], 1)}")
                # (The middle of its tile: the flight lies a module along its own x and z from where it stands.)
                yaw = math.radians(e["rotation"]["yaw"])
                cx = x + (math.cos(yaw) + math.sin(yaw)) * 2.0
                cz = z + (math.cos(yaw) - math.sin(yaw)) * 2.0
                probe.look("stairs_close_from_above", [cx, 14.0, cz + 0.4], [cx, 0.0, cz])

        # 2. A block of five storeys round an L, and a row of houses of every roof.
        w = 4.0
        ell = [[40, 0, -40], [40 + 6 * w, 0, -40], [40 + 6 * w, 0, -40 + 3 * w], [40 + 3 * w, 0, -40 + 3 * w],
               [40 + 3 * w, 0, -40 + 6 * w], [40, 0, -40 + 6 * w]]
        block = run("build_building", {"set": "grey box", "points": ell, "storeys": 5})
        probe.look("block", [20.0, 14.0, 10.0], [52.0, 7.0, -28.0])
        probe.look("block_far", [-60.0, 30.0, 80.0], [52.0, 7.0, -28.0])
        for n, (roof, storeys) in enumerate((("gable", 1), ("flat", 2), ("gable", 3), ("hip", 2), ("none", 1))):
            x = -70.0 + 16.0 * n
            pts = [[x, 0, 40], [x + 3 * w, 0, 40], [x + 3 * w, 0, 40 + 2 * w], [x, 0, 40 + 2 * w]]
            run("build_building", {"set": "grey box", "points": pts, "storeys": storeys, "roof": roof, "pitch": 30 + 5 * n,
                                   "windows": n % 3})
        probe.look("row", [-32.0, 20.0, 104.0], [-32.0, 3.0, 44.0])
        probe.look("hip_roof", [-34.0, 16.0, 62.0], [-16.0, 6.0, 44.0])
        probe.look("hip_roof_from_above", [-16.0, 30.0, 44.5], [-16.0, 6.0, 44.0])

        # 3. Swaps on the first house: a wall made a window, a door, a wall again.
        if house:
            walls = [i for i in house["ids"] if tool("get_entity", {"id": i}).get("name") == "wall"][:6]
            for role in ("window", "door", "wall"):
                run("swap_building_pieces", {"ids": walls, "role": role})
                if role != "wall":
                    probe.look(f"swapped_{role}", [-22.0, 5.0, -10.0], [0.0, 3.0, -16.0], frames=600)
            undone = run("undo", {})
            say(f"undo after the swaps: {undone}")
            run("redo", {})

        # 4. A set made from a folder of files, a house of it, its variants stepped through.
        folder = tempfile.mkdtemp(prefix="giant_building_probe_")
        count = write_kit_folder(folder)
        made = probe.run_behind("make_building_set", {"name": "brick kit", "folder": folder.replace("\\", "/")})
        if made:
            say(f"made for it: {made.get('made')}; misfits: {made.get('misfits')}")
            if "gable" not in (made.get("made") or []):
                probe.bad("the kit's set has no gable made for it")
            if not any("Panel_Unknown" in m.get("file", "") for m in (made.get("misfits") or [])):
                probe.bad("the 1 m crate named Panel was not left out of the kit's set")
            say(f"of {count} files: {len(made.get('pieces', []))} pieces, unsorted {made.get('unsorted')}, "
                f"module {made.get('width')} x {made.get('height')} x {made.get('thickness')} m")
            if abs(made.get("width", 0) - 3.0) > 0.01:
                probe.bad(f"the set's module width is {made.get('width')}, the walls are 3 m")
            pts = [[-60, 0, -40], [-60 + 12, 0, -40], [-60 + 12, 0, -40 + 9], [-60, 0, -40 + 9]]
            kit_house = probe.run_behind("build_building", {"set": "brick kit", "points": pts, "storeys": 3})
            probe.look("kit_house", [-75.0, 9.0, -18.0], [-54.0, 4.0, -36.0])
            if kit_house:
                walls = [i for i in kit_house["ids"] if tool("get_entity", {"id": i}).get("name") == "wall"][:8]
                for step in range(2):
                    run("swap_building_pieces", {"ids": walls})
                probe.look("kit_house_variants", [-75.0, 9.0, -18.0], [-54.0, 4.0, -36.0], frames=600)
                if kit_house.get("no_stairs"):
                    say(f"(its stairs were left out: {kit_house['no_stairs']})")

        # 4b. A set whose wall and roof files carry a picture: its made gable shows the wall's bricks at their
        # size, on up from the wall; a hip roof's made triangles show the tiles lying as the slabs beside them.
        pictured = tempfile.mkdtemp(prefix="giant_building_probe_pictured_")
        write_pictured_folder(pictured)
        made = probe.run_behind("make_building_set", {"name": "pictured kit", "folder": pictured.replace("\\", "/")})
        if made:
            say(f"the pictured kit: made {made.get('made')}, misfits {made.get('misfits')}")
            for role in ("gable", "roof_hip"):
                kit = tool("get_kit", {"name": f"pictured kit: {role}"}) or {}
                wedges = [p.get("mesh", "") for p in kit.get("pieces", []) if p.get("mesh", "").startswith("@wedge/")]
                say(f"  its {role}: {len(wedges)} wedges, {sum('~' in w for w in wedges)} carrying the picture")
                if not wedges or not all("~" in w for w in wedges):
                    probe.bad(f"the pictured kit's made {role} does not carry its file's picture")
            probe.run_behind("build_building", {"set": "pictured kit", "points": [[-60, 0, 60], [-48, 0, 60], [-48, 0, 66], [-60, 0, 66]], "roof": "gable"})
            probe.look("pictured_gable", [-70.0, 3.5, 63.0], [-60.0, 3.5, 63.0])
            probe.look("pictured_gable_corner", [-68.0, 6.0, 54.0], [-58.0, 3.5, 62.0])
            probe.run_behind("build_building", {"set": "pictured kit", "points": [[-30, 0, 60], [-18, 0, 60], [-18, 0, 66], [-30, 0, 66]], "roof": "hip"})
            probe.look("pictured_hip", [-39.0, 8.0, 54.0], [-27.0, 4.0, 62.0])
            probe.look("pictured_hip_above", [-28.0, 16.0, 62.9], [-28.0, 3.0, 63.0])
            # (A corner of its eaves close by: the gutters meet with no hole, their tops level with the tiles.)
            probe.look("pictured_hip_gutter", [-32.6, 3.6, 57.4], [-30.4, 2.8, 59.6])
            # (From inside: no strip along the hips, the made triangles as thick as the tiles beside them.)
            probe.look("pictured_hip_inside", [-25.0, 1.7, 64.5], [-21.0, 3.1, 60.0])
            # A side a module does not fill: its last wall is cut to 1.2 m, its bricks as large as the others'
            # and in line with them; and the roof's eaves and gable end past the walls, from under them.
            cut = probe.run_behind("build_building", {"set": "pictured kit", "points": [[-90, 0, 60], [-79.8, 0, 60], [-79.8, 0, 66], [-90, 0, 66]], "roof": "gable"})
            lined = [tool("get_entity", {"id": i}) for i in (cut or {}).get("ids", [])]
            lined = [str(e.get("kit")) for e in lined if e.get("name") == "roof_edge"]
            gutters, boards = sum("Gutter" in k for k in lined), sum("Fascia" in k for k in lined)
            say(f"  its eaves have {gutters} gutters, its slanting ends {boards} boards")
            if cut and gutters != 8:
                probe.bad("the pictured house's eaves are not all lined with its gutter")
            if cut and boards != 8:
                probe.bad("the pictured house's slanting ends are not all lined with its board")
            if cut and not cut.get("walls_cut"):
                probe.bad("the pictured house of 10.2 m has no wall cut to fit")
            probe.look("pictured_cut_wall", [-81.5, 1.8, 54.5], [-81.5, 1.6, 60.0])
            probe.look("pictured_eaves", [-76.0, 1.7, 56.0], [-81.0, 3.4, 61.0])
            # (Its gable's slanting boards: meeting at the ridge, their low ends closed by the gutters.)
            probe.look("pictured_rake", [-75.5, 5.2, 63.4], [-79.4, 4.6, 63.0])
            probe.look("pictured_rake_corner", [-77.6, 3.6, 57.6], [-79.3, 2.8, 59.5])
            # A flat roof round an L with a corner cut off, no side a whole number of modules: boards all round.
            flat = probe.run_behind("build_building", {"set": "pictured kit", "points": [[-90, 0, 78], [-78, 0, 78], [-78, 0, 84], [-82, 0, 87], [-84, 0, 87], [-84, 0, 91], [-90, 0, 91]], "roof": "flat"})
            if flat and flat.get("no_roof_edges"):
                probe.bad(f"the flat roof has no boards: {flat['no_roof_edges']}")
            probe.look("pictured_flat", [-72.0, 8.0, 72.0], [-83.0, 2.8, 83.0])
            probe.look("pictured_flat_slant", [-80.0, 7.0, 90.0], [-83.0, 3.0, 85.0])
            probe.look("pictured_flat_corner", [-76.6, 3.9, 76.6], [-78.2, 2.9, 78.2])
            # And one of 10.4 by 7.3 m: its tiles end at its walls, none stands out through its boards.
            probe.run_behind("build_building", {"set": "pictured kit", "points": [[-66, 0, 78], [-55.6, 0, 78], [-55.6, 0, 85.3], [-66, 0, 85.3]], "roof": "flat"})
            probe.look("pictured_flat_cut", [-50.0, 8.5, 74.0], [-60.0, 2.5, 82.0])

        # 4c. Heavy files, as a scanned art pack has: walls of single bricks. No frame may wait for them.
        heavy = tempfile.mkdtemp(prefix="giant_building_probe_heavy_")
        count = write_heavy_folder(heavy, 3 if QUICK else 24, 8 if QUICK else 40)
        made = probe.run_behind("make_building_set", {"name": "heavy kit", "folder": heavy.replace("\\", "/")})
        if made:
            say(f"the heavy kit: {count} files")
            tall = probe.run_behind("build_building", {"set": "heavy kit", "points": [[60, 0, 60], [84, 0, 60], [84, 0, 72], [60, 0, 72]], "storeys": 3})
            if tall and not tall.get("ids"):
                probe.bad("the heavy kit's house has no pieces")
            probe.look("heavy_house", [50.0, 9.0, 48.0], [70.0, 4.0, 64.0])

        # 5. A blast in the block's ground storey.
        if block:
            tool("set_camera", {"position": [20.0, 14.0, 10.0], "look_at": [52.0, 7.0, -28.0]})
            run("simulate", {"on": True})
            run("explode", {"position": [46.0, 1.0, -34.0], "kilograms": 40.0})
            editor.hover(20 if QUICK else 240)
            probe.look("block_blast", [20.0, 14.0, 10.0], [52.0, 7.0, -28.0], frames=300)
            editor.hover(60 if QUICK else 600)
            probe.look("block_after", [20.0, 14.0, 10.0], [52.0, 7.0, -28.0], frames=300)
            # (Read while it runs: stopping it puts everything back and clears the counts.)
            after = run("simulate", {"on": True})
            if after is not None and after.get("broken_kits", 0) == 0:
                probe.bad("the blast broke nothing in the block")
            run("simulate", {"on": False})

        # 6. The editor's places: the Building panel open, the Build tool on, a piece picked.
        run("show_panel", {"name": "Building"})
        run("show_panel", {"name": "Details"})
        run("set_viewport_tool", {"tool": "build", "build_mode": "building", "build_storeys": 3})
        if house:
            run("select_entity", {"id": house["ids"][0]})
        probe.look("editor_panels", [0.0, 4.0, 6.0], [0.0, 3.0, -16.0], frames=300)

        cards = run("list_details_cards", {"id": house["ids"][0]}) if house else None
        if cards is not None:
            say(f"the picked piece's cards: {json.dumps(cards)[:600]}")
        log = tool("get_log")
        for entry in [e for e in log.get("entries", []) if e.get("level") in ("warning", "error")][-15:]:
            say(f"log {entry.get('level')}: {entry.get('text')}")
        say(f"{len(probe.wrong)} things look wrong" + ("" if not probe.wrong else ": " + "; ".join(probe.wrong)))
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
