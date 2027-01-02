#!/usr/bin/env python3
"""Checks the Giant Blockout add-on without Blender's window: python test_giant_blockout.py [blockout.glb ...]
(needs `pip install bpy`, the same version of Python as that Blender's; a .glb the editor wrote is opened and sent
back too). Exit code 1: a check failed."""

import json
import math
import os
import random
import struct
import sys
import tempfile
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import bpy  # (first: it brings bmesh)
import bmesh
import giant_blockout as gb
from mathutils import Matrix, Quaternion, Vector

failures = []
ORIGIN = [100000.5, 20.0, -54321.25]


def check(good, what):
    if not good:
        failures.append(what)
        print("FAILED", what)


def near(a, b, by=1e-3):
    return len(a) == len(b) and all(abs(x - y) <= by for x, y in zip(a, b))


# ---- A blockout as the engine writes one ----

def png():
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + b"\xd6\xd6\xd6\xff" * 4 for _ in range(4))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def box_faces(lo, hi):
    (x, y, z), (X, Y, Z) = lo, hi
    return [[(X, y, z), (X, Y, z), (X, Y, Z), (X, y, Z)], [(x, y, Z), (x, Y, Z), (x, Y, z), (x, y, z)],
            [(x, Y, z), (x, Y, Z), (X, Y, Z), (X, Y, z)], [(x, y, Z), (x, y, z), (X, y, z), (X, y, Z)],
            [(x, y, Z), (X, y, Z), (X, Y, Z), (x, Y, Z)], [(x, Y, z), (X, Y, z), (X, y, z), (x, y, z)]]


def normal_of(face):
    n = Vector((0, 0, 0))
    for k in range(1, len(face) - 1):
        n += (Vector(face[k]) - Vector(face[0])).cross(Vector(face[k + 1]) - Vector(face[0]))
    return n.normalized()


def write_blockout(path, things, origin=ORIGIN):
    """things: (id, name, [(colour number, face)], position, rotation xyzw, extras). Y up, each face corners of its own."""
    data = bytearray()
    views, accessors, meshes, nodes = [], [], [], []
    colours = [(0.8, 0.1, 0.1, 1.0), (0.1, 0.6, 0.2, 1.0), (0.1, 0.2, 0.9, 1.0), (0.55, 0.55, 0.55, 1.0)]

    def put(raw):
        while len(data) % 4:
            data.append(0)
        views.append({"buffer": 0, "byteOffset": len(data), "byteLength": len(raw)})
        data.extend(raw)
        return len(views) - 1

    def accessor(rows, kind, letter, code):
        flat = [v for r in rows for v in r] if kind != "SCALAR" else rows
        accessors.append({"bufferView": put(struct.pack(f"<{len(flat)}{letter}", *flat)), "componentType": code, "count": len(rows), "type": kind})
        return len(accessors) - 1

    for thing_id, name, faces, at, turn, extras in things:
        prims = []
        for colour in sorted({c for c, _ in faces}):
            p, n, u, i = [], [], [], []
            for c, face in faces:
                if c != colour:
                    continue
                base = len(p)
                up = normal_of(face)
                axis = max(range(3), key=lambda a: abs(up[a]))
                for v in face:
                    p.append(v)
                    n.append(tuple(up))
                    u.append((v[0], v[2]) if axis == 1 else (v[2], -v[1]) if axis == 0 else (v[0], -v[1]))
                for k in range(1, len(face) - 1):
                    i += [base, base + k, base + k + 1]
            prims.append({"attributes": {"POSITION": accessor(p, "VEC3", "f", 5126), "NORMAL": accessor(n, "VEC3", "f", 5126),
                                         "TEXCOORD_0": accessor(u, "VEC2", "f", 5126)},
                          "indices": accessor(i, "SCALAR", "I", 5125), "material": colour})
        meshes.append({"name": name, "primitives": prims})
        nodes.append({"name": name, "mesh": len(meshes) - 1, "translation": at, "rotation": turn, "extras": {"giant_id": thing_id, **extras}})
    image = put(png())
    gltf = {"asset": {"version": "2.0"}, "scene": 0,
            "scenes": [{"nodes": list(range(len(nodes))), "extras": {"giant_origin": origin, "giant_units": "metres", "giant_up": "y"}}],
            "nodes": nodes, "meshes": meshes, "accessors": accessors, "bufferViews": views, "buffers": [{"byteLength": len(data)}],
            "images": [{"name": "blockout_grid", "bufferView": image, "mimeType": "image/png"}], "textures": [{"source": 0}],
            "materials": [{"name": "Blockout_%02X%02X%02X" % tuple(round(v * 255) for v in c[:3]),
                           "pbrMetallicRoughness": {"baseColorFactor": c, "metallicFactor": 0.0, "roughnessFactor": 0.9,
                                                    "baseColorTexture": {"index": 0}}} for c in colours]}
    text = json.dumps(gltf).encode()
    text += b" " * (-len(text) % 4)
    while len(data) % 4:
        data.append(0)
    with open(path, "wb") as f:
        f.write(struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(data)))
        f.write(struct.pack("<I4s", len(text), b"JSON") + text + struct.pack("<I4s", len(data), b"BIN\0") + bytes(data))


def coloured_box(lo, hi):
    return [(k % 3, f) for k, f in enumerate(box_faces(lo, hi))]


def fresh():
    bpy.ops.wm.read_factory_settings(use_empty=False)
    try:
        gb.unregister()
    except RuntimeError:
        pass
    gb.register()


# ---- What a file sent back says, as the engine reads it ----

def read_pieces(folder):
    with open(os.path.join(folder, gb.MANIFEST), encoding="utf-8") as f:
        return json.load(f)


def engine_triangles(folder, piece):
    """Its triangles where the engine stands them (Y up, from the origin), as points, and each one's material."""
    glb = gb.Glb(os.path.join(folder, piece["file"]))
    q = piece["rotation"]
    place = Matrix.LocRotScale(Vector(piece["position"]), Quaternion((q[3], q[0], q[1], q[2])), Vector(piece["scale"]))
    nodes = [n for n in glb.json["nodes"] if "mesh" in n]
    check(len(nodes) == 1, piece["name"] + ": one node")
    check(not any(k in nodes[0] for k in ("translation", "rotation", "scale", "matrix")), piece["name"] + ": its node stands at zero")
    out = []
    for p in glb.json["meshes"][nodes[0]["mesh"]]["primitives"]:
        points = [place @ Vector(v) for v in glb.values(p["attributes"]["POSITION"])]
        normals = [place.to_quaternion() @ Vector(v) for v in glb.values(p["attributes"]["NORMAL"])]
        index = glb.values(p["indices"])
        name = glb.json["materials"][p["material"]]["name"] if "material" in p else None
        for k in range(0, len(index), 3):
            out.append(([points[i] for i in index[k:k + 3]], [normals[i] for i in index[k:k + 3]], name))
    return out


