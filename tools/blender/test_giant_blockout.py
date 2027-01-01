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
    for test in (test_opens, test_there_and_back, test_every_kind, test_grid, test_refuses):
        with tempfile.TemporaryDirectory() as folder:
            test(folder)
    for path in sys.argv[1:]:
        with tempfile.TemporaryDirectory() as folder:
            test_file(path, folder)
    print(f"giant blockout: {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
