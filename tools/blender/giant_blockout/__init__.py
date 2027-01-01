# Giant Blockout: opens a blockout the Giant editor wrote (export_blockout: a .glb) at its true size in metres,
# each block an object of its own with its face colours showing, and sends the pieces modelled over it back,
# each to the same spot in the engine (import_blockout_pieces). docs/blockout-blender.md
#
# Install: Blender 4.2 or newer, Edit > Preferences > Get Extensions > Install from Disk, pick the zip of this
# folder (tools/blender/giant_blockout). The panel is in the 3D view's sidebar (N), tab "Giant".
#
# The .glb is read here, not by Blender's own importer: the engine cuts every face into triangles with corners of
# its own, and a mesh to model on needs its faces whole (loop cuts run round quads) and joined at their corners.
#
# What is kept where (custom properties; ids are text, for Blender's whole numbers end at 2^31):
#   scene    giant_origin   the engine's place (metres, Y up, x y z) of this scene's zero
#            giant_source   the .glb opened last: pieces go to the folder blockout_pieces beside it
#   block    giant_id       the engine's thing it is;  giant_was: what it was when opened (unchanged: no piece)
#   piece    giant_replaces the blocks it stands for, "12 15";  giant_file: its file's name, so that it stays the
#                           same thing in the engine when its object is renamed

import hashlib
import json
import math
import os
import re
import struct

import bpy
from bpy.props import BoolProperty, StringProperty
from bpy_extras.io_utils import ImportHelper
from mathutils import Matrix, Quaternion, Vector

BLOCKS = "Giant Blockout"  # the collections
PIECES = "Giant Pieces"
COLOUR = "Face Colour"  # the colour attribute
MANIFEST = "giant_pieces.json"
WELD = 1e-4  # metres: corners closer than this are one
MOST_MATERIALS = 32  # of one mesh in the engine


class Refused(Exception):
    """Why not, in words for the person."""


# ---- Axes: the engine and glTF have Y up, Blender has Z up. ----

def to_blender(p):
    return Vector((p[0], -p[2], p[1]))


def from_blender(p):
    return [p[0], p[2], -p[1]]


def turn_to_blender(q):  # x, y, z, w
    return Quaternion((q[3], q[0], -q[2], q[1])).normalized()


def turn_from_blender(q):
    return [q.x, q.z, -q.y, q.w]


# ---- Reading the .glb ----

COMPONENTS = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
PARTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}


class Glb:
    def __init__(self, path):
        try:
            with open(path, "rb") as f:
                data = f.read()
        except OSError as e:
            raise Refused(f"Cannot read {path}: {e.strerror}") from e
        self.json, self.bin = None, b""
        try:
            magic, version, _ = struct.unpack_from("<4sII", data)
            if magic != b"glTF" or version != 2:
                raise Refused("Not a .glb file")
            at = 12
            while at + 8 <= len(data):
                size, kind = struct.unpack_from("<I4s", data, at)
                chunk = data[at + 8:at + 8 + size]
                if len(chunk) < size:
                    raise Refused("The file is cut short: export the blockout again")
                if kind == b"JSON":
                    self.json = json.loads(chunk.decode("utf-8"))
                elif kind == b"BIN\0":
                    self.bin = chunk
                at += 8 + size
        except (struct.error, ValueError) as e:
            raise Refused("The file is damaged: export the blockout again") from e
        if not isinstance(self.json, dict):
            raise Refused("Not a .glb file")

    def values(self, index):
        """An accessor's rows (tuples, or plain numbers for scalars)."""
        a = self.json["accessors"][index]
        v = self.json["bufferViews"][a["bufferView"]]
        letter, size = COMPONENTS[a["componentType"]]
        parts = PARTS[a["type"]]
        at = v.get("byteOffset", 0) + a.get("byteOffset", 0)
        step = v.get("byteStride") or size * parts
        count = a["count"]
        if step == size * parts:
            flat = struct.unpack_from(f"<{count * parts}{letter}", self.bin, at)
            return list(flat) if parts == 1 else list(zip(*[iter(flat)] * parts))
        rows = [struct.unpack_from(f"<{parts}{letter}", self.bin, at + i * step) for i in range(count)]
        return [r[0] for r in rows] if parts == 1 else rows

    def view(self, index):
        v = self.json["bufferViews"][index]
        at = v.get("byteOffset", 0)
        return self.bin[at:at + v["byteLength"]]


# ---- Triangles back to faces ----

class Groups:
    def __init__(self, count):
        self.up = list(range(count))

    def of(self, a):
        up = self.up
        while up[a] != a:
            up[a] = up[up[a]]
            a = up[a]
        return a

    def join(self, a, b):
        self.up[self.of(a)] = self.of(b)