def box_of(points):
    return [min(p[a] for p in points) for a in range(3)] + [max(p[a] for p in points) for a in range(3)]


def volume(triangles):
    return sum(t[0].dot(t[1].cross(t[2])) for t, _, _ in triangles) / 6


def blender_points(obj):
    """Where its evaluated corners stand, in the engine's axes and metres."""
    graph = bpy.context.evaluated_depsgraph_get()
    e = obj.evaluated_get(graph)
    mesh = e.to_mesh()
    unit = gb.metres(bpy.context.scene)
    points = [Vector(gb.from_blender(e.matrix_world @ v.co * unit)) for v in mesh.vertices]
    e.to_mesh_clear()
    return points


def check_lands(folder, piece, obj, what):
    triangles = engine_triangles(folder, piece)
    points = [p for t, _, _ in triangles for p in t]
    want = blender_points(obj)
    size = max(1.0, *(abs(v) for v in box_of(want)))
    check(near(box_of(points), box_of(want), 2e-5 * size + 1e-4), f"{what}: {box_of(points)} is not {box_of(want)}")
    # Every corner, not just the box.
    places = {tuple(round(c * 200) for c in p) for p in points}
    lost = [p for p in want if not any(tuple(round(c * 200) + d for c, d in zip(p, (x, y, z))) in places
                                       for x in (-1, 0, 1) for y in (-1, 0, 1) for z in (-1, 0, 1))]
    check(not lost, f"{what}: {len(lost)} corners are not where they were")
    for t, n, _ in triangles:
        out = (t[1] - t[0]).cross(t[2] - t[0])
        if out.length > 1e-8 and out.normalized().dot(n[0]) < 0.1:
            check(False, f"{what}: a face is inside out")
            break
    return triangles


def send(folder, **how):
    result = bpy.ops.giant.send_pieces(directory=folder, **how)
    check(result == {"FINISHED"}, f"sent {how}")
    return {p["name"]: p for p in read_pieces(folder)["pieces"]}


def new_mesh(name, size=1.0, at=(0, 0, 0), material=None):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=size)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    obj.location = at
    if material:
        mesh.materials.append(material)
    bpy.context.scene.collection.objects.link(obj)
    return obj


THINGS = [
    (9007199254740000, "Wall", coloured_box((-2, 0, -0.1), (2, 3, 0.1)), [3.0, 1.0, -7.5], [0, math.sin(0.4), 0, math.cos(0.4)], {"giant_block": "@block/box/4000x3000x200"}),
    (12, "Floor", coloured_box((-5, 0, -5), (5, 0.25, 5)), [0, 0, 0], [0, 0, 0, 1], {"giant_block": "@block/box/10000x250x10000"}),
    (13, "Tilted", coloured_box((-1, 0, -2), (1, 0.5, 2)), [-4, 2, 1], [0.1, 0.2, 0.3, math.sqrt(1 - 0.14)], {}),
]


def test_opens(folder):
    fresh()
    path = os.path.join(folder, "blockout.glb")
    write_blockout(path, THINGS)
    check(bpy.ops.giant.import_blockout(filepath=path) == {"FINISHED"}, "opened")
    scene = bpy.context.scene
    check(list(scene["giant_origin"]) == ORIGIN, "the origin is kept to the last digit")
    blocks = {o.name: o for o in scene.objects if "giant_id" in o}
    check(set(blocks) == {"Wall", "Floor", "Tilted"}, "each thing is an object")
    wall = blocks["Wall"]
    check(wall["giant_id"] == "9007199254740000", "a large id survives")
    check(near(wall.dimensions, (4, 0.2, 3)), f"true size, Z up: {tuple(wall.dimensions)}")
    check(near(wall.location, (3, 7.5, 1)), f"its place: {tuple(wall.location)}")
    for o in blocks.values():
        bm = bmesh.new()
        bm.from_mesh(o.data)
        check(len(bm.verts) == 8 and len(bm.faces) == 6 and all(len(f.verts) == 4 for f in bm.faces), f"{o.name}: 8 corners, 6 quads")
        check(all(e.is_manifold for e in bm.edges) and bm.calc_volume(signed=True) > 0, f"{o.name}: closed, right side out")
        # A loop cut runs all the way round.
        ring = bmesh.ops.subdivide_edgering(bm, edges=[e for e in bm.edges if abs((e.verts[0].co - e.verts[1].co).normalized().x) > 0.9], cuts=1)
        check(len(ring["faces"]) == 8, f"{o.name}: a loop cut goes round")
        bm.free()
        check(gb.untouched(o), f"{o.name}: known as not worked on")
        # Colours: in Solid view, in the materials, and baked.
        check(len(o.material_slots) == 3, f"{o.name}: a material a colour")
        baked = o.data.color_attributes[gb.COLOUR]
        for p in o.data.polygons:
            m = o.material_slots[p.material_index].material
            check(near(m.diffuse_color, m["giant_colour"]) and all(near(baked.data[i].color, m.diffuse_color) for i in p.loop_indices),
                  f"{o.name}: face {p.index} has its colour")
    # Which colour on which side: the engine's +x (colour 0), +y up (colour 2).
    floor = blocks["Floor"]
    for p in floor.data.polygons:
        red, _, blue, _ = floor.material_slots[p.material_index].material.diffuse_color
        if p.normal.x > 0.9:
            check(red > 0.7, "the face along +x is red")
        if p.normal.z > 0.9:
            check(blue > 0.8, "the top is blue")
    picture = next(i for i in bpy.data.images if i.get("giant_image"))
    check(picture.packed_file is not None and tuple(picture.size) == (4, 4), "the grid is kept in the .blend")
    check(scene.objects["Cube"].hide_get(), "Blender's starting cube is out of the way")
    check(bpy.ops.giant.send_pieces.poll(), "can send")
    # Not worked on: nothing to send.
    try:
        said = bpy.ops.giant.send_pieces(directory=os.path.join(folder, "none"))
    except RuntimeError as e:
        said = str(e)
    check("No pieces" in str(said), f"nothing worked on, nothing sent: {said}")
    # Opened again: updated in place; what was worked on stays.
    wall.data.vertices[0].co.x -= 1
    moved = [list(t) for t in THINGS]
    moved[1][3] = [0, 5, 0]
    moved = moved[:2] + [(14, "New", coloured_box((0, 0, 0), (1, 1, 1)), [0, 0, 0], [0, 0, 0, 1], {})]
    write_blockout(path, moved)
    bpy.ops.giant.import_blockout(filepath=path)
    bpy.context.view_layer.update()
    check(near(floor.location, (0, 0, 5)) and gb.untouched(floor), "a block moved in Giant moved here")
    check(not gb.untouched(wall) and len([o for o in scene.objects if o.get("giant_id") == wall["giant_id"]]) == 1, "the one worked on stays")
    check("New" in scene.objects and "Tilted" in scene.objects, "a new one comes, one not in the file stays")
    check(len([m for m in bpy.data.materials if m.name.startswith("Blockout_")]) == 4 - 1, "materials are shared")
    # From another place in the world.
    write_blockout(path, [(15, "Far", coloured_box((0, 0, 0), (1, 1, 1)), [0, 0, 0], [0, 0, 0, 1], {})], [ORIGIN[0] + 10, ORIGIN[1] + 1, ORIGIN[2] + 3])
    bpy.ops.giant.import_blockout(filepath=path)
    check(near(scene.objects["Far"].location, (10, -3, 1)), "a second blockout stands where it stands in the engine")
    check(list(scene["giant_origin"]) == ORIGIN, "and the scene's zero stays")


