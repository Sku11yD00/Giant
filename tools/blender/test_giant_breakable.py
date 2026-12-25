#!/usr/bin/env python3
"""Checks the Giant Breakable add-on without Blender's window: python test_giant_breakable.py
(needs `pip install bpy`, the same version of Python as that Blender's). Exit code 1: a check failed."""

import json
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import bpy  # (first: it brings bmesh)
import bmesh
import giant_breakable as gb

failures = []


def check(good, what):
    if not good:
        failures.append(what)
        print("FAILED", what)


def cube(name, size, material=None, place=(0, 0, 0), turn=(0, 0, 0)):
    bpy.ops.mesh.primitive_cube_add(size=1, location=place, rotation=turn)
    obj = bpy.context.active_object
    obj.name = name
    obj.scale = size
    if material:
        obj.data.materials.append(bpy.data.materials.new(material))
    return obj


def cut(obj, **how):
    bpy.ops.object.select_all(action="DESELECT")
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    result = bpy.ops.giant.make_breakable(**how)
    bpy.context.view_layer.update()
    return result, bpy.data.objects.get(obj.name + "_breakable")


def volume(obj):
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    bm.transform(obj.matrix_world)
    v = abs(bm.calc_volume())
    bm.free()
    return v


def closed(objs):
    for o in objs:
        bm = bmesh.new()
        bm.from_mesh(o.data)
        gaps = len(gb.open_edges(bm))
        bm.free()
        if gaps:
            return False
    return True


def room(name, material="Brick"):
    """A closed room 4 x 4 x 3 m outside with 0.3 m walls, floor and roof."""
    obj = cube(name, (1, 1, 1), material)
    bpy.ops.object.select_all(action="DESELECT")
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1, matrix=gb.Matrix.Diagonal((4, 4, 3, 1)))
    inner = bmesh.ops.create_cube(bm, size=1, matrix=gb.Matrix.Diagonal((3.4, 3.4, 2.4, 1)))
    bmesh.ops.reverse_faces(bm, faces=list({f for v in inner["verts"] for f in v.link_faces}))
    bm.to_mesh(obj.data)
    bm.free()
    return obj


def level(root, n):
    return [o for o in gb.descendants(root) if o.name.startswith(f"L{n}_")]


def read_glb(path):
    with open(path, "rb") as f:
        data = f.read()
    length = struct.unpack_from("<I", data, 12)[0]
    return json.loads(data[20:20 + length])


gb.register()
bpy.ops.wm.read_factory_settings(use_empty=True)

# Every material, guessed by its name, cut whole: nothing of the mesh lost, however it is placed.
for kind in gb.MATERIALS:
    obj = cube("Wall_" + kind, (3, 0.3, 2.5), kind.capitalize() + "_Mat", (5, -3, 1), (0.2, 0.3, 0.9))
    bpy.context.view_layer.update()
    whole = volume(obj)
    result, root = cut(obj, seed=3)
    check(result == {"FINISHED"} and root is not None, f"{kind}: not cut")
    if root is None:
        continue
    check(root["giant_breakable"] == 1 and root["giant_material"] == kind, f"{kind}: tagged {root.get('giant_material')}")
    first, second = level(root, 1), level(root, 2)
    got = sum(volume(o) for o in first)
    check(len(first) >= 4 and abs(got - whole) < 0.01 * whole, f"{kind}: {len(first)} pieces hold {got:.3f} of {whole:.3f} m3")
    if second:
        got = sum(volume(o) for o in second)
        check(abs(got - whole) < 0.02 * whole, f"{kind}: a level down {got:.3f} of {whole:.3f} m3")
        check(all(o.parent.name.startswith("L1_") for o in second), f"{kind}: a second-level piece without its parent")
    check(closed(first) and closed(second), f"{kind}: a piece with gaps")
    cut_faces = [f.material_index for o in first for f in o.data.polygons]
    names = [m.name for m in first[0].data.materials]
    check(names[-1] == "Inside_" + kind.capitalize() and set(cut_faces) == {0, len(names) - 1}, f"{kind}: the faces' materials {names} {set(cut_faces)}")
    check(obj.hide_get() and len(obj.data.materials) == 1, f"{kind}: the original shown, or changed")
    print(f"{kind}: {len(first)} pieces, {len(second)} under them")