def whole_faces(points, normals, triangles):
    """The faces these triangles were cut from, as lists of corners: the engine gives each face corners of its
    own, so triangles that share two of them are of one face if it is flat or lit as if it were. (A cylinder's
    side is one strip of shared corners: there only triangles in one plane join.)"""
    across = {}
    flat = []
    for t, (a, b, c) in enumerate(triangles):
        across[a, b] = across[b, c] = across[c, a] = t
        n = (points[b] - points[a]).cross(points[c] - points[a])
        flat.append(n.normalized() if n.length > 1e-12 else None)
    groups = Groups(len(triangles))
    for t, tri in enumerate(triangles):
        for k in range(3):
            o = across.get((tri[(k + 1) % 3], tri[k]))
            if o is None or o <= t:
                continue
            first = normals[tri[0]]
            lit_flat = all(first.dot(normals[v]) > 0.99999 for v in (*tri, *triangles[o]))
            if lit_flat or (flat[t] is not None and flat[o] is not None and flat[t].dot(flat[o]) > 0.999995):
                groups.join(t, o)
    members = {}
    for t in range(len(triangles)):
        members.setdefault(groups.of(t), []).append(t)
    faces = []
    for group in members.values():
        loop = border([triangles[t] for t in group]) if len(group) > 1 else list(triangles[group[0]])
        if loop:
            faces.append((loop, group[0]))
        else:
            faces.extend((list(triangles[t]), t) for t in group)
    return faces


def border(triangles):
    """The one loop round these triangles (None: not one loop)."""
    edges = {(t[k], t[(k + 1) % 3]) for t in triangles for k in range(3)}
    after = {}
    for a, b in edges:
        if (b, a) not in edges:
            if a in after:
                return None
            after[a] = b
    if len(after) < 3:
        return None
    start = at = min(after)
    loop = []
    while True:
        loop.append(at)
        at = after.get(at)
        if at is None or len(loop) > len(after):
            return None
        if at == start:
            return loop if len(loop) == len(after) else None


def same_places(points):
    """For each point the number of its place (points closer than WELD share one)."""
    cells, out = {}, []
    for p in points:
        q = [c / WELD for c in p]
        near = [{math.floor(c - 0.4), math.floor(c + 0.4)} for c in q]
        found = next((cells[x, y, z] for x in near[0] for y in near[1] for z in near[2] if (x, y, z) in cells), None)
        if found is None:
            found = len(cells)
            # (Each place has one cell, so a place's number is the count of cells before it.)
            cells[tuple(math.floor(c) for c in q)] = found
        out.append(found)
    return out


def joined_corners(faces, points, place_of):
    """Which corners are one vertex: corners of faces that meet at an edge of the same solid. A doorway is three
    boxes that touch; each stays closed by itself instead of all sharing edges, which no tool could work on.
    Returns for each face its corners' vertex numbers, and each vertex's place."""
    first = []
    count = 0
    for loop in faces:
        first.append(count)
        count += len(loop)
    runs = {}  # (place, place) -> [(face, corner)]
    for f, loop in enumerate(faces):
        for k, v in enumerate(loop):
            runs.setdefault((place_of[v], place_of[loop[(k + 1) % len(loop)]]), []).append((f, k))
    normals = {}

    def normal(f):
        if f not in normals:
            n = Vector((0, 0, 0))
            loop = faces[f]
            o = points[loop[0]]
            for k in range(1, len(loop) - 1):
                n += (points[loop[k]] - o).cross(points[loop[k + 1]] - o)
            normals[f] = n.normalized()
        return normals[f]

    groups = Groups(count)
    for (a, b), ahead in runs.items():
        back = runs.get((b, a))
        if not back or a > b or a == b:
            continue
        back = list(back)
        for f, k in ahead:
            if not back:
                break
            pick = 0
            if len(ahead) > 1 or len(back) > 1:
                # The face met first when turning from this one into the solid behind it.
                loop = faces[f]
                along = (points[loop[(k + 1) % len(loop)]] - points[loop[k]]).normalized()
                n = normal(f)
                inward = n.cross(along)

                def turn(other):
                    g, j = other
                    # (Its own edge runs the other way.)
                    t = normal(g).cross(-along)
                    angle = math.atan2(t.dot(-n), t.dot(inward))
                    return angle if angle > 1e-4 else angle + 2 * math.pi

                pick = min(range(len(back)), key=lambda i: turn(back[i]))
            g, j = back.pop(pick)
            size_f, size_g = len(faces[f]), len(faces[g])
            groups.join(first[f] + k, first[g] + (j + 1) % size_g)
            groups.join(first[f] + (k + 1) % size_f, first[g] + j)
    numbers, where, out = {}, [], []
    for f, loop in enumerate(faces):
        corners = []
        for k, v in enumerate(loop):
            g = groups.of(first[f] + k)
            if g not in numbers:
                numbers[g] = len(where)
                where.append(points[v])
            corners.append(numbers[g])
        if len(set(corners)) < len(corners):  # (it touches itself: corners of its own)
            corners = list(range(len(where), len(where) + len(loop)))
            where.extend(points[v] for v in loop)
        out.append(corners)
    return out, where