def test_there_and_back(folder):
    for unit in (1.0, 0.01):
        fresh()
        scene = bpy.context.scene
        scene.unit_settings.scale_length = unit
        path = os.path.join(folder, "blockout.glb")
        write_blockout(path, THINGS)
        bpy.ops.giant.import_blockout(filepath=path)
        bpy.context.view_layer.update()
        tag = f"unit {unit}"
        wall, floor, tilted = (scene.objects[n] for n in ("Wall", "Floor", "Tilted"))
        check(near([v * unit for v in wall.dimensions], (4, 0.2, 3)), f"{tag}: true size")
        # Worked on as it is.
        wall.data.vertices[0].co *= 1.25
        # Copied to a piece and given a modifier.
        for o in bpy.context.selected_objects:
            o.select_set(False)
        tilted.select_set(True)
        bpy.ops.giant.make_pieces()
        piece = bpy.context.active_object
        check(piece.name == "Tilted piece" and tilted.hide_get() and piece.data is not tilted.data, f"{tag}: a piece of its own")
        piece.modifiers.new("Bevel", "BEVEL").width = 0.05 / unit
        bpy.context.view_layer.update()
        out = os.path.join(folder, f"out{unit}")
        sent = send(out)
        read = read_pieces(out)
        check(read["origin"] == ORIGIN, f"{tag}: the origin goes back as it came")
        check(set(sent) == {"Wall", "Tilted piece"}, f"{tag}: what was worked on goes: {set(sent)}")
        check(sent["Wall"]["replaces"] == 9007199254740000 and sent["Tilted piece"]["replaces"] == 13, f"{tag}: and says what it replaces")
        check(sent["Wall"]["scale"] == [1, 1, 1], f"{tag}: scale is in the mesh")
        check(near(sent["Wall"]["position"], THINGS[0][3]) and near(sent["Wall"]["rotation"], THINGS[0][4]), f"{tag}: the same spot: {sent['Wall']}")
        for name, o in (("Wall", wall), ("Tilted piece", piece)):
            got = check_lands(out, sent[name], o, f"{tag} {name}")
            check({m for _, _, m in got} == {"Blockout_CC1A1A", "Blockout_1A9933", "Blockout_1A33E6"}, f"{tag} {name}: its colours go along")
        glb = gb.Glb(os.path.join(out, "Wall.glb"))
        for m in glb.json["materials"]:
            pbr = m["pbrMetallicRoughness"]
            check("baseColorTexture" in pbr and "baseColorFactor" in pbr, f"{tag}: {m['name']} keeps its grid and its colour")
        check(not any("COLOR_0" in p["attributes"] for p in glb.json["meshes"][0]["primitives"]), f"{tag}: no colour twice")


