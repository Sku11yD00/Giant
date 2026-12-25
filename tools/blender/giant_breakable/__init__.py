# Giant Breakable: cut a mesh into nested breakable pieces, named and tagged the way the Giant
# engine reads them (docs/breakable-files.md), and export it as one .glb. One button each.
#
# Install: Blender 4.2 or newer, Edit > Preferences > Get Extensions > Install from Disk, pick the
# zip of this folder (tools/blender/giant_breakable). The panel is in the 3D view's sidebar (N),
# tab "Giant".
#
# Cutting: Voronoi cells from seed points inside the mesh, each cell the mesh cut by the planes
# half way to its neighbours (as Blender's Cell Fracture does), shaped by what it is made of:
#   concrete, stone   even chunks
#   brick             chunks in courses (cells wider than tall)
#   wood              long splinters along the longest side (the grain)
#   glass             shards fanning out from an impact point, small near it
#   plaster, drywall  many small pieces
#   metal             few large pieces (it bends in Giant more than it breaks)
# Every cut face gets the material "Inside_<its material>", so the inside can look different.

import math
import random

import bmesh
import bpy
from bpy.props import BoolProperty, EnumProperty, IntProperty, StringProperty
from mathutils import Matrix, Vector
from mathutils.bvhtree import BVHTree

MATERIALS = ("concrete", "brick", "stone", "wood", "plaster", "drywall", "glass", "metal")

# Pieces a first-level cut makes, and pieces each of those is cut into a level down, by material.
DEFAULT_PIECES = {
    "concrete": (24, 6), "stone": (20, 6), "brick": (24, 4), "wood": (10, 5),
    "plaster": (40, 0), "drywall": (30, 0), "glass": (24, 0), "metal": (6, 0),
}

# Words in a material's or texture's name that say what it is (the first found wins).
NAME_HINTS = (
    ("glass", "glass"), ("window", "glass"), ("pane", "glass"),
    ("brick", "brick"), ("drywall", "drywall"), ("gypsum", "drywall"), ("plaster", "plaster"), ("stucco", "plaster"),
    ("concrete", "concrete"), ("cement", "concrete"), ("asphalt", "concrete"),
    ("stone", "stone"), ("rock", "stone"), ("marble", "stone"), ("granite", "stone"), ("cobble", "stone"),
    ("wood", "wood"), ("bark", "wood"), ("oak", "wood"), ("pine", "wood"), ("plank", "wood"), ("timber", "wood"),
    ("log", "wood"), ("beam", "wood"),
    ("metal", "metal"), ("steel", "metal"), ("iron", "metal"), ("rust", "metal"), ("alumin", "metal"),
    ("copper", "metal"), ("chrome", "metal"),
)


def guess_material(obj):
    """What an object is made of, by its materials' and textures' names, then their look."""
    names = []
    for slot in obj.material_slots:
        m = slot.material
        if m is None:
            continue
        names.append(m.name.lower())
        if m.use_nodes and m.node_tree is not None:
            for node in m.node_tree.nodes:
                if node.type == "TEX_IMAGE" and node.image is not None:
                    names.append(node.image.name.lower())
    names.append(obj.name.lower())
    for name in names:
        for word, kind in NAME_HINTS:
            if word in name:
                return kind
    for slot in obj.material_slots:
        m = slot.material
        if m is None or not m.use_nodes or m.node_tree is None:
            continue
        for node in m.node_tree.nodes:
            if node.type != "BSDF_PRINCIPLED":
                continue
            metallic = node.inputs.get("Metallic")
            transmission = node.inputs.get("Transmission Weight") or node.inputs.get("Transmission")
            if metallic is not None and not metallic.is_linked and metallic.default_value > 0.5:
                return "metal"
            if transmission is not None and not transmission.is_linked and transmission.default_value > 0.5:
                return "glass"
    return "concrete"


def inside_test(obj_mesh_world):
    """A point-inside test for a closed mesh (odd ray crossings), given a BVH of it."""
    tree = obj_mesh_world

    def inside(p):
        hits = 0
        origin = Vector(p)
        direction = Vector((0.5773, 0.5774, 0.5773))
        for _ in range(64):
            loc, _normal, _index, _dist = tree.ray_cast(origin, direction)
            if loc is None:
                break
            hits += 1
            origin = loc + direction * 1e-5
        return hits % 2 == 1

    return inside