# ---- Making it in Blender ----

def image_of(glb, index):
    """The engine's picture (the 1 m grid), kept inside the .blend."""
    source = glb.json["images"][glb.json["textures"][index]["source"]]
    data = glb.view(source["bufferView"])
    mark = hashlib.sha1(data).hexdigest()
    for image in bpy.data.images:
        if image.get("giant_image") == mark:
            return image
    name = source.get("name", "blockout_grid")
    image = bpy.data.images.new(name, 8, 8)
    image.pack(data=data, data_len=len(data))
    image.source = "FILE"
    image["giant_image"] = mark
    return image


def material_of(glb, index):
    source = glb.json["materials"][index]
    name = source.get("name", "Blockout")
    pbr = source.get("pbrMetallicRoughness", {})
    colour = tuple(pbr.get("baseColorFactor", (1, 1, 1, 1)))
    for had in bpy.data.materials:
        # (One given another colour here is the person's own now.)
        if had.get("giant_name") == name and same(had["giant_colour"], colour) and same(had.diffuse_color, colour):
            return had
    m = bpy.data.materials.new(name)
    m["giant_name"] = name
    m["giant_colour"] = colour
    m.diffuse_color = colour  # what Solid view shows
    m.roughness = pbr.get("roughnessFactor", 1.0)
    m.use_nodes = True
    nodes, links = m.node_tree.nodes, m.node_tree.links
    shader = next(n for n in nodes if n.type == "BSDF_PRINCIPLED")
    shader.inputs["Base Color"].default_value = colour
    shader.inputs["Roughness"].default_value = pbr.get("roughnessFactor", 1.0)
    shader.inputs["Metallic"].default_value = pbr.get("metallicFactor", 1.0)
    if "baseColorTexture" in pbr:
        picture = nodes.new("ShaderNodeTexImage")
        picture.image = image_of(glb, pbr["baseColorTexture"]["index"])
        picture.location = (-620, 300)
        mix = nodes.new("ShaderNodeMix")  # (as Blender's own glTF files have it, so it goes out again as it came)
        mix.data_type = "RGBA"
        mix.blend_type = "MULTIPLY"
        mix.location = (-260, 300)
        mix.inputs[0].default_value = 1.0
        mix.inputs[7].default_value = colour
        links.new(picture.outputs["Color"], mix.inputs[6])
        links.new(mix.outputs[2], shader.inputs["Base Color"])
    return m


def same(a, b, by=1e-4):
    return len(a) == len(b) and all(abs(x - y) <= by for x, y in zip(a, b))


def mesh_of(glb, index, scale):
    source = glb.json["meshes"][index]
    points, normals, uvs, triangles, used = [], [], [], [], []
    slots = []
    for p in source["primitives"]:
        if p.get("mode", 4) != 4:
            continue
        base = len(points)
        these = [to_blender(v) for v in glb.values(p["attributes"]["POSITION"])]
        points += these
        if "NORMAL" in p["attributes"]:
            normals += [to_blender(v) for v in glb.values(p["attributes"]["NORMAL"])]
        else:
            normals += [Vector((0, 0, 0))] * len(these)
        if "TEXCOORD_0" in p["attributes"]:
            uvs += glb.values(p["attributes"]["TEXCOORD_0"])
        else:
            uvs += [(0.0, 0.0)] * len(these)
        corners = glb.values(p["indices"]) if "indices" in p else list(range(len(these)))
        material = p.get("material")
        if material not in slots:
            slots.append(material)
        for k in range(0, len(corners) - 2, 3):
            triangles.append((base + corners[k], base + corners[k + 1], base + corners[k + 2]))
            used.append(slots.index(material))
    found = whole_faces(points, normals, triangles)
    faces = [loop for loop, _ in found]
    corners, where = joined_corners(faces, points, same_places(points))
    mesh = bpy.data.meshes.new(source.get("name", "Block"))
    mesh.from_pydata([p * scale for p in where], [], corners)
    for m in slots:
        mesh.materials.append(material_of(glb, m) if m is not None else None)
    mesh.polygons.foreach_set("material_index", [used[t] for _, t in found])
    # A face lit as if it were round (a cylinder's side) is smooth.
    smooth = []
    for loop in faces:
        n = normals[loop[0]]
        smooth.append(any(n.dot(normals[v]) < 0.9999 for v in loop))
    mesh.polygons.foreach_set("use_smooth", smooth)
    layer = mesh.uv_layers.new(name="UVMap")
    flat = []
    for loop in faces:
        for v in loop:
            flat += (uvs[v][0], 1.0 - uvs[v][1])
    layer.data.foreach_set("uv", flat)
    mesh.validate()
    mesh.update()
    bake_colours(mesh)
    return mesh


def colour_of(material):
    if material is None:
        return (0.8, 0.8, 0.8, 1.0)
    return tuple(material.diffuse_color)