def test_every_kind(folder):
    fresh()
    scene = bpy.context.scene
    path = os.path.join(folder, "blockout.glb")
    write_blockout(path, THINGS)
    bpy.ops.giant.import_blockout(filepath=path)
    rng = random.Random(7)
    for o in list(bpy.context.selected_objects):
        o.select_set(False)
    # Turned, scaled unevenly, mirrored.
    made = {}
    for i in range(12):
        o = new_mesh(f"Box {i}", 1.0)
        o.data.vertices[0].co = (-0.9, -0.7, -0.6)  # (no two sides alike)
        o.rotation_euler = [rng.uniform(-3, 3) for _ in range(3)]
        o.scale = [rng.choice((-1, 1)) * rng.uniform(0.2, 4) for _ in range(3)]
        o.location = [rng.uniform(-50, 50) for _ in range(3)]
        made[o.name] = o
    # Under a parent turned and scaled unevenly: sheared.
    child = new_mesh("Sheared", 1.0, (1, 2, 3))
    child.rotation_euler = (0.5, 0.6, 0.7)
    child.parent = made["Box 1"]
    made["Sheared"] = child
    # A curve with thickness, text, a mirror modifier.
    curve = bpy.data.curves.new("Pipe", "CURVE")
    curve.dimensions = "3D"
    curve.bevel_depth = 0.1
    spline = curve.splines.new("POLY")
    spline.points.add(2)
    for p, at in zip(spline.points, ((0, 0, 0), (2, 0, 0), (2, 1, 3))):
        p.co = (*at, 1)
    pipe = bpy.data.objects.new("Pipe", curve)
    pipe.location = (5, 5, 5)
    scene.collection.objects.link(pipe)
    made["Pipe"] = pipe
    half = new_mesh("Half", 1.0, (9, 9, 0))
    half.data.transform(Matrix.Translation((2, 0, 0)))
    half.modifiers.new("Mirror", "MIRROR")
    made["Half"] = half
    # Equal ones: one file, many places.
    pillar = new_mesh("Pillar", 0.5, (0, 0, 4))
    for i in range(20):
        o = bpy.data.objects.new(f"Pillar {i}", pillar.data)
        o.location = (i, 1, 4)
        o.rotation_euler.z = i * 0.3
        scene.collection.objects.link(o)
        made[o.name] = o
    made["Pillar"] = pillar
    big = bpy.data.objects.new("Pillar big", pillar.data)
    big.scale = (2, 2, 2)
    scene.collection.objects.link(big)
    made["Pillar big"] = big
    # A collection set down twice, its own objects not shown.
    kit = bpy.data.collections.new("Kit")
    for n, x in (("Kit post", 0), ("Kit beam", 1)):
        o = new_mesh(n, 0.3, (x, 0, 0))
        scene.collection.objects.unlink(o)
        kit.objects.link(o)
    for i in range(2):
        e = bpy.data.objects.new(f"Place {i}", None)
        e.instance_type = "COLLECTION"
        e.instance_collection = kit
        e.location = (20 + i * 5, 0, 0)
        e.rotation_euler.z = i
        scene.collection.objects.link(e)
    # Not sent: hidden, no faces, scaled to nothing, a breakable, a lamp.
    new_mesh("Hidden", 1.0).hide_set(True)
    wire = bpy.data.objects.new("Wire", bpy.data.meshes.new("Wire"))
    wire.data.from_pydata([(0, 0, 0), (1, 0, 0)], [(0, 1)], [])
    scene.collection.objects.link(wire)
    new_mesh("Nothing", 1.0).scale = (1, 1, 0)
    new_mesh("Crate", 1.0)["giant_breakable"] = 1
    # Names that are not file names, and two that would be one file.
    for n in ("a/b:c", "a_b_c", "A b C", "CON", "Wand für Tür", "..", "x" * 60):
        made[n] = new_mesh(n, 1.0, (rng.uniform(-9, 9), 0, 0))
    bpy.context.view_layer.update()
    made = {o.name: o for o in made.values()}
    # A copy of a block that still stands.
    copy = scene.objects["Floor"].copy()
    copy.name = "Second floor"
    copy.location.z += 3
    scene.collection.objects.link(copy)
    bpy.context.view_layer.update()
    made["Second floor"] = copy
    out = os.path.join(folder, "kinds")
    sent = send(out)
    check(set(made) | {"Place 0 Kit post", "Place 0 Kit beam", "Place 1 Kit post", "Place 1 Kit beam"} == set(sent),
          f"just what is shown goes: {set(sent) ^ set(made)}")
    for name, o in made.items():
        check_lands(out, sent[name], o, name)
    check("replaces" not in sent["Second floor"], "a copy of a block that stands takes nobody's place")
    check(len({sent[n]["file"] for n in sent if n.startswith("Pillar") and n != "Pillar big"}) == 1, "equal ones share a file")
    check(sent["Pillar big"]["file"] != sent["Pillar"]["file"], "but not at another size")
    check(len({sent[f"Place {i} Kit post"]["file"] for i in (0, 1)}) == 1, "a collection's too")
    post = engine_triangles(out, sent["Place 1 Kit beam"])
    middle = Vector(box_of([p for t, _, _ in post for p in t])[:3]) * 0.5 + Vector(box_of([p for t, _, _ in post for p in t])[3:]) * 0.5
    check(near(middle, gb.from_blender((25 + math.cos(1), math.sin(1), 0))), f"where the collection was set down: {middle}")
    files = [p["file"].lower() for p in sent.values()]
    for f in set(files):
        check(f.endswith(".glb") and not any(c in f for c in '/\\:*?"<>|') and f != "con.glb", f"a good file name: {f}")
    check(len({sent[n]["file"].lower() for n in ("a/b:c", "a_b_c", "A b C")}) == 3, "no two pieces in one file, whatever the case")
    check(volume(engine_triangles(out, sent["Box 2"])) > 0, "right side out")
    left = [o for o in scene.objects if o.name.endswith(".001")]
    check(not left and len(bpy.data.meshes) < 60, "nothing is left behind")

    # Renamed, and a copy made: each stays the thing it was in the engine.
    was = {n: p["file"] for n, p in sent.items()}
    made["Box 3"].name = "Chimney"
    twin = made["Box 4"].copy()
    twin.data = twin.data.copy()
    twin.name = "Another"
    scene.collection.objects.link(twin)
    bpy.context.view_layer.update()
    again = send(out)
    check(again["Chimney"]["file"] == was["Box 3"], "a renamed piece keeps its file")
    check(again["Box 4"]["file"] == was["Box 4"] and again["Another"]["file"] not in was.values(), "its copy gets its own")
    check(all(again[n]["file"] == f for n, f in was.items() if n in again), "and nothing else changed")

    # Only the selected, from Edit Mode.
    for o in scene.objects:
        o.select_set(False)
    half.select_set(True)
    bpy.context.view_layer.objects.active = half
    bpy.ops.object.mode_set(mode="EDIT")
    some = send(os.path.join(folder, "some"), only_selected=True)
    check(set(some) == {"Half"} and bpy.context.mode == "EDIT_MESH", f"only the selected: {set(some)}")
    bpy.ops.object.mode_set(mode="OBJECT")
    check(half.select_get() and bpy.context.view_layer.objects.active is half, "the selection is as it was")

    # One piece over two blocks.
    for o in (scene.objects["Floor"], scene.objects["Tilted"], half):
        o.select_set(True)
    bpy.context.view_layer.objects.active = half
    bpy.ops.giant.set_replaces()
    some = send(os.path.join(folder, "two"), only_selected=True)
    check(sorted(some["Half"]["replaces"]) == [12, 13], f"stands for two blocks: {some['Half'].get('replaces')}")


def start(folder):
    fresh()
    path = os.path.join(folder, "blockout.glb")
    write_blockout(path, THINGS)
    bpy.ops.giant.import_blockout(filepath=path)
    bpy.context.view_layer.update()
    return path, [bpy.context.scene.objects[n] for n in ("Wall", "Floor", "Tilted")]


def pick(*objects):
    for o in bpy.context.scene.objects:
        o.select_set(False)
    for o in objects:
        o.select_set(True)
    bpy.context.view_layer.objects.active = objects[-1]


def copy_of(obj, name):
    o = obj.copy()
    o.data = obj.data.copy()
    o.name = name
    bpy.context.scene.collection.objects.link(o)
    bpy.context.view_layer.update()
    return o


