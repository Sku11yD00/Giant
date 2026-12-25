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
import re

import bmesh
import bpy
from bpy.props import BoolProperty, EnumProperty, IntProperty, StringProperty
from bpy_extras.io_utils import ExportHelper
from mathutils import Matrix, Vector
from mathutils.bvhtree import BVHTree

MATERIALS = ("concrete", "brick", "stone", "wood", "plaster", "drywall", "glass", "metal")

# Pieces a first-level cut makes, and pieces each of those is cut into a level down, by material.
DEFAULT_PIECES = {
    "concrete": (24, 6), "stone": (20, 6), "brick": (24, 4), "wood": (10, 5),
    "plaster": (40, 0), "drywall": (30, 0), "glass": (24, 0), "metal": (6, 0),
}

# What Giant keeps of one file, and the smallest piece it is worth cutting to (m).
MOST_PIECES = 2000
LEAST_SIZE = 0.05

# Words in a material's or texture's name that say what it is: what a thing is built of first, the
# shape of a thing (a beam, a log) only if nothing else says. The start of a word, or with "=" all of it.
NAME_HINTS = (
    (("glass", "glass"), ("window", "glass"), ("=pane", "glass"), ("=panes", "glass"),
     ("brick", "brick"), ("drywall", "drywall"), ("gypsum", "drywall"), ("plaster", "plaster"), ("stucco", "plaster"),
     ("concrete", "concrete"), ("cement", "concrete"), ("asphalt", "concrete"),
     ("stone", "stone"), ("rock", "stone"), ("marble", "stone"), ("granite", "stone"), ("cobble", "stone"),
     ("wood", "wood"), ("=bark", "wood"), ("=oak", "wood"), ("=pine", "wood"), ("plank", "wood"), ("timber", "wood"),
     ("metal", "metal"), ("steel", "metal"), ("=iron", "metal"), ("rust", "metal"), ("alumin", "metal"),
     ("copper", "metal"), ("chrome", "metal")),
    (("=log", "wood"), ("=logs", "wood"), ("beam", "wood")),
)


def words_of(name):
    """"M_RedBrick_01" -> m, red, brick."""
    return [w.lower() for w in re.findall(r"[A-Z]?[a-z]+|[A-Z]+(?![a-z])", name)]


def guess_material(obj):
    """What an object is made of, by its materials' and textures' names, then their look."""
    names = []
    for slot in obj.material_slots:
        m = slot.material
        if m is None:
            continue
        names.append(m.name)
        if m.use_nodes and m.node_tree is not None:
            for node in m.node_tree.nodes:
                if node.type == "TEX_IMAGE" and node.image is not None:
                    names.append(node.image.name)
    names.append(obj.name)
    for hints in NAME_HINTS:
        for name in names:
            words = words_of(name)
            for hint, kind in hints:
                if hint[1:] in words if hint[0] == "=" else any(w.startswith(hint) for w in words):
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


def seed_points(bm, count, kind, rng):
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


def cell_space(kind, grain, up):
    """The space the cells are made in (Voronoi there, planes back here): wood's cells are long
    along its grain, brick's wide and flat as courses."""
    s = Matrix.Identity(3)
    if kind == "wood":
        s[grain][grain] = 0.25  # (distance along the grain counts a quarter: long splinters)
    elif kind == "brick":
        s[up][up] = 2.0  # (height counts double: cells wider than tall)
    return s


def open_edges(bm):
    """Edges where the surface ends (an odd number of faces at them): a closed mesh has none."""
    return [e for e in bm.edges if len(e.link_faces) % 2 == 1]


def cap(bm, normal, inside_index):
    """Closes a cut's outlines with faces of the inside material: an outline within another is a
    hole in it (a hollow building cut through is a ring)."""
    edges = open_edges(bm)
    if not edges:
        return
    made = bmesh.ops.triangle_fill(bm, use_beauty=True, use_dissolve=False, edges=edges, normal=normal)["geom"]
    left = open_edges(bm)
    if left:  # (a sliver it would not take)
        made += bmesh.ops.holes_fill(bm, edges=left, sides=0)["faces"]
    for f in made:
        if isinstance(f, bmesh.types.BMFace) and f.is_valid:
            f.material_index = inside_index
            f.smooth = False
            f.normal_update()
            if f.normal.dot(normal) < 0.0:
                f.normal_flip()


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
        bmesh.ops.bisect_plane(bm, geom=geom, dist=1e-6, plane_co=middle, plane_no=normal, clear_outer=True)
        # (A cut a hair from a corner leaves edges of no length, which no filling closes.)
        if any(e.calc_length() < 1e-5 for e in bm.edges):
            bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
        cap(bm, normal, inside_index)
        if not bm.verts:
            break
    for v in bm.verts:
        v.co = inv @ v.co
    return bm