def bake_colours(mesh, materials=None):
    """Each face's colour (its material's) as a colour attribute, for tools and materials that read one."""
    colours = [colour_of(m) for m in (materials or mesh.materials)] or [colour_of(None)]
    layer = mesh.color_attributes.get(COLOUR)
    if layer is not None and (layer.domain != "CORNER" or layer.data_type != "FLOAT_COLOR"):
        mesh.color_attributes.remove(layer)
        layer = None
    if layer is None:
        layer = mesh.color_attributes.new(COLOUR, "FLOAT_COLOR", "CORNER")
    flat = []
    for p in mesh.polygons:
        flat += colours[min(p.material_index, len(colours) - 1)] * p.loop_total
    layer.data.foreach_set("color", flat)
    mesh.color_attributes.active_color = layer
    mesh.color_attributes.render_color_index = mesh.color_attributes.active_color_index


def collection(scene, name):
    for c in scene.collection.children_recursive:
        if c.get("giant_collection") == name:
            return c
    c = bpy.data.collections.new(name)
    c["giant_collection"] = name
    scene.collection.children.link(c)
    return c


def what_it_is(obj):
    """A mark of an object's shape, place and materials: a block whose mark is still the same was not worked on."""
    h = hashlib.sha1()
    mesh = obj.data
    xyz = [0.0] * (len(mesh.vertices) * 3)
    mesh.vertices.foreach_get("co", xyz)
    h.update(struct.pack(f"<{len(xyz)}f", *xyz))
    for of, name in ((mesh.loops, "vertex_index"), (mesh.polygons, "loop_total"), (mesh.polygons, "material_index")):
        numbers = [0] * len(of)
        of.foreach_get(name, numbers)
        h.update(struct.pack(f"<{len(numbers)}i", *numbers))
    for s in obj.material_slots:
        h.update((s.material.name if s.material else "").encode() + b"\0")
        h.update(struct.pack("<4f", *colour_of(s.material)))
    h.update(",".join(f"{v + 0.0:.5f}" for row in obj.matrix_world for v in row).replace("-0.00000", "0.00000").encode())
    return h.hexdigest()


def untouched(obj):
    return "giant_was" in obj and obj.type == "MESH" and not obj.modifiers and obj["giant_was"] == what_it_is(obj)


def metres(scene):
    """Metres in one of the scene's units (Blender keeps lengths in units of Unit Scale)."""
    return scene.unit_settings.scale_length or 1.0


def open_blockout(path, context):
    """Returns what was done: {"made", "updated", "kept", "gone"}: counts."""
    glb = Glb(path)
    scenes = glb.json.get("scenes") or [{}]
    about = scenes[glb.json.get("scene", 0)]
    origin = (about.get("extras") or {}).get("giant_origin")
    if origin is None:
        raise Refused("Not a Giant blockout (the editor's Export to Blender writes them). Other .glb files: File > Import > glTF 2.0")
    scene = context.scene
    if "giant_origin" not in scene:
        scene["giant_origin"] = [float(v) for v in origin]
        scene.unit_settings.system = "METRIC"
        scene.unit_settings.length_unit = "METERS"
    scene["giant_source"] = os.path.abspath(path)
    # A second blockout in this scene stands where it stands in the engine, seen from the first one's zero.
    shift = [float(a) - b for a, b in zip(origin, scene["giant_origin"])]
    unit = 1.0 / metres(scene)
    hide_startup_cube(scene)
    home = collection(scene, BLOCKS)
    had = {}
    for o in scene.objects:
        if "giant_id" in o and o.type == "MESH":
            had.setdefault(o["giant_id"], []).append(o)
    done = {"made": 0, "updated": 0, "kept": 0, "gone": 0}
    seen = set()
    fresh = []
    for index in about.get("nodes", []):
        node = glb.json["nodes"][index]
        if "mesh" not in node:
            continue
        extras = node.get("extras") or {}
        name = node.get("name", "Block")
        key = str(extras.get("giant_id", name))
        seen.add(key)
        place = Matrix.LocRotScale(to_blender([a + b for a, b in zip(node.get("translation", (0, 0, 0)), shift)]) * unit,
                                   turn_to_blender(node.get("rotation", (0, 0, 0, 1))), None)
        old = had.get(key, [])
        obj = next((o for o in old if untouched(o)), None)
        if old and obj is None:
            done["kept"] += 1  # (worked on here: it stays as it is)
            continue
        mesh = mesh_of(glb, node["mesh"], unit)
        if obj is None:
            obj = bpy.data.objects.new(name, mesh)
            home.objects.link(obj)
            done["made"] += 1
        else:
            before = obj.data
            obj.data = mesh
            mesh.name = before.name
            if before.users == 0:
                bpy.data.meshes.remove(before)
            obj.name = name
            done["updated"] += 1
        obj.matrix_world = place
        obj["giant_id"] = key
        for k in ("giant_block", "giant_model"):
            if k in extras:
                obj[k] = extras[k]
            elif k in obj:
                del obj[k]
        fresh.append(obj)
    context.view_layer.update()
    for obj in fresh:
        obj["giant_was"] = what_it_is(obj)
    done["gone"] = sum(1 for key, old in had.items() if key not in seen and any(untouched(o) for o in old))
    show(context, fresh)
    return done