def test_copies(folder):
    """No piece ever writes over another's file."""
    start(folder)
    out = os.path.join(folder, "out")
    arch = new_mesh("Arch", 1.0, (1, 0, 0))
    check(send(out)["Arch"]["file"] == "Arch.glb", "sent once")
    twin = copy_of(arch, "Arch.001")
    twin.data.transform(Matrix.Scale(3, 4))
    pick(twin)
    only = send(out, only_selected=True)
    check(only["Arch.001"]["file"] != "Arch.glb", "a copy sent alone has a file of its own")
    check(abs(volume(engine_triangles(out, {**only["Arch.001"], "file": "Arch.glb"})) - 1) < 1e-4, "and the first one's is as it was")
    # Renamed and hidden; another takes its old name.
    arch.name = "Door"
    arch.hide_set(True)
    other = new_mesh("Arch", 2.0)
    bpy.context.view_layer.update()
    sent = send(out)
    check(sent["Arch"]["file"] not in ("Arch.glb", only["Arch.001"]["file"]), "nor does a new one with its old name")
    check("Arch.glb" not in read_pieces(out)["gone"], "hidden is not gone")
    # Renamed, and its copy given the old name: each stays what it was.
    was = sent["Arch"]["file"]
    other.name = "Zed"
    copy_of(other, "Arch")
    sent = send(out)
    check(sent["Zed"]["file"] == was and sent["Arch"]["file"] != was, "a renamed piece and its copy do not swap")
    # A linked copy at another size, sent alone.
    big = bpy.data.objects.new("Big", twin.data)
    for k in ("giant_files", "giant_thing"):
        big[k] = twin[k]
    big.scale = (2, 2, 2)
    bpy.context.scene.collection.objects.link(big)
    bpy.context.view_layer.update()
    pick(big)
    check(send(out, only_selected=True)["Big"]["file"] != sent["Arch.001"]["file"], "nor a linked copy of another size")
    # Two linked copies hidden, a third one sent.
    pair = [bpy.data.objects.new(f"Pair {i}", twin.data) for i in range(3)]
    for o in pair:
        bpy.context.scene.collection.objects.link(o)
    bpy.context.view_layer.update()
    twins = send(out)["Pair 0"]["file"]
    for o in (*pair[:2], twin):
        o.hide_set(True)
    del pair[2]["giant_files"]
    check(send(out)["Pair 2"]["file"] == twins, "an equal one joins the file of those hidden")
    twin.hide_set(False)
    # Deleted: said so, until its name is used again.
    bpy.data.objects.remove(other)
    send(out)
    check(read_pieces(out)["gone"] == [was], f"what was deleted is named: {read_pieces(out)['gone']}")


def test_replaces(folder):
    """Which blocks the engine hides."""
    path, (wall, floor, tilted) = start(folder)
    out = os.path.join(folder, "out")
    # A copy of a block that is hidden, or worked on, is not that block.
    roof = copy_of(floor, "Roof")
    roof.location.z += 5
    floor.hide_set(True)
    bpy.context.view_layer.update()
    check("replaces" not in send(out)["Roof"], "the floor stays when its copy is a roof")
    floor.hide_set(False)
    floor.data.vertices[0].co *= 1.1
    pick(roof)
    check("replaces" not in send(out, only_selected=True)["Roof"], "also when the floor is worked on")
    check(send(out)["Floor"]["replaces"] == 12, "the floor itself is the floor")
    bpy.data.objects.remove(roof)
    # Joined: all of them.
    where = blender_points(wall) + blender_points(floor) + blender_points(tilted)
    pick(floor, tilted, wall)
    bpy.ops.object.join()
    bpy.context.view_layer.update()
    sent = send(out)
    check(sorted(sent["Wall"]["replaces"]) == [12, 13, 9007199254740000], f"a joined piece replaces all it was made of: {sent['Wall'].get('replaces')}")
    check(near(box_of([p for t, _, _ in engine_triangles(out, sent["Wall"]) for p in t]), box_of(where)), "and stands where they stood")
    changed = [list(t) for t in THINGS]
    changed[1][3] = [0, 0, 1]
    write_blockout(path, changed)
    bpy.ops.giant.import_blockout(filepath=path)
    check("Floor" not in bpy.context.scene.objects and "Tilted" not in bpy.context.scene.objects, "opened again, they do not come back inside it")
    # Two pieces made from blocks, joined.
    _, (wall, floor, tilted) = start(folder)
    pick(wall, floor)
    bpy.ops.giant.make_pieces()
    a, b = bpy.context.scene.objects["Wall piece"], bpy.context.scene.objects["Floor piece"]
    pick(a, b)
    bpy.ops.object.join()
    sent = send(out)
    check(sorted(sent["Floor piece"]["replaces"]) == [12, 9007199254740000], "two pieces joined replace both blocks")
    pick(b)
    bpy.ops.giant.set_replaces()
    check("replaces" not in send(out)["Floor piece"], "told to replace none, it replaces none")
    # Worked on and sent, then made a piece: the same thing in the engine.
    _, (wall, floor, tilted) = start(folder)
    wall.data.vertices[0].co *= 1.1
    first = send(out)["Wall"]["file"]
    pick(wall)
    bpy.ops.giant.make_pieces()
    check(send(out)["Wall piece"]["file"] == first, "a piece made of a block sent before is that thing")


def test_noticed(folder):
    """Work that leaves the shape alone is work too."""
    def colour(o):
        o.active_material = o.material_slots[0].material.copy()
        o.active_material.diffuse_color = (1, 1, 0, 1)

    def nodes(o):
        m = o.material_slots[0].material
        gb.colour_sockets(m)[0].default_value = (0, 1, 1, 1)

    def slot(o):
        m = bpy.data.materials.new("Mine")
        o.material_slots[0].link = "OBJECT"
        o.material_slots[0].material = m

    def uvs(o):
        for d in o.data.uv_layers.active.data:
            d.uv *= 2

    def smooth(o):
        for p in o.data.polygons:
            p.use_smooth = True

    def modifier(o):
        o.modifiers.new("Bevel", "BEVEL").width = 0.02

    def moved(o):
        o.location.x += 0.01

    out = os.path.join(folder, "out")
    for work in (colour, nodes, slot, uvs, smooth, modifier, moved):
        path, (wall, _, _) = start(folder)
        check(gb.untouched(wall), "untouched at first")
        work(wall)
        bpy.context.view_layer.update()
        check(not gb.untouched(wall), f"{work.__name__}: noticed")
        sent = send(out)
        check("Wall" in sent, f"{work.__name__}: sent")
        glb = gb.Glb(os.path.join(out, sent["Wall"]["file"]))
        factors = [m["pbrMetallicRoughness"].get("baseColorFactor", [1, 1, 1, 1]) for m in glb.json["materials"]]
        if work is colour:
            check(any(near(f, (1, 1, 0, 1)) for f in factors), f"the colour shown is the colour sent: {factors}")
        if work is nodes:
            check(any(near(f, (0, 1, 1, 1)) for f in factors) and near(wall.material_slots[0].material.diffuse_color, (0, 1, 1, 1)), "the nodes' colour too")
        if work is slot:
            check("Mine" in [m["name"] for m in glb.json["materials"]], "an object's own material is sent")
        before = gb.what_it_is(wall)
        changed = [list(t) for t in THINGS]
        changed[0][3] = [9, 9, 9]
        write_blockout(path, changed)
        bpy.ops.giant.import_blockout(filepath=path)
        check(gb.what_it_is(wall) == before and not near(wall.location, (9, -9, 9)), f"{work.__name__}: kept when opened again")