# As it looks with its modifiers: a wall of two arrayed halves.
obj = cube("Arrayed", (1, 0.3, 2), "Brick")
array = obj.modifiers.new("Array", "ARRAY")
array.count = 3
result, root = cut(obj, pieces=12, sub_pieces=0)
check(root is not None and abs(sum(volume(o) for o in level(root, 1)) - 1.8) < 0.05, "a modifier's part was not cut")

# Hollow rooms: cut through they are rings, and every piece is closed, a level down too.
for seed in range(1, 7):
    result, root = cut(room(f"Room{seed}"), seed=seed)
    for n in (1, 2):
        got = sum(volume(o) for o in level(root, n))
        check(abs(got - (48 - 3.4 * 3.4 * 2.4)) < 0.1 and closed(level(root, n)), f"a hollow room, seed {seed}, level {n}: {got:.2f} m3, closed {closed(level(root, n))}")

# As it is in the world, scaled or not: a post splits along its length, a wall turned over in courses.
for name, size, scale in (("Post", (0.2, 0.2, 4), (1, 1, 1)), ("Post2", (1, 1, 1), (0.2, 0.2, 4))):
    obj = cube(name, size, "Wood")
    bpy.ops.object.transform_apply(scale=True)
    obj.scale = scale
    result, root = cut(obj, sub_pieces=0)
    sizes = [sorted(o.dimensions) for o in level(root, 1)]
    long = sum(o.dimensions.z for o in level(root, 1)) / len(sizes)
    check(long > 0.7, f"{name}: splinters {long:.2f} m long")
obj = cube("Turned", (3, 3, 0.3), "Brick", turn=(1.5708, 0, 0))
result, root = cut(obj, sub_pieces=0)
tall = sum(max(v.co.z for v in o.data.vertices) for o in level(root, 1))
boxes = [[o.matrix_world @ v.co for v in o.data.vertices] for o in level(root, 1)]
high = sum(max(p.z for p in b) - min(p.z for p in b) for b in boxes)
wide = sum(max(p.x for p in b) - min(p.x for p in b) for b in boxes)
check(high < 0.8 * wide, f"a wall turned over: courses {high:.1f} high, {wide:.1f} wide")

# Sheared by its parent, mirrored, with a constraint: where and as big as it looks.
holder = bpy.data.objects.new("Holder", None)
bpy.context.scene.collection.objects.link(holder)
holder.scale = (-3, 1, 1)
obj = cube("Sheared", (1, 1, 1), "Stone", turn=(0, 0, 0.6))
obj.parent = holder
limit = obj.constraints.new("COPY_LOCATION")
limit.target = holder
limit.use_offset = True
bpy.context.view_layer.update()
result, root = cut(obj, pieces=8, sub_pieces=0)
signed = bmesh.new()
signed.from_mesh(bpy.data.objects["Sheared_whole"].data)
check(abs(sum(volume(o) for o in level(root, 1)) - 3) < 0.03 and abs(signed.calc_volume(signed=True) - 3) < 0.03, "a sheared, mirrored cube")
signed.free()

# No material: outside faces keep none, cut ones the inside's. Its material on the object: kept.
result, root = cut(cube("Bare", (1, 1, 1)), pieces=6, sub_pieces=0)
mats = level(root, 1)[0].data.materials
check(len(mats) == 2 and mats[0] is None and mats[1].name == "Inside_Concrete", "a mesh with no material")
obj = cube("Own", (1, 1, 1), "Plain")
obj.material_slots[0].link = "OBJECT"
obj.material_slots[0].material = bpy.data.materials.new("RedBrick")
result, root = cut(obj, pieces=6, sub_pieces=0)
check(root["giant_material"] == "brick" and level(root, 1)[0].data.materials[0].name == "RedBrick", "a material set on the object")