def hide_startup_cube(scene):
    """Blender's own starting cube, never touched, would go to the engine as a piece."""
    o = scene.objects.get("Cube")
    if o is not None and o.type == "MESH" and len(o.data.vertices) == 8 and not o.modifiers and o.name in bpy.context.view_layer.objects:
        if same(o.dimensions, (2, 2, 2)) and same(o.location, (0, 0, 0)) and same(o.rotation_euler, (0, 0, 0)):
            o.hide_set(True)


def show(context, objects):
    """Far enough to see it all, colours on."""
    far_out = max((o.matrix_world.translation.length + max(o.dimensions) for o in objects), default=0.0)
    for screen in bpy.data.screens:
        for area in screen.areas:
            for space in area.spaces:
                if space.type == "VIEW_3D":
                    space.clip_end = max(space.clip_end, far_out * 4)
                    if space.shading.type == "SOLID":
                        space.shading.color_type = "MATERIAL"


# ---- The grid on faces worked on ----

def retile(mesh, unit=1.0):
    """Faces that wear the blockout's grid: where pulling a face stretched it, laid again in metres, as the
    engine lays it (along the axis the face looks most, from the mesh's low corner). Returns how many."""
    layer = mesh.uv_layers.active
    grids = {i for i, m in enumerate(mesh.materials) if m is not None and m.get("giant_colour") is not None
             and m.use_nodes and any(n.type == "TEX_IMAGE" for n in m.node_tree.nodes)}
    if not grids or not mesh.vertices:
        return 0
    if layer is None:
        layer = mesh.uv_layers.new(name="UVMap")
    points = [from_blender(v.co * unit) for v in mesh.vertices]
    low = [min(p[a] for p in points) for a in range(3)]
    count = 0
    for face in mesh.polygons:
        if face.material_index not in grids:
            continue
        n = [abs(v) for v in from_blender(face.normal)]
        if n[1] >= n[0] and n[1] >= n[2]:
            lay = lambda p: (p[0] - low[0], 1.0 - (p[2] - low[2]))
        elif n[0] >= n[2]:
            lay = lambda p: (p[2] - low[2], 1.0 + (p[1] - low[1]))
        else:
            lay = lambda p: (p[0] - low[0], 1.0 + (p[1] - low[1]))
        loops = list(face.loop_indices)
        where = [points[mesh.loops[i].vertex_index] for i in loops]
        want = [lay(p) for p in where]
        have = [layer.data[i].uv for i in loops]
        good = metred = True
        for k in range(len(loops)):
            j = (k + 1) % len(loops)
            has = (have[j][0] - have[k][0], have[j][1] - have[k][1])
            if math.hypot(has[0] - want[j][0] + want[k][0], has[1] - want[j][1] + want[k][1]) > 0.002:
                good = False
            # (Wrapped round a cylinder: metres along the face itself.)
            long = math.dist(where[j], where[k])
            if abs(math.hypot(*has) - long) > 0.002 + 0.01 * long:
                metred = False
        if good or metred:
            continue
        for i, uv in zip(loops, want):
            layer.data[i].uv = uv
        count += 1
    return count


# ---- Sending pieces back ----

def file_word(name):
    word = re.sub(r"[^\w\-]+", "_", name).strip("_")[:80] or "piece"
    if re.fullmatch(r"(?i)con|prn|aux|nul|com\d|lpt\d", word):  # (names Windows keeps for itself)
        word += "_piece"
    return word


def breakable_root(obj):
    while obj is not None:
        if obj.get("giant_breakable"):
            return obj
        obj = obj.parent
    return None


def find_pieces(context, only_selected):
    """What goes: every shown mesh, curve or text that is not an untouched block; linked copies and collection
    instances too. Returns [(object, name, key, place)], notes: the same key is the same mesh."""
    out, notes = [], []
    breakables = set()
    graph = context.evaluated_depsgraph_get()
    touched = {}
    for it in graph.object_instances:
        source = it.object.original
        holder = it.parent.original if it.is_instance and it.parent is not None else source
        if source.type not in {"MESH", "CURVE", "SURFACE", "FONT", "META"} or not it.show_self:
            continue
        if not holder.visible_get() or (only_selected and not holder.select_get()):
            continue
        root = breakable_root(holder)
        if root is not None:
            breakables.add(root.name)
            continue
        if not it.is_instance:
            if source.name not in touched:
                touched[source.name] = not untouched(source)
            if not touched[source.name]:
                continue
        place = it.matrix_world.copy()
        by_mesh = source.type == "MESH" and not source.modifiers and all(s.link == "DATA" for s in source.material_slots)
        if it.is_instance and it.object.type == "MESH" and it.object.data.original is not source.data and not it.instance_object:
            key = ("made", it.object.data.as_pointer())
        elif by_mesh:
            key = ("mesh", source.data.name_full)
        else:
            key = ("object", source.name_full)
        out.append((source, holder, source.name if holder is source else f"{holder.name} {source.name}", key, place))
    if breakables:
        notes.append(f"{len(breakables)} breakable left out, such as {min(breakables)}: send those with Export Breakable .glb")
    return out, notes


