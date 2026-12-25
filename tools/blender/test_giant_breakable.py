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
    names = [m.name for m in first[0].data.materials]
    check(any(n.startswith("Inside_") for n in names), f"{kind}: no inside material")
    print(f"{kind}: {len(first)} pieces, {len(second)} under them")

# As it looks with its modifiers: a wall of two arrayed halves.
obj = cube("Arrayed", (1, 0.3, 2), "Brick")
array = obj.modifiers.new("Array", "ARRAY")
array.count = 3
result, root = cut(obj, pieces=12, sub_pieces=0)
check(root is not None and abs(sum(volume(o) for o in level(root, 1)) - 1.8) < 0.05, "a modifier's part was not cut")

# An open or flat mesh is refused, and leaves nothing behind.
bpy.ops.mesh.primitive_plane_add(size=2)
flat = bpy.context.active_object
flat.name = "Flat"
before = len(bpy.data.objects)
result, root = cut(flat)
check(result == {"CANCELLED"} and root is None and len(bpy.data.objects) == before, "a flat mesh was cut, or left things behind")
check(not flat.hide_get(), "a mesh that was not cut was hidden")

# The file: the root's and the pieces' properties in it, hidden pieces too.
obj = cube("Hut", (2, 2, 2), "Concrete")
result, root = cut(obj, pieces=6, sub_pieces=3, seed=5)
with tempfile.TemporaryDirectory() as folder:
    path = os.path.join(folder, "hut.glb")
    gb.export(root, path, bpy.context)
    nodes = read_glb(path)["nodes"]
    roots = [n for n in nodes if n.get("extras", {}).get("giant_breakable") == 1]
    check(len(roots) == 1 and roots[0]["extras"]["giant_material"] == "concrete", "the file's root")
    for n in (1, 2):
        check(sum(x["name"].startswith(f"L{n}_") for x in nodes) == len(level(root, n)), f"level {n} in the file")
    check(any(x["name"].endswith("_whole") for x in nodes), "the uncut look in the file")
check(all(o.hide_get() for o in level(root, 2)), "exporting left hidden pieces showing")

print(f"giant breakable: {len(failures)} failures")
sys.exit(1 if failures else 0)