def bounds(bm):
    return (Vector([min(v.co[a] for v in bm.verts) for a in range(3)]), Vector([max(v.co[a] for v in bm.verts) for a in range(3)]))


def meet(p, q, by=1e-3):
    """Whether two bounds touch."""
    return all(p[0][a] <= q[1][a] + by and q[0][a] <= p[1][a] + by for a in range(3))


def shells(bm):
    """The closed surfaces of `bm`, each a bmesh of its own; one turned in (a hollow's inside) goes with the
    one round it. `bm` is freed."""
    part = {}
    count = 0
    for start in bm.verts:
        if start in part:
            continue
        run = [start]
        part[start] = count
        for v in run:
            for e in v.link_edges:
                o = e.other_vert(v)
                if o not in part:
                    part[o] = count
                    run.append(o)
        count += 1
    if count < 2:
        return [bm]
    of = [part[v] for v in bm.verts]
    out, hollows = [], []
    for k in range(count):
        one = take(bm, [p == k for p in of])
        (hollows if one.calc_volume(signed=True) < 0.0 else out).append(one)
    bm.free()
    if not out:
        return hollows
    for h in hollows:
        lo, hi = bounds(h)
        round_it = [o for o in out if all(bounds(o)[0][a] <= lo[a] and bounds(o)[1][a] >= hi[a] for a in range(3))]
        join(min(round_it or out, key=lambda o: abs(o.calc_volume())), h)
    return out


def take(bm, keep):
    """A copy of the vertices of `bm` that `keep` says, and what is between them."""
    one = bm.copy()
    bmesh.ops.delete(one, geom=[v for v, k in zip(one.verts, keep) if not k], context="VERTS")
    return one


def join(bm, other):
    """Adds `other` to `bm` and frees it."""
    mesh = bpy.data.meshes.new("giant join")
    other.to_mesh(mesh)
    other.free()
    bm.from_mesh(mesh)
    bpy.data.meshes.remove(mesh)


def cell_parts(sources, seeds, i, space, inside_index):
    """What the cell of seed i holds: the bits that touch as one bmesh, bits apart as another each (a cell
    across a room holds some of both its walls)."""
    out = []
    for source in sources:
        for bit in shells(cut_cell(source, seeds, i, space, inside_index)):
            if len(bit.faces) < 4:
                bit.free()
                continue
            box = bounds(bit)
            near = [o for o in out if meet(bounds(o), box)]
            for o in near:
                out.remove(o)
                join(bit, o)
            out.append(bit)
    return out


def inside_material(kind):
    name = "Inside_" + kind.capitalize()
    mat = bpy.data.materials.get(name)
    if mat is None:
        mat = bpy.data.materials.new(name)
        mat.diffuse_color = (0.55, 0.53, 0.5, 1.0) if kind != "wood" else (0.75, 0.6, 0.4, 1.0)
    return mat


def free_name(name):
    """`name` as Giant takes it (no bar, slash or hash), short enough for what is added to it, and not used by another
    breakable."""
    base = re.sub(r"[|/\\#]", "_", name)[:40]
    taken = {o.name for o in bpy.data.objects}
    n, free = 1, base
    while any(t in taken for t in (free + "_breakable", free + "_whole", f"L1_{free}_0")):
        n += 1
        free = f"{base}_{n}"
    return free


WORLD = {}  # where each object of the breakable being made is, by name


def make_piece(name, bm, frame, materials, parent, collection):
    """An object of `bm` (in `frame`) named `name`, its origin at its middle, parented to `parent`."""
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    for m in materials:
        mesh.materials.append(m)
    obj = bpy.data.objects.new(name, mesh)
    collection.objects.link(obj)
    # Origin to the middle of its bounds (Giant reads each piece about its own middle best).
    lo = Vector([min(v.co[a] for v in mesh.vertices) for a in range(3)])
    hi = Vector([max(v.co[a] for v in mesh.vertices) for a in range(3)])
    middle = (lo + hi) * 0.5
    mesh.transform(Matrix.Translation(-middle))
    place(obj, frame @ Matrix.Translation(middle), parent)
    return obj


def place(obj, world, parent):
    """Under `parent`, at `world` (kept by hand: Blender's own matrix_world is a step behind)."""
    obj.parent = parent
    obj.matrix_parent_inverse = Matrix.Identity(4)
    obj.matrix_basis = WORLD[parent.name].inverted() @ world
    WORLD[obj.name] = world