def seed_points(bm, count, kind, rng, grain):
    """`count` seeds inside the mesh in bmesh `bm` (its own frame), spread as `kind` breaks."""
    if count < 2:
        return []
    tree = BVHTree.FromBMesh(bm)
    inside = inside_test(tree)
    lo = Vector((min(v.co.x for v in bm.verts), min(v.co.y for v in bm.verts), min(v.co.z for v in bm.verts)))
    hi = Vector((max(v.co.x for v in bm.verts), max(v.co.y for v in bm.verts), max(v.co.z for v in bm.verts)))
    size = hi - lo
    centre = (lo + hi) * 0.5
    seeds = []
    tries = 0
    while len(seeds) < count and tries < count * 200:
        tries += 1
        if kind == "glass":
            # Shards fan out from a point a little off the middle: dense near it, sparse far.
            r = rng.random() ** 1.5
            a = rng.random() * math.tau
            b = rng.uniform(-1.0, 1.0)
            d = Vector((math.cos(a) * math.sqrt(1 - b * b), math.sin(a) * math.sqrt(1 - b * b), b))
            p = centre + Vector((d.x * size.x, d.y * size.y, d.z * size.z)) * 0.5 * r
        else:
            p = lo + Vector((rng.random() * size.x, rng.random() * size.y, rng.random() * size.z))
        if inside(p):
            seeds.append(p)
    return seeds


def cell_space(kind, grain, size):
    """The space the cells are made in (Voronoi there, planes back here): wood's cells are long
    along its grain, brick's wide and flat as courses."""
    s = Matrix.Identity(3)
    if kind == "wood":
        s[grain][grain] = 0.25  # (distance along the grain counts a quarter: long splinters)
    elif kind == "brick":
        up = 2  # z up in Blender
        s[up][up] = 2.0  # (height counts double: cells wider than tall)
    return s


def cut_cell(source_bm, seeds, i, space, inside_index):
    """The cell of seed i: the mesh cut by each plane half way to another seed (in `space`),
    the outer part thrown away, each cut capped with the inside material."""
    bm = source_bm.copy()
    inv = space.inverted()
    # (Into the cell space; cut there, back after.)
    for v in bm.verts:
        v.co = space @ v.co
    me = space @ seeds[i]
    others = sorted((space @ s for k, s in enumerate(seeds) if k != i), key=lambda q: (q - me).length)
    for q in others:
        reach = max(((v.co - me).length for v in bm.verts), default=0.0)
        if (q - me).length * 0.5 > reach:
            break  # (no nearer cut left: the rest are farther)
        normal = (q - me).normalized()
        middle = (me + q) * 0.5
        geom = bm.verts[:] + bm.edges[:] + bm.faces[:]
        res = bmesh.ops.bisect_plane(bm, geom=geom, plane_co=middle, plane_no=normal, clear_outer=True)
        cut_edges = [e for e in res["geom_cut"] if isinstance(e, bmesh.types.BMEdge)]
        if cut_edges:
            made = bmesh.ops.holes_fill(bm, edges=cut_edges, sides=0)
            for f in made["faces"]:
                f.material_index = inside_index
        if not bm.verts:
            break
    for v in bm.verts:
        v.co = inv @ v.co
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
    return bm


def inside_material(kind, obj):
    """The object's slot index for "Inside_<kind>" (made and added if missing)."""
    name = "Inside_" + kind.capitalize()
    mat = bpy.data.materials.get(name)
    if mat is None:
        mat = bpy.data.materials.new(name)
        mat.diffuse_color = (0.55, 0.53, 0.5, 1.0) if kind != "wood" else (0.75, 0.6, 0.4, 1.0)
    for k, slot in enumerate(obj.material_slots):
        if slot.material == mat:
            return k
    obj.data.materials.append(mat)
    return len(obj.data.materials) - 1