def test_scene_habits(folder):
    path, (wall, floor, tilted) = start(folder)
    scene = bpy.context.scene
    out = os.path.join(folder, "out")
    # A boolean's cutter is a tool, not a piece.
    cutter = new_mesh("Cutter", 1.0, tuple(wall.location))
    cutter.display_type = "WIRE"
    cut = wall.modifiers.new("Hole", "BOOLEAN")
    cut.object = cutter
    lamp_guard = new_mesh("Guide", 1.0)
    lamp_guard.hide_render = True
    check(set(send(out)) == {"Wall"}, "cutters and guides stay")
    # What geometry nodes set down: each instance, with the mesh it has.
    tree = bpy.data.node_groups.new("Cones", "GeometryNodeTree")
    tree.interface.new_socket("Geometry", in_out="INPUT", socket_type="NodeSocketGeometry")
    tree.interface.new_socket("Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")
    start_node, end, points, cone, both = (tree.nodes.new(t) for t in (
        "NodeGroupInput", "NodeGroupOutput", "GeometryNodeInstanceOnPoints", "GeometryNodeMeshCone", "GeometryNodeJoinGeometry"))
    tree.links.new(start_node.outputs[0], points.inputs["Points"])
    tree.links.new(cone.outputs["Mesh"], points.inputs["Instance"])
    tree.links.new(points.outputs[0], both.inputs[0])
    tree.links.new(start_node.outputs[0], both.inputs[0])
    tree.links.new(both.outputs[0], end.inputs[0])
    crown = new_mesh("Crown", 1.0, (30, 0, 0))
    crown.modifiers.new("Nodes", "NODES").node_group = tree
    bpy.context.view_layer.update()
    pick(crown)
    send(out, only_selected=True)
    pieces = read_pieces(out)["pieces"]
    counts = sorted(len(engine_triangles(out, p)) for p in pieces)
    check(len(pieces) == 9 and counts[0] == 12 and counts[1] == counts[8] > 30, f"the cube and its 8 cones: {counts}")
    check(len({p["file"] for p in pieces}) == 2, "the cones share a file")
    names = {p["name"]: p["file"] for p in pieces}
    send(out, only_selected=True)
    check({p["name"]: p["file"] for p in read_pieces(out)["pieces"]} == names, "and have the same one the next time")
    # Collections switched off.
    pick(floor)
    bpy.ops.giant.make_pieces()
    for layer in bpy.context.view_layer.layer_collection.children:
        layer.exclude = True
    check(gb.untouched(tilted), "switched off is not worked on")
    bpy.ops.giant.import_blockout(filepath=path)
    pick(tilted)
    check(bpy.ops.giant.make_pieces() == {"FINISHED"}, "pieces can be made with their collection switched off")
    # The mode, a cube of one's own.
    pick(crown)
    bpy.ops.object.mode_set(mode="SCULPT")
    send(out, only_selected=True)
    check(crown.mode == "SCULPT", "back in Sculpt Mode")
    bpy.ops.object.mode_set(mode="OBJECT")
    scene.objects["Cube"].hide_set(False)
    bpy.ops.giant.import_blockout(filepath=path)
    check(not scene.objects["Cube"].hide_get(), "the cube is put away once, not each time")
    # Cannot write: in words.
    blocked = os.path.join(folder, "blocked")
    os.makedirs(os.path.join(blocked, gb.MANIFEST))
    for where in (blocked, os.path.join(path, "under a file")):
        try:
            said = str(bpy.ops.giant.send_pieces(directory=where))
        except RuntimeError as e:
            said = str(e)
        check("Traceback" not in said and "Cannot" in said, f"said in words: {said}")
    check("Giant export" not in bpy.data.scenes, "nothing left behind")
    # Saved, opened elsewhere.
    pick(crown)
    sent = send(out)
    blend = os.path.join(folder, "level.blend")
    bpy.ops.wm.save_as_mainfile(filepath=blend)
    bpy.ops.wm.open_mainfile(filepath=blend)
    again = send(out)
    check({n: p["file"] for n, p in again.items()} == {n: p["file"] for n, p in sent.items()}, "the same after saving and opening")


def test_over_time(folder):
    """Sent again and again: renamed, copied, saved, opened, undone, put back."""
    path, (wall, floor, tilted) = start(folder)
    scene = bpy.context.scene
    out = os.path.join(folder, "out")
    gate = new_mesh("Gate", 1.0)
    first = send(out)["Gate"]["file"]
    # Renamed, its copy given its name, a block's copy; then saved and opened.
    gate.name = "Zed"
    copy_of(gate, "Gate")
    tilted.name = "Zlab"
    beam = copy_of(tilted, "Beam")
    beam.location.z += 4
    blend = os.path.join(folder, "level.blend")
    bpy.ops.wm.save_as_mainfile(filepath=blend)
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    sent = send(out)
    check(sent["Zed"]["file"] == first and sent["Gate"]["file"] != first, "the renamed one is still itself after opening the file again")
    check("replaces" not in sent["Beam"] and "Zlab" not in sent, "a block's copy is not the block")
    # Put back as it was: the engine hears of it.
    wall = scene.objects["Wall"]
    place = wall.location.copy()
    wall.location.x += 3
    moved = send(out)["Wall"]
    wall.location = place
    bpy.context.view_layer.update()
    check(gb.untouched(wall), "as it was")
    back = send(out).get("Wall")
    check(back is not None and near(back["position"], THINGS[0][3]) and back["file"] == moved["file"], "sent again where it was")
    # Another .blend of the same blockout, with a piece of the same name.
    start(folder)
    new_mesh("Zed", 3.0)
    new_mesh("Gate", 3.0)
    other = send(out)
    check(not {p["file"] for p in other.values()} & {p["file"] for p in sent.values()}, "another .blend's pieces have files of their own")
    check(read_pieces(out)["gone"] == [], "and it does not call the first one's gone")
    # The last piece deleted.
    for n in ("Zed", "Gate"):
        bpy.data.objects.remove(bpy.context.scene.objects[n])
    send(out)
    check(read_pieces(out)["pieces"] == [] and len(read_pieces(out)["gone"]) == 2, "the last piece can go too")
    # As if the send had been undone: the same file again.
    gate = new_mesh("Hatch", 1.0)
    was = send(out)["Hatch"]["file"]
    del gate["giant_files"]
    check(send(out)["Hatch"]["file"] == was, "after undoing past the send it is the same thing")