def room_for(bm, count):
    """How many pieces no smaller than LEAST_SIZE fit in `bm`, `count` at most."""
    size = [max(v.co[a] for v in bm.verts) - min(v.co[a] for v in bm.verts) for a in range(3)]
    thick = max(min(size), 1e-6)
    volume = abs(bm.calc_volume())
    fits = volume / LEAST_SIZE ** 3 if thick >= LEAST_SIZE else volume / thick / LEAST_SIZE ** 2
    return min(count, int(fits))


class NotCut(Exception):
    """Why a mesh cannot be cut, in words for the person."""


def fracture(obj, kind, pieces, sub_pieces, levels, seed, keep_whole, context):
    """Cuts `obj` (as it looks, with its modifiers) into a breakable hierarchy beside it. Returns the root
    empty and what to tell the person of it (or None). Raises NotCut, with nothing left behind."""
    rng = random.Random(seed)
    context.view_layer.update()
    evaluated = obj.evaluated_get(context.evaluated_depsgraph_get())
    # Its own frame, turned as it is but not scaled: grain and courses are of its real size.
    turn = obj.matrix_world.to_quaternion().to_matrix()
    frame = Matrix.Translation(obj.matrix_world.translation) @ turn.to_4x4()
    look = bpy.data.meshes.new_from_object(evaluated)
    look.transform(frame.inverted() @ obj.matrix_world)
    if obj.matrix_world.determinant() < 0.0:
        look.flip_normals()  # (mirrored: inside out)
    materials = [slot.material for slot in evaluated.material_slots] or [None]
    materials = [m.original if m is not None else None for m in materials]
    look.materials.clear()
    src = bmesh.new()
    src.from_mesh(look)
    if open_edges(src):  # (corners not joined, as many imported meshes have them)
        bmesh.ops.remove_doubles(src, verts=src.verts, dist=1e-5)
    bmesh.ops.triangulate(src, faces=src.faces[:])
    why = None
    if not src.faces:
        why = "it has no faces"
    elif open_edges(src):
        why = f"it is open at {len(open_edges(src))} edges. Fill the holes (Edit Mode: Select > All by Trait > Non Manifold shows them, F fills), or give a flat one thickness with a Solidify modifier"
    elif abs(src.calc_volume()) < 1e-9:
        why = "it is flat. Give it thickness with a Solidify modifier"
    if why is not None:
        src.free()
        bpy.data.meshes.remove(look)
        raise NotCut(why)
    if src.calc_volume(signed=True) < 0.0:
        bmesh.ops.reverse_faces(src, faces=src.faces[:])  # (all inside out)
    for m in materials:
        look.materials.append(m)
    whole_volume = src.calc_volume()
    inside_index = len(materials)
    materials = materials + [inside_material(kind)]
    size = [max(v.co[a] for v in src.verts) - min(v.co[a] for v in src.verts) for a in range(3)]
    space = cell_space(kind, max(range(3), key=lambda a: size[a]), max(range(3), key=lambda a: abs(turn[2][a])))

    collection = obj.users_collection[0] if obj.users_collection else context.scene.collection
    base = free_name(obj.name)
    root = bpy.data.objects.new(base + "_breakable", None)
    root.empty_display_type = "PLAIN_AXES"
    collection.objects.link(root)
    root.matrix_basis = Matrix.Translation(obj.matrix_world.translation)
    WORLD.clear()
    WORLD[root.name] = root.matrix_basis.copy()
    root["giant_breakable"] = 1
    root["giant_material"] = kind
    if keep_whole:
        whole = bpy.data.objects.new(base + "_whole", look)
        look.name = whole.name
        collection.objects.link(whole)
        place(whole, frame, root)
    gaps = 0

    def cut(bm, count, level, prefix, parent):
        nonlocal gaps
        made = []
        seeds = seed_points(bm, count, kind, rng)
        sources = shells(bm.copy())
        for i in range(len(seeds)):
            for part in cell_parts(sources, seeds, i, space, inside_index):
                gaps += 1 if open_edges(part) else 0
                made.append(make_piece(f"L{level}_{prefix}_{len(made)}", part, frame, materials, parent, collection))
                part.free()
        for source in sources:
            source.free()
        return made

    said = []
    fits = max(room_for(src, pieces), 2)
    if fits < pieces:
        said.append(f"cut into {fits}, not {pieces}: smaller than {LEAST_SIZE * 100:.0f} cm is lost in Giant")
    first = cut(src, fits, 1, base, root)
    src.free()
    held = sum(volume_of(o.data) for o in first)
    if levels >= 2 and sub_pieces >= 2:
        room = max(MOST_PIECES - len(first), 0) // max(len(first), 1)
        if sub_pieces > room:
            said.append(f"{room} pieces under each, not {sub_pieces}: Giant takes {MOST_PIECES} in a file")
        for k, piece in enumerate(first):
            bm = bmesh.new()
            bm.from_mesh(piece.data)
            count = room_for(bm, min(sub_pieces, room))
            if count >= 2:
                bmesh.ops.transform(bm, matrix=frame.inverted() @ WORLD[piece.name], verts=bm.verts)
                for c in cut(bm, count, 2, f"{base}_{k}", piece):
                    c.hide_set(True)  # (they stand inside their parent until it breaks)
            bm.free()
    if not keep_whole:
        bpy.data.meshes.remove(look)
    if gaps or abs(held - whole_volume) > 0.02 * whole_volume:
        said.append(f"{gaps} pieces have gaps, and they hold {100 * held / whole_volume:.0f} % of it: look for faces that cross each other (Mesh > Clean Up)")
    obj.hide_set(True)
    for o in context.selected_objects:
        o.select_set(False)
    root.select_set(True)
    context.view_layer.objects.active = root  # (Export takes the active one)
    context.view_layer.update()
    return root, "; ".join(said) or None