def exporter_options():
    want = dict(export_format="GLB", use_selection=True, export_yup=True, export_apply=False, export_extras=False,
                export_animations=False, export_skins=False, export_morph=False, export_cameras=False, export_lights=False,
                export_materials="EXPORT", use_visible=False, use_active_scene=True)
    known = bpy.ops.export_scene.gltf.get_rna_type().properties
    return {k: v for k, v in want.items() if k in known}


def send_pieces(folder, context, only_selected=False):
    """Writes each piece's .glb and giant_pieces.json into `folder`. Returns (pieces, files, notes)."""
    scene = context.scene
    if "giant_origin" not in scene:
        raise Refused("Open a blockout first (Import Blockout): it says where the pieces belong")
    found, notes = find_pieces(context, only_selected)
    unit = metres(scene)
    shown_blocks = {o["giant_id"] for o in scene.objects if "giant_id" in o and o.visible_get() and untouched(o)}
    by_file = {}  # (key, scale and shear) -> the pieces drawing it
    flat = []
    for source, holder, name, key, place in found:
        turn = place.to_quaternion()
        bare = turn.to_matrix().inverted() @ place.to_3x3()
        if abs(bare.determinant()) < 1e-12:
            flat.append(name)
            continue
        shape = tuple(round(v, 5) + 0.0 for row in bare for v in row)
        by_file.setdefault((key, shape), []).append((source, holder, name, turn, place.translation * unit, bare))
    if flat:
        notes.append(f"{len(flat)} scaled to nothing left out, such as {flat[0]}")
    try:
        os.makedirs(folder, exist_ok=True)
    except OSError as e:
        raise Refused(f"Cannot make {folder}: {e.strerror}") from e
    for group in by_file.values():
        group.sort(key=lambda p: p[2])
    # Names of files: one a piece had before is its own again; else its object's name.
    words, taken = {}, set()

    def claim(entry, word):
        n, free = 1, word
        while free.lower() in taken:
            n += 1
            free = f"{word}_{n}"
        taken.add(free.lower())
        words[entry] = free

    entries = sorted(by_file, key=lambda e: by_file[e][0][2])
    had = {e: next((p[0]["giant_file"] for p in by_file[e] if "giant_file" in p[0]), None) for e in entries}
    # (Of two with one name, a copy has it from the other: the one named like it goes first.)
    for e in sorted((e for e in entries if had[e]), key=lambda e: (file_word(by_file[e][0][2]) != had[e], by_file[e][0][2])):
        if had[e].lower() not in taken:
            claim(e, had[e])
    for e in entries:
        if e not in words:
            claim(e, file_word(by_file[e][0][2]))

    pieces, files, no_block, many = [], 0, 0, []
    window = context.window_manager
    options = exporter_options()
    graph = context.evaluated_depsgraph_get()
    # (Blender's exporter walks the whole scene for every file: each piece is alone in a scene of its own.)
    bench = bpy.data.scenes.new("Giant export")
    window.progress_begin(0, max(len(entries), 1))
    try:
        for count, e in enumerate(entries):
            window.progress_update(count)
            source, _, _, _, _, bare = by_file[e][0]
            written = write_piece(source, e[0], bare, unit, os.path.join(folder, words[e] + ".glb"), words[e], options, graph, bench, context)
            if written is None:
                continue  # (nothing to see: no faces)
            files += 1
            if written > MOST_MATERIALS:
                many.append(words[e])
            for source, holder, name, turn, at, _ in by_file[e]:
                piece = {"name": name, "file": words[e] + ".glb", "position": [round(v, 6) for v in from_blender(at)],
                         "rotation": [round(v, 8) for v in turn_from_blender(turn)], "scale": [1.0, 1.0, 1.0]}
                ids = [int(w) for w in str(holder.get("giant_replaces", "")).split() if w.isdigit()]
                own = holder.get("giant_id")
                # (A copy of a block that still stands there takes nobody's place.)
                if own is not None and str(own).isdigit() and own not in shown_blocks and int(own) not in ids:
                    ids.append(int(own))
                if ids:
                    piece["replaces"] = ids[0] if len(ids) == 1 else ids
                else:
                    no_block += 1
                pieces.append(piece)
                if source.library is None:
                    source["giant_file"] = words[e]
    finally:
        window.progress_end()
        bpy.data.scenes.remove(bench)
    if not pieces:
        raise Refused("No pieces to send: model over a block, or add a mesh (blocks not worked on stay in the engine as they are)")
    if many:
        notes.append(f"{many[0]} has more than {MOST_MATERIALS} materials, the most Giant draws on one mesh")
    if no_block:
        notes.append(f"{no_block} take no block's place (Set Blocks It Replaces)")
    path = os.path.join(folder, MANIFEST)
    with open(path + ".new", "w", encoding="utf-8") as f:
        json.dump({"giant_pieces": 1, "units": "metres", "up": "y", "origin": list(scene["giant_origin"]), "pieces": pieces}, f, indent=1)
    os.replace(path + ".new", path)  # (last, and whole: the engine never reads half of it)
    return len(pieces), files, notes