def test_between_files(folder):
    path, (wall, floor, tilted) = start(folder)
    out = os.path.join(folder, "out")
    blend = os.path.join(folder, "one.blend")
    # Saved after opening the blockout, sent, closed without saving: the same things the next time.
    arch = new_mesh("Arch", 1.0)
    bpy.ops.wm.save_as_mainfile(filepath=blend)
    first = send(out)["Arch"]["file"]
    bpy.ops.wm.open_mainfile(filepath=blend)
    check(send(out)["Arch"]["file"] == first, "sent, not saved, opened again: the same thing")
    wall = bpy.context.scene.objects["Wall"]
    wall.location.x += 1
    wall.name = "Moved"
    bpy.context.view_layer.update()
    theirs = send(out)
    bpy.ops.wm.save_mainfile()
    # Its pieces appended to another .blend of the same blockout.
    start(folder)
    with bpy.data.libraries.load(blend) as (there, here):
        here.objects = ["Arch", "Moved"]
    for o in here.objects:
        bpy.context.scene.collection.objects.link(o)
    bpy.context.view_layer.update()
    sent = send(out)
    check(not {p["file"] for p in sent.values()} & {p["file"] for p in theirs.values()}, "pieces brought from another .blend are new ones")
    check("replaces" not in sent["Moved"], "and take no block's place by themselves")
    # Two scenes: the one shown stays shown; a full copy's pieces are its own.
    main_scene = bpy.context.scene
    bpy.ops.scene.new(type="FULL_COPY")
    copy = bpy.context.scene
    check(copy != main_scene, "in the copy")
    check(len([o for o in copy.objects if "giant_id" in o and gb.untouched(o)]) == 3, "its blocks are blocks")
    other = send(out)
    check(bpy.context.scene == copy, "still in the copy after sending")
    check(len(other) == len(sent) and not {p["file"] for p in sent.values()} & {p["file"] for p in other.values()}, f"a copied scene's pieces are its own: {set(other)}")


def test_sets_and_curves(folder):
    _, (wall, floor, tilted) = start(folder)
    scene = bpy.context.scene
    out = os.path.join(folder, "out")
    for o in (wall, floor, tilted):
        o.hide_set(True)
    for kind in (None, "ARRAY", "SOLIDIFY"):
        curve = bpy.data.curves.new("Pipe", "CURVE")
        curve.dimensions = "3D"
        curve.bevel_depth = 0.1
        curve.splines.new("POLY").points.add(1)
        curve.splines[0].points[1].co = (2, 0, 0, 1)
        pipe = bpy.data.objects.new(f"Pipe {kind}", curve)
        pipe.location = (1, 2, 3)
        scene.collection.objects.link(pipe)
        if kind:
            pipe.modifiers.new("Mod", kind)
        bpy.context.view_layer.update()
        pick(pipe)
        sent = send(out, only_selected=True)
        check(set(sent) == {pipe.name}, f"a curve is one piece ({kind}): {set(sent)}")
        check_lands(out, sent[pipe.name], pipe, pipe.name)
    text = bpy.data.objects.new("Sign", bpy.data.curves.new("Sign", "FONT"))
    text.data.body = "EXIT"
    text.data.extrude = 0.05
    scene.collection.objects.link(text)
    bpy.context.view_layer.update()
    pick(text)
    sent = send(out, only_selected=True)
    check(set(sent) == {"Sign"}, f"so is text: {set(sent)}")
    check_lands(out, sent["Sign"], text, "Sign")
    # A piece deleted, its block shown again and copied: the block stands.
    tilted.hide_set(False)
    pick(tilted)
    bpy.ops.giant.make_pieces()
    bpy.data.objects.remove(bpy.context.active_object)
    tilted.hide_set(False)
    pick(copy_of(tilted, "Second"))
    check("replaces" not in send(out, only_selected=True)["Second"], "its copy does not take its place")
    # Told to replace a block, a block worked on still replaces itself.
    wall.hide_set(False)
    tilted.hide_set(False)
    wall.data.vertices[0].co *= 1.1
    pick(tilted, wall)
    bpy.ops.giant.set_replaces()
    pick(wall)
    check(sorted(send(out, only_selected=True)["Wall"]["replaces"]) == [13, 9007199254740000], "itself and the other")
    # The pieces' collection hidden by its eye.
    pick(tilted)
    bpy.ops.giant.make_pieces()
    next(c for c in bpy.context.view_layer.layer_collection.children if c.collection.name == gb.PIECES).hide_viewport = True
    floor.hide_set(False)
    pick(floor)
    bpy.ops.giant.make_pieces()
    check(bpy.context.active_object.visible_get(), "a new piece shows")


def test_outline_touching_itself(folder):
    fresh()
    path = os.path.join(folder, "blockout.glb")
    # A plate whose top has a hole, its outline joined to the hole by an edge walked twice.
    o = [(0, 0), (4, 0), (4, 4), (0, 4)]
    i = [(1, 1), (3, 1), (3, 3), (1, 3)]
    faces = []
    for y, up in ((1.0, True), (0.0, False)):
        tris = []
        for k in range(4):
            j = (k + 1) % 4
            tris += [(o[k], i[k], o[j]), (i[k], i[j], o[j])]
        faces += [(3, [(x, y, z) for x, z in (t if up else t[::-1])]) for t in tris]
    for ring, out in ((o, True), (i, False)):
        for k in range(4):
            a, b = ring[k], ring[(k + 1) % 4]
            f = [(a[0], 0.0, a[1]), (a[0], 1.0, a[1]), (b[0], 1.0, b[1]), (b[0], 0.0, b[1])]
            faces.append((3, f if out else f[::-1]))
    write_blockout(path, [(1, "Plate", faces, [0, 0, 0], [0, 0, 0, 1], {})])
    bpy.ops.giant.import_blockout(filepath=path)
    bm = bmesh.new()
    bm.from_mesh(bpy.context.scene.objects["Plate"].data)
    check(all(e.is_manifold for e in bm.edges) and abs(bm.calc_volume(signed=True) - 12) < 1e-4, f"a plate with a hole is closed: {bm.calc_volume(signed=True)}")
    bm.free()
    ring = [*range(4), 8], [*range(4, 8), 9]  # the first corners of both again, at the seam
    points = [Vector((x, 0, z)) for x, z in (*o, *i, o[0], i[0])]
    triangles = []
    for k in range(4):
        triangles += [(ring[0][k], ring[1][k], ring[0][k + 1]), (ring[1][k], ring[1][k + 1], ring[0][k + 1])]
    check(len(gb.border(triangles)) == 10, "one outline round plate and hole")
    found = gb.whole_faces(points, [Vector((0, -1, 0))] * 10, triangles, gb.same_places(points))
    check(all(len(loop) == 3 for loop, _ in found), "an outline that touches itself stays triangles")