def volume_of(mesh):
    bm = bmesh.new()
    bm.from_mesh(mesh)
    v = abs(bm.calc_volume())
    bm.free()
    return v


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
        made = []
        for obj in meshes:
            kind = guess_material(obj) if self.material == "AUTO" else self.material.lower()
            first, under = DEFAULT_PIECES[kind]
            pieces = self.pieces or first
            sub = under if self.sub_pieces < 0 else self.sub_pieces
            try:
                root, said = fracture(obj, kind, pieces, sub, 2 if sub >= 2 else 1, self.seed, self.keep_whole, context)
            except NotCut as why:
                self.report({"WARNING"}, f"{obj.name}: not cut, {why}")
                continue
            made.append(root)
            if said is not None:
                self.report({"WARNING"}, f"{obj.name}: {said}")
            count = sum(o.name.startswith("L1_") for o in root.children)
            self.report({"INFO"}, f"{obj.name}: {kind}, {count} pieces under {root.name}")
        for root in made:
            root.select_set(True)
        return {"FINISHED"} if made else {"CANCELLED"}


class GIANT_OT_export_breakable(bpy.types.Operator, ExportHelper):
    bl_idname = "giant.export_breakable"
    bl_label = "Export Breakable .glb"
    bl_description = "Export the selected breakable (its root and everything under it) as one .glb for Giant"

    filename_ext = ".glb"  # (added when left out; ExportHelper asks before a file is replaced)
    filter_glob: StringProperty(default="*.glb", options={"HIDDEN"})

    def invoke(self, context, event):
        root = find_root(context.active_object)
        if root is None:
            self.report({"ERROR"}, "Select a breakable (made with Make Breakable) or its root")
            return {"CANCELLED"}
        self.filepath = bpy.path.abspath("//") + bpy.path.clean_name(root.name) + ".glb"
        return ExportHelper.invoke(self, context, event)

    def execute(self, context):
        root = find_root(context.active_object)
        if root is None:
            self.report({"ERROR"}, "Select a breakable (made with Make Breakable) or its root")
            return {"CANCELLED"}
        path = bpy.path.ensure_ext(self.filepath, self.filename_ext)
        lost = [o.name for o in descendants(root) if o.name not in context.view_layer.objects]
        if lost:
            self.report({"ERROR"}, f"{len(lost)} of its pieces are in a collection that is switched off (its checkbox in the Outliner), such as {lost[0]}")
            return {"CANCELLED"}
        export(root, path, context)
        self.report({"INFO"}, f"Exported {root.name} to {path}")
        return {"FINISHED"}


def export(root, filepath, context):
    """The root and all under it as one GLB, as Giant reads it: extras on, +Y up, modifiers
    applied, hidden pieces included."""
    objects = descendants(root)
    hidden = [o for o in objects if o.hide_get()]
    off = [o for o in objects if o.hide_viewport]
    chosen = context.selected_objects
    for o in off:
        o.hide_viewport = False
    for o in hidden:
        o.hide_set(False)
    for o in chosen:
        o.select_set(False)
    for o in objects:
        o.select_set(True)
    try:
        bpy.ops.export_scene.gltf(filepath=filepath, export_format="GLB", use_selection=True, export_extras=True,
                                  export_yup=True, export_apply=True)
    finally:
        for o in objects:
            o.select_set(False)
        for o in chosen:
            o.select_set(True)
        for o in hidden:
            o.hide_set(True)
        for o in off:
            o.hide_viewport = True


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