def write_piece(source, key, bare, unit, path, word, options, graph, bench, context):
    """One mesh as a .glb at zero, its scale worked in and modifiers applied. Returns how many materials it has
    (None: it has no faces)."""
    if key[0] == "made":
        found = next((i.object.data for i in graph.object_instances if i.is_instance and i.object.type == "MESH" and i.object.data.as_pointer() == key[1]), None)
        mesh = found.copy() if found is not None else None
    else:
        mesh = bpy.data.meshes.new_from_object(source.evaluated_get(graph), preserve_all_data_layers=True, depsgraph=graph)
    if mesh is None:
        return None
    obj = None
    try:
        if not mesh.polygons:
            return None
        mesh.name = word
        mesh.transform(bare.to_4x4() @ Matrix.Scale(unit, 4))
        if bare.determinant() < 0:
            mesh.flip_normals()
        retile(mesh)
        baked = mesh.color_attributes.get(COLOUR)
        if baked is not None:  # (its materials have the colours already: a viewer would multiply the two)
            mesh.color_attributes.remove(baked)
        obj = bpy.data.objects.new(word, mesh)
        bench.collection.objects.link(obj)
        try:
            with context.temp_override(scene=bench, view_layer=bench.view_layers[0]):
                obj.select_set(True)
                bench.view_layers[0].objects.active = obj
                bpy.ops.export_scene.gltf(filepath=path, **options)
        except RuntimeError as e:
            raise Refused(f"Cannot write {path}: {e}") from e
        return len({p.material_index for p in mesh.polygons})
    finally:
        if obj is not None:
            bpy.data.objects.remove(obj)
        bpy.data.meshes.remove(mesh)


# ---- Buttons ----

class GIANT_OT_import_blockout(bpy.types.Operator, ImportHelper):
    bl_idname = "giant.import_blockout"
    bl_label = "Import Blockout"
    bl_description = "Open a blockout the Giant editor exported, at its true size. Again: blocks changed in Giant are updated, ones worked on here stay"
    bl_options = {"REGISTER", "UNDO"}

    filename_ext = ".glb"
    filter_glob: StringProperty(default="*.glb", options={"HIDDEN"})

    def invoke(self, context, event):
        if context.scene.get("giant_source"):
            self.filepath = context.scene["giant_source"]
        return ImportHelper.invoke(self, context, event)

    def execute(self, context):
        if context.mode != "OBJECT":
            bpy.ops.object.mode_set(mode="OBJECT")
        try:
            done = open_blockout(bpy.path.abspath(self.filepath), context)
        except Refused as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        said = [f"{done['made']} blocks opened"]
        if done["updated"]:
            said.append(f"{done['updated']} updated")
        if done["kept"]:
            said.append(f"{done['kept']} worked on here left as they are")
        if done["gone"]:
            said.append(f"{done['gone']} not in this file left as they are")
        self.report({"INFO"}, ", ".join(said))
        return {"FINISHED"}


class GIANT_OT_make_pieces(bpy.types.Operator):
    bl_idname = "giant.make_pieces"
    bl_label = "Make Pieces from Blocks"
    bl_description = "Copy the selected blocks as pieces to model on and hide the blocks, which stay as they were to go back to"
    bl_options = {"REGISTER", "UNDO"}

    @classmethod
    def poll(cls, context):
        return context.mode == "OBJECT" and any("giant_id" in o for o in context.selected_objects)

    def execute(self, context):
        home = collection(context.scene, PIECES)
        blocks = [o for o in context.selected_objects if "giant_id" in o and o.type == "MESH"]
        for block in blocks:
            piece = block.copy()
            piece.data = block.data.copy()
            piece["giant_replaces"] = str(block["giant_id"])
            for k in ("giant_id", "giant_was", "giant_block", "giant_model", "giant_file"):
                if k in piece:
                    del piece[k]
            home.objects.link(piece)
            piece.name = block.name + " piece"
            piece.select_set(True)
            context.view_layer.objects.active = piece
            block.select_set(False)
            block.hide_set(True)
        self.report({"INFO"}, f"{len(blocks)} pieces to model on")
        return {"FINISHED"}