def make_piece(name, bm, template, parent, collection):
    """An object of `bm` named `name`, its origin at its middle, parented to `parent` (kept where
    it is), with `template`'s materials."""
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    for m in template.data.materials:
        mesh.materials.append(m)
    obj = bpy.data.objects.new(name, mesh)
    collection.objects.link(obj)
    obj.matrix_world = template.matrix_world.copy()
    # Origin to the middle of its bounds (Giant reads each piece about its own middle best).
    lo = Vector((min(v.co.x for v in mesh.vertices), min(v.co.y for v in mesh.vertices), min(v.co.z for v in mesh.vertices)))
    hi = Vector((max(v.co.x for v in mesh.vertices), max(v.co.y for v in mesh.vertices), max(v.co.z for v in mesh.vertices)))
    middle = (lo + hi) * 0.5
    mesh.transform(Matrix.Translation(-middle))
    obj.matrix_world = obj.matrix_world @ Matrix.Translation(middle)
    world = obj.matrix_world.copy()
    obj.parent = parent
    obj.matrix_world = world
    return obj


def fracture(obj, kind, pieces, sub_pieces, levels, seed, keep_whole, context):
    """Cuts `obj` (as it looks with its modifiers) into a breakable hierarchy beside it; returns the
    root empty, or None when it holds no pieces (an open or flat mesh)."""
    rng = random.Random(seed)
    collection = obj.users_collection[0] if obj.users_collection else context.scene.collection
    base = obj.name
    root = bpy.data.objects.new(base + "_breakable", None)
    root.empty_display_type = "PLAIN_AXES"
    collection.objects.link(root)
    root.matrix_world = Matrix.Translation(obj.matrix_world.translation)
    root["giant_breakable"] = 1
    root["giant_material"] = kind
    inside_index = inside_material(kind, obj)

    if keep_whole:
        whole = obj.copy()
        whole.data = obj.data.copy()
        whole.name = base + "_whole"
        collection.objects.link(whole)
        world = whole.matrix_world.copy()
        whole.parent = root
        whole.matrix_world = world

    def cut(source_obj, bm, count, level, prefix, parent):
        size = Vector((max(v.co.x for v in bm.verts) - min(v.co.x for v in bm.verts),
                       max(v.co.y for v in bm.verts) - min(v.co.y for v in bm.verts),
                       max(v.co.z for v in bm.verts) - min(v.co.z for v in bm.verts)))
        grain = max(range(3), key=lambda a: size[a])
        seeds = seed_points(bm, count, kind, rng, grain)
        space = cell_space(kind, grain, size)
        made = []
        for i in range(len(seeds)):
            cell = cut_cell(bm, seeds, i, space, inside_index)
            if len(cell.faces) < 4:
                cell.free()
                continue
            piece = make_piece(f"L{level}_{prefix}_{len(made)}", cell, source_obj, parent, collection)
            cell.free()
            made.append(piece)
        return made

    context.view_layer.update()
    evaluated = obj.evaluated_get(context.evaluated_depsgraph_get())
    src = bmesh.new()
    src.from_mesh(evaluated.to_mesh())
    evaluated.to_mesh_clear()
    bmesh.ops.triangulate(src, faces=src.faces[:])
    first = cut(obj, src, pieces, 1, base, root)
    src.free()
    if not first:
        for o in descendants(root):
            bpy.data.objects.remove(o, do_unlink=True)
        return None
    if levels >= 2 and sub_pieces >= 2:
        for k, piece in enumerate(first):
            bm = bmesh.new()
            bm.from_mesh(piece.data)
            children = cut(piece, bm, sub_pieces, 2, f"{base}_{k}", piece)
            bm.free()
            for c in children:
                c.hide_set(True)  # (they stand inside their parent until it breaks)
    obj.hide_set(True)
    return root


def descendants(obj):
    out = [obj]
    for c in obj.children:
        out.extend(descendants(c))
    return out


def find_root(obj):
    while obj is not None:
        if obj.get("giant_breakable"):
            return obj
        obj = obj.parent
    return None