def test_flat_cylinder(folder):
    """Its panes turn by almost nothing from one to the next, and are a face each all the same."""
    sides, rx, rz = 40, 4.141, 0.112
    points, normals, triangles = [], [], []
    for i in range(sides + 1):
        a = 2 * math.pi * (i % sides) / sides
        for y in (0, 3):
            points.append(Vector((rx * math.cos(a), y, rz * math.sin(a))))
            normals.append(Vector((math.cos(a) / rx, 0, math.sin(a) / rz)).normalized())
    for i in range(sides):
        a = 2 * i
        triangles += [(a, a + 1, a + 3), (a, a + 3, a + 2)]
    faces = gb.whole_faces(points, normals, triangles, gb.same_places(points))
    check(len(faces) == sides and all(len(loop) == 4 for loop, _ in faces), f"a pane each: {len(faces)}")


def test_grid(folder):
    fresh()
    path = os.path.join(folder, "blockout.glb")
    write_blockout(path, THINGS)
    bpy.ops.giant.import_blockout(filepath=path)
    wall = bpy.context.scene.objects["Wall"]
    check(gb.retile(wall.data.copy()) == 0, "the grid is right as it comes")
    for v in wall.data.vertices:
        if v.co.x > 0:
            v.co.x += 2.5
    wall.data.update()
    wall.select_set(True)
    bpy.context.view_layer.objects.active = wall
    bpy.ops.giant.refresh_faces()
    layer = wall.data.uv_layers.active
    for p in wall.data.polygons:
        loops = list(p.loop_indices)
        for a, b in zip(loops, loops[1:] + loops[:1]):
            long = (wall.data.vertices[wall.data.loops[a].vertex_index].co - wall.data.vertices[wall.data.loops[b].vertex_index].co).length
            check(abs((layer.data[a].uv - layer.data[b].uv).length - long) < 1e-3, "pulled 2.5 m longer, still a metre a square")
    # A face given another colour: baked.
    green = bpy.data.materials["Blockout_1A9933"]
    slot = [s.material for s in wall.material_slots].index(green)
    wall.data.polygons[0].material_index = slot
    bpy.ops.giant.refresh_faces()
    check(near(wall.data.color_attributes[gb.COLOUR].data[wall.data.polygons[0].loop_start].color, green.diffuse_color), "its new colour is baked")


def test_refuses(folder):
    fresh()
    bad = os.path.join(folder, "bad.glb")
    good = os.path.join(folder, "good.glb")
    write_blockout(good, THINGS)
    with open(good, "rb") as f:
        whole = f.read()
    cases = {"empty": b"", "text": b"hello, this is no glb at all", "cut short": whole[:len(whole) // 2], "header only": whole[:12],
             "no origin": whole.replace(b"giant_origin", b"other_origin")}
    for what, data in cases.items():
        with open(bad, "wb") as f:
            f.write(data)
        try:
            said = str(bpy.ops.giant.import_blockout(filepath=bad))
        except RuntimeError as e:
            said = str(e)
        check("Traceback" not in said and "FINISHED" not in said, f"{what}: refused in words: {said}")
    check(not any("giant_id" in o for o in bpy.context.scene.objects) and "giant_origin" not in bpy.context.scene, "nothing half opened")


def test_file(path, folder):
    """A blockout the editor wrote: every block worked on a little, all sent back, each where it was."""
    fresh()
    began = time.time()
    bpy.ops.giant.import_blockout(filepath=path)
    opened = time.time() - began
    bpy.context.view_layer.update()
    blocks = [o for o in bpy.context.scene.objects if "giant_id" in o]
    glb = gb.Glb(path)
    nodes = {str(n["extras"]["giant_id"]): n for n in glb.json["nodes"]}
    check(len(blocks) == len(nodes), f"{path}: every block opened")
    for o in blocks:
        n = nodes[o["giant_id"]]
        q = n["rotation"]
        place = Matrix.LocRotScale(Vector(n["translation"]), Quaternion((q[3], q[0], q[1], q[2])), None)
        want = [place @ Vector(v) for p in glb.json["meshes"][n["mesh"]]["primitives"] for v in glb.values(p["attributes"]["POSITION"])]
        check(near(box_of(blender_points(o)), box_of(want), 2e-3), f"{path} {o.name}: true size and place")
        bm = bmesh.new()
        bm.from_mesh(o.data)
        check(bm.calc_volume(signed=True) > 0, f"{path} {o.name}: right side out")
        bm.free()
    for o in blocks[:60]:
        o.data.vertices[0].co *= 1.01
    began = time.time()
    sent = send(os.path.join(folder, "file"))
    took = time.time() - began
    check(len(sent) == min(60, len(blocks)), f"{path}: those worked on sent")
    for o in blocks[:60]:
        check_lands(os.path.join(folder, "file"), sent[o.name], o, f"{path} {o.name}")
    print(f"{path}: {len(blocks)} blocks opened in {opened:.2f} s, {len(sent)} pieces sent in {took:.2f} s")


def main():
    for test in (test_opens, test_there_and_back, test_every_kind, test_copies, test_replaces, test_noticed, test_scene_habits, test_over_time,
                 test_between_files, test_sets_and_curves,
                 test_outline_touching_itself, test_flat_cylinder, test_grid, test_refuses):
        with tempfile.TemporaryDirectory() as folder:
            test(folder)
    for path in sys.argv[1:]:
        with tempfile.TemporaryDirectory() as folder:
            test_file(path, folder)
    gb.unregister()  # (Python ending with an add-on still on crashes the bpy package of Blender 4.2)
    print(f"giant blockout: {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