class GIANT_OT_set_replaces(bpy.types.Operator):
    bl_idname = "giant.set_replaces"
    bl_label = "Set Blocks It Replaces"
    bl_description = "Select the blocks, then your piece last: Giant hides those blocks when the piece comes in. Only the piece selected: it replaces none"
    bl_options = {"REGISTER", "UNDO"}

    @classmethod
    def poll(cls, context):
        return context.mode == "OBJECT" and context.active_object is not None and context.active_object.select_get()

    def execute(self, context):
        piece = context.active_object
        if untouched(piece):
            self.report({"ERROR"}, "The one selected last is a block: select your piece last")
            return {"CANCELLED"}
        ids = []
        for o in context.selected_objects:
            if o is not piece and "giant_id" in o and o["giant_id"] not in ids:
                ids.append(o["giant_id"])
        piece["giant_replaces"] = " ".join(ids)
        self.report({"INFO"}, f"{piece.name} replaces {len(ids)} blocks")
        return {"FINISHED"}


class GIANT_OT_refresh_faces(bpy.types.Operator):
    bl_idname = "giant.refresh_faces"
    bl_label = "Refresh Grid and Colours"
    bl_description = "On the selected meshes: lay the metre grid again where pulling faces stretched it, and bake each face's colour into the colour attribute"
    bl_options = {"REGISTER", "UNDO"}

    @classmethod
    def poll(cls, context):
        return any(o.type == "MESH" for o in context.selected_objects)

    def execute(self, context):
        mode = context.mode
        if mode != "OBJECT":
            bpy.ops.object.mode_set(mode="OBJECT")
        seen, count = set(), 0
        for o in context.selected_objects:
            if o.type == "MESH" and o.data.library is None and o.data.name not in seen:
                seen.add(o.data.name)
                count += retile(o.data, metres(context.scene))
                bake_colours(o.data, [s.material for s in o.material_slots])
        if mode == "EDIT_MESH":
            bpy.ops.object.mode_set(mode="EDIT")
        self.report({"INFO"}, f"Grid laid again on {count} faces")
        return {"FINISHED"}


class GIANT_OT_send_pieces(bpy.types.Operator):
    bl_idname = "giant.send_pieces"
    bl_label = "Send Pieces to Giant"
    bl_description = "Write every piece (what you modelled or changed, as shown) beside the blockout; in Giant press Bring Pieces Back. Blocks you left alone are not sent"
    bl_options = {"REGISTER"}

    directory: StringProperty(subtype="DIR_PATH", options={"SKIP_SAVE"})
    only_selected: BoolProperty(name="Only the Selected", default=False, options={"SKIP_SAVE"})

    @classmethod
    def poll(cls, context):
        return "giant_origin" in context.scene

    def invoke(self, context, event):
        source = context.scene.get("giant_source")
        if not self.directory and source and os.path.isdir(os.path.dirname(source)):
            return self.execute(context)
        context.window_manager.fileselect_add(self)
        return {"RUNNING_MODAL"}

    def execute(self, context):
        folder = bpy.path.abspath(self.directory) if self.directory else os.path.join(os.path.dirname(context.scene.get("giant_source", "")), "blockout_pieces")
        mode = context.mode
        if mode != "OBJECT":
            bpy.ops.object.mode_set(mode="OBJECT")
        try:
            pieces, files, notes = send_pieces(folder, context, self.only_selected)
        except Refused as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        finally:
            if mode == "EDIT_MESH":
                bpy.ops.object.mode_set(mode="EDIT")
        self.report({"WARNING"} if notes else {"INFO"}, "; ".join([f"{pieces} pieces in {files} files sent to {folder}", *notes]))
        return {"FINISHED"}


class GIANT_PT_blockout(bpy.types.Panel):
    bl_label = "Giant Blockout"
    bl_space_type = "VIEW_3D"
    bl_region_type = "UI"
    bl_category = "Giant"

    def draw(self, context):
        col = self.layout.column(align=True)
        col.operator(GIANT_OT_import_blockout.bl_idname, icon="IMPORT")
        col.operator(GIANT_OT_make_pieces.bl_idname, icon="MOD_BUILD")
        col.operator(GIANT_OT_set_replaces.bl_idname, icon="LINKED")
        col.operator(GIANT_OT_refresh_faces.bl_idname, icon="MESH_GRID")
        col = self.layout.column(align=True)
        col.operator(GIANT_OT_send_pieces.bl_idname, icon="EXPORT")
        col.operator(GIANT_OT_send_pieces.bl_idname, text="Send Only the Selected", icon="RESTRICT_SELECT_OFF").only_selected = True
        obj = context.active_object
        if obj is not None and obj.get("giant_replaces"):
            self.layout.label(text=f"Replaces {len(obj['giant_replaces'].split())} blocks")


CLASSES = (GIANT_OT_import_blockout, GIANT_OT_make_pieces, GIANT_OT_set_replaces, GIANT_OT_refresh_faces, GIANT_OT_send_pieces,
           GIANT_PT_blockout)


def register():
    for c in CLASSES:
        bpy.utils.register_class(c)


def unregister():
    for c in reversed(CLASSES):
        bpy.utils.unregister_class(c)