for name, kind in (("Wood_Panel", "wood"), ("Steel_Beam", "metal"), ("Environment", "concrete"), ("M_RedBrick_01", "brick"), ("Roof_Beam", "wood"),
                   ("window pane", "glass"), ("RustyPipe", "metal"), ("Stone_Panel", "stone")):
    got = gb.guess_material(cube("x", (1, 1, 1), name))
    check(got == kind, f"{name}: guessed {got}, not {kind}")

# Twice, and with a name Giant does not take: each with its uncut look, no name used twice.
obj = cube("Yard/hut", (2, 2, 2), "Concrete")
for n in range(2):
    cut(obj, pieces=5, sub_pieces=2)
    obj.hide_set(False)
for base in ("Yard_hut", "Yard_hut_2"):
    check(all(bpy.data.objects.get(base + end) for end in ("_breakable", "_whole")), f"{base}: made twice")

# No more, and no smaller, than Giant keeps.
result, root = cut(cube("Many", (30, 30, 30), "Concrete"), pieces=300, sub_pieces=20)
made = len(level(root, 1)) + len(level(root, 2))
check(1000 < made <= gb.MOST_PIECES, f"{made} pieces in a file")
result, root = cut(cube("Pebble", (0.1, 0.1, 0.1), "Stone"))
check(len(gb.descendants(root)) < 20, "a pebble cut to dust")

# An open or flat mesh is refused, and leaves nothing behind.
bpy.ops.mesh.primitive_plane_add(size=2)
flat = bpy.context.active_object
flat.name = "Flat"
before = len(bpy.data.objects)
result, root = cut(flat)
check(result == {"CANCELLED"} and root is None and len(bpy.data.objects) == before, "a flat mesh was cut, or left things behind")
opened = cube("Opened", (3, 3, 3), "Concrete")
bm = bmesh.new()
bm.from_mesh(opened.data)
bmesh.ops.delete(bm, geom=[next(iter(bm.faces))], context="FACES_ONLY")
bm.to_mesh(opened.data)
bm.free()
nothing = bpy.data.objects.new("Nothing", bpy.data.meshes.new("Nothing"))
bpy.context.scene.collection.objects.link(nothing)
before, meshes = len(bpy.data.objects), len(bpy.data.meshes)
for obj in (opened, nothing):
    result, root = cut(obj)
    check(result == {"CANCELLED"} and root is None and len(bpy.data.objects) == before and len(bpy.data.meshes) == meshes, f"{obj.name} was cut, or left things behind")
check(not flat.hide_get(), "a mesh that was not cut was hidden")

# The file: the root's and the pieces' properties in it, hidden pieces too.
obj = cube("Hut", (2, 2, 2), "Concrete")
result, root = cut(obj, pieces=6, sub_pieces=3, seed=5)
level(root, 1)[0].hide_viewport = True
with tempfile.TemporaryDirectory() as folder:
    path = os.path.join(folder, "hut.glb")
    # (The button, straight after the other one, the name typed without its ending.)
    check(bpy.ops.giant.export_breakable(filepath=path[:-4]) == {"FINISHED"} and os.path.exists(path), "Export straight after Make")
    nodes = read_glb(path)["nodes"]
    roots = [n for n in nodes if n.get("extras", {}).get("giant_breakable") == 1]
    check(len(roots) == 1 and roots[0]["extras"]["giant_material"] == "concrete", "the file's root")
    for n in (1, 2):
        check(sum(x["name"].startswith(f"L{n}_") for x in nodes) == len(level(root, n)), f"level {n} in the file")
    check(any(x["name"].endswith("_whole") for x in nodes), "the uncut look in the file")
check(all(o.hide_get() for o in level(root, 2)), "exporting left hidden pieces showing")

print(f"giant breakable: {len(failures)} failures")
sys.exit(1 if failures else 0)