class GIANT_OT_make_breakable(bpy.types.Operator):
    bl_idname = "giant.make_breakable"
    bl_label = "Make Breakable"
    bl_description = "Cut the selected meshes into nested breakable pieces for Giant"
    bl_options = {"REGISTER", "UNDO"}

    material: EnumProperty(name="Made of", items=[("AUTO", "Guess", "From its materials' names and look")] +
                           [(m.upper(), m.capitalize(), "") for m in MATERIALS], default="AUTO")
    pieces: IntProperty(name="Pieces", default=0, min=0, max=500, description="First-level pieces (0: by material)")
    sub_pieces: IntProperty(name="Pieces under each", default=-1, min=-1, max=64,
                            description="Second-level pieces cut from each (-1: by material, 0: none)")
    seed: IntProperty(name="Seed", default=1)
    keep_whole: BoolProperty(name="Keep the uncut look", default=True)

    def execute(self, context):
        meshes = [o for o in context.selected_objects if o.type == "MESH"]
        if not meshes:
            self.report({"ERROR"}, "Select one or more mesh objects")
            return {"CANCELLED"}
        made = 0
        for obj in meshes:
            kind = guess_material(obj) if self.material == "AUTO" else self.material.lower()
            first, under = DEFAULT_PIECES[kind]
            pieces = self.pieces or first
            sub = under if self.sub_pieces < 0 else self.sub_pieces
            root = fracture(obj, kind, pieces, sub, 2 if sub >= 2 else 1, self.seed, self.keep_whole, context)
            if root is None:
                self.report({"WARNING"}, f"{obj.name}: not cut. It has to be closed and have some thickness (Solidify gives a flat one some)")
                continue
            made += 1
            self.report({"INFO"}, f"{obj.name}: {kind}, {len(root.children)} pieces under {root.name}")
        return {"FINISHED"} if made else {"CANCELLED"}


class GIANT_OT_export_breakable(bpy.types.Operator):
    bl_idname = "giant.export_breakable"
    bl_label = "Export Breakable .glb"
    bl_description = "Export the selected breakable (its root and everything under it) as one .glb for Giant"

    filepath: StringProperty(subtype="FILE_PATH")

    def invoke(self, context, event):
        root = find_root(context.active_object)
        if root is None:
            self.report({"ERROR"}, "Select a breakable (made with Make Breakable) or its root")
            return {"CANCELLED"}
        self.filepath = bpy.path.abspath("//") + bpy.path.clean_name(root.name) + ".glb"
        context.window_manager.fileselect_add(self)
        return {"RUNNING_MODAL"}

    def execute(self, context):
        root = find_root(context.active_object)
        if root is None:
            self.report({"ERROR"}, "Select a breakable (made with Make Breakable) or its root")
            return {"CANCELLED"}
        export(root, self.filepath, context)
        self.report({"INFO"}, f"Exported {root.name} to {self.filepath}")
        return {"FINISHED"}


def export(root, filepath, context):
    """The root and all under it as one GLB, as Giant reads it: extras on, +Y up, modifiers
    applied, hidden pieces included."""
    objects = descendants(root)
    hidden = [o for o in objects if o.hide_get()]
    for o in hidden:
        o.hide_set(False)
    for o in context.selected_objects:
        o.select_set(False)
    for o in objects:
        o.select_set(True)
    try:
        bpy.ops.export_scene.gltf(filepath=filepath, export_format="GLB", use_selection=True, export_extras=True,
                                  export_yup=True, export_apply=True)
    finally:
        for o in hidden:
            o.hide_set(True)


class GIANT_PT_breakable(bpy.types.Panel):
    bl_label = "Giant Breakable"
    bl_space_type = "VIEW_3D"
    bl_region_type = "UI"
    bl_category = "Giant"

    def draw(self, context):
        col = self.layout.column(align=True)
        col.operator(GIANT_OT_make_breakable.bl_idname, icon="MOD_EXPLODE")
        col.operator(GIANT_OT_export_breakable.bl_idname, icon="EXPORT")
        obj = context.active_object
        if obj is not None and obj.type == "MESH" and find_root(obj) is None:
            self.layout.label(text=f"Looks like: {guess_material(obj)}")


CLASSES = (GIANT_OT_make_breakable, GIANT_OT_export_breakable, GIANT_PT_breakable)


def register():
    for c in CLASSES:
        bpy.utils.register_class(c)


def unregister():
    for c in reversed(CLASSES):
        bpy.utils.unregister_class(c)
