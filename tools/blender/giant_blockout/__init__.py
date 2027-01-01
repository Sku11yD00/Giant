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
#            giant_source   the .glb opened last: pieces go to the folder blockout_pieces beside it (or giant_folder)
#            giant_blocks   the ids of every block opened, which the face attribute giant_block counts from 1: a
#                           mesh knows the blocks it was made of, also after they were joined (Ctrl+J)
#            giant_things   which object is which thing: a copy has all its original's properties, but this table
#                           still points at the original, whatever either is called, and after saving too
#            giant_uid      this scene, in giant_files.json beside the pieces: whose each file there is
#                           (objects and meshes have their scene's too: brought from another .blend, they are new)
#   object   giant_thing    its key in giant_things (another object there: this one is a copy)
#   block    giant_id       the engine's thing it is
#            giant_was, giant_at   its looks and place when opened (unchanged: not worked on, no piece)
#            giant_from     what the file said of it (the same again: nothing to do)
#            giant_copied   a piece was made of it
#   piece    giant_replaces the blocks it stands for, "12 15" (giant_just: these, not what its faces came from)
#            giant_files    the files it was sent as, so that it stays the same thing in the engine when renamed

import hashlib
import json
import math
import os
import re
import struct
import uuid

import bpy
import numpy
from bpy.props import BoolProperty, StringProperty
from bpy_extras.io_utils import ImportHelper
from mathutils import Matrix, Quaternion, Vector

BLOCKS = "Giant Blockout"  # the collections
PIECES = "Giant Pieces"
COLOUR = "Face Colour"  # the colour attribute
MANIFEST = "giant_pieces.json"
MADE_OF = "giant_block"  # the face attribute
FILES = "giant_files.json"
OF_ONE_THING = ("giant_thing", "giant_id", "giant_was", "giant_at", "giant_from", "giant_copied", "giant_files")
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


def whole_faces(points, normals, triangles, place_of):
    """The faces these triangles were cut from, as lists of corners: the engine gives each face corners of its
    own, so triangles that share two of them are of one face if it is flat or lit as if it were. (A cylinder's
    side is one strip of shared corners: there only triangles in one plane join.)"""
    across = {}
    flat = []
    for t, (a, b, c) in enumerate(triangles):
        across[a, b] = across[b, c] = across[c, a] = t
        n = (points[b] - points[a]).cross(points[c] - points[a])
        flat.append(n.normalized() if n.length > 1e-12 else None)

    def in_one_plane(t, o):
        # (By distance, not by angle: the panes of a wide flat cylinder turn by less than a tenth of a degree.)
        if flat[t] is None or flat[o] is None or flat[t].dot(flat[o]) < 0.999:
            return False
        out = [points[v] - points[triangles[t][0]] for v in triangles[o]]
        return all(abs(d.dot(flat[t])) < 1e-5 + 1e-6 * d.length for d in out)

    groups = Groups(len(triangles))
    for t, tri in enumerate(triangles):
        for k in range(3):
            o = across.get((tri[(k + 1) % 3], tri[k]))
            if o is None or o <= t:
                continue
            first = normals[tri[0]]
            lit_flat = all((first - normals[v]).length < 1e-6 for v in (*tri, *triangles[o]))
            # (A round side's panes meet where both ends of the edge are lit alike: only what crosses a pane joins.)
            crosses = (normals[tri[k]] - normals[tri[(k + 1) % 3]]).length > 1e-6
            if lit_flat or (crosses and in_one_plane(t, o)):
                groups.join(t, o)
    members = {}
    for t in range(len(triangles)):
        members.setdefault(groups.of(t), []).append(t)
    faces = []
    for group in members.values():
        loop = border([triangles[t] for t in group]) if len(group) > 1 else list(triangles[group[0]])
        # (An outline that touches itself stays triangles: Blender has no such faces.)
        if loop and len({place_of[v] for v in loop}) == len(loop):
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


def mesh_of(glb, index, scale, number):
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
    place_of = same_places(points)
    good = [(t, u) for t, u in zip(triangles, used) if len({place_of[v] for v in t}) == 3]
    triangles, used = [t for t, _ in good], [u for _, u in good]
    found = whole_faces(points, normals, triangles, place_of)
    faces = [loop for loop, _ in found]
    corners, where = joined_corners(faces, points, place_of)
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
    mesh.attributes.new(MADE_OF, "INT", "FACE").data.foreach_set("value", [number] * len(faces))
    mesh.validate()
    mesh.update()
    bake_colours(mesh)
    return mesh


def colour_sockets(material):
    """Where a material's nodes keep its colour: the grid's multiplier, or the shader's own."""
    if not material.use_nodes or material.node_tree is None:
        return []
    shader = next((n for n in material.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
    if shader is None:
        return []
    base = shader.inputs["Base Color"]
    if not base.is_linked:
        return [base]
    mix = base.links[0].from_node
    if mix.type == "MIX" and mix.data_type == "RGBA" and not mix.inputs[7].is_linked:
        return [mix.inputs[7], base]
    return []


def colour_of(material):
    if material is None:
        return (0.8, 0.8, 0.8, 1.0)
    shown = tuple(material.diffuse_color)
    sockets = colour_sockets(material)
    if not sockets:
        return shown
    inside = tuple(sockets[0].default_value)
    was = material.get("giant_colour")
    # (A blockout's colour changed in one of its two places: that one is meant.)
    return shown if was is not None and same(inside, was) else inside


def settle_colours(materials):
    """Blockout colours changed here, in Viewport Display or in the nodes: the same in both."""
    for m in materials:
        if m is None or m.get("giant_colour") is None or m.library is not None:
            continue
        colour = colour_of(m)
        if same(colour, m["giant_colour"]):
            continue
        m.diffuse_color = colour
        for socket in colour_sockets(m):
            socket.default_value = colour
        m["giant_colour"] = colour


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


def collection(context, name):
    scene = context.scene
    for c in scene.collection.children_recursive:
        if c.get("giant_collection") == name:
            switch_on(context.view_layer.layer_collection, c)
            return c
    c = bpy.data.collections.new(name)
    c["giant_collection"] = name
    scene.collection.children.link(c)
    return c


def switch_on(layer, wanted):
    """A collection whose checkbox is off in the Outliner has no objects to work on: on again."""
    if layer.collection == wanted:
        layer.exclude = layer.hide_viewport = wanted.hide_viewport = False
        return True
    return any([switch_on(c, wanted) for c in layer.children])


def what_it_is(obj):
    """A mark of an object's shape, grid, shading and colours."""
    h = hashlib.sha1()
    mesh = obj.data

    def add(of, name, kind, width=1):
        row = numpy.empty(len(of) * width, kind)
        of.foreach_get(name, row)
        h.update(row.tobytes())

    add(mesh.vertices, "co", numpy.float32, 3)
    add(mesh.loops, "vertex_index", numpy.int32)
    add(mesh.polygons, "loop_total", numpy.int32)
    add(mesh.polygons, "material_index", numpy.int32)
    add(mesh.polygons, "use_smooth", bool)
    add(mesh.edges, "use_edge_sharp", bool)
    if mesh.uv_layers.active is not None:
        add(mesh.uv_layers.active.data, "uv", numpy.float32, 2)
    for s in obj.material_slots:
        h.update((s.material.name if s.material else "").encode() + b"\0")
        h.update(struct.pack("<4f", *colour_of(s.material)))
    return h.hexdigest()


def where_it_is(obj):
    """Its place in the world, worked out here: Blender's own is not kept up for what a switched off collection holds."""
    at = obj.matrix_basis.copy()
    while obj.parent is not None:
        if obj.parent_type != "OBJECT":
            return obj.matrix_world.copy()
        if obj.parent.constraints:
            return obj.matrix_world.copy()
        at = obj.matrix_parent_inverse @ at
        obj = obj.parent
        at = obj.matrix_basis @ at
    return at


def flat_matrix(m):
    return [v for row in m for v in row]


def untouched(obj):
    if "giant_was" not in obj or obj.type != "MESH" or obj.modifiers or obj.constraints or obj.data.shape_keys is not None:
        return False
    at, was = flat_matrix(where_it_is(obj)), obj["giant_at"]
    # (Turns to a hundredth of a degree, places to a tenth of a millimetre or what far numbers can hold.)
    if any(abs(a - b) > 1e-4 + 1e-6 * abs(b) for a, b in zip(at, was)):
        return False
    return obj["giant_was"] == what_it_is(obj)


def scene_uid(scene):
    """This scene's own mark. A full copy of a scene gets another one: the files sent are the first one's."""
    me = scene.get("giant_uid")
    if me is not None:
        alike = [s for s in bpy.data.scenes if s.get("giant_uid") == me]
        if len(alike) == 1 or min(alike, key=lambda s: s.session_uid) == scene:
            return me
    new = scene["giant_uid"] = uuid.uuid4().hex
    for o in scene.objects:
        if me is not None and o.library is None and len(o.users_scene) == 1 and o.get("giant_uid") == me:
            o["giant_uid"] = new
            if "giant_files" in o:
                del o["giant_files"]
            if o.type == "MESH" and o.data.library is None and o.data.get("giant_uid") == me:
                o.data["giant_uid"] = new
    return new


def settle_copies(scene):
    """Every object that is a block or was sent is in the scene's table; a copy (Shift+D) of one is a thing of
    its own, with nothing of the original's but its shape and the blocks it was told to replace."""
    me = scene_uid(scene)
    if "giant_things" not in scene:
        scene["giant_things"] = {}
    things = scene["giant_things"]
    here = set(scene.objects)
    for key in [k for k in things.keys() if things[k] not in here]:
        del things[key]  # (deleted: a copy may take over)
    for o in scene.objects:
        if o.library is not None or ("giant_id" not in o and "giant_files" not in o):
            continue
        key = o.get("giant_thing")
        foreign = o.get("giant_uid", me) != me and len(o.users_scene) == 1
        o["giant_uid"] = me
        if foreign or (key is not None and key in things and things[key] != o):
            for name in OF_ONE_THING:
                if name in o:
                    del o[name]
            continue
        if key is None:
            key = o["giant_thing"] = uuid.uuid4().hex
        if key not in things:
            things[key] = o


def block_owners(scene):
    """For each block's id the object that is it (after settle_copies)."""
    return {o["giant_id"]: o for o in scene.objects if "giant_id" in o and o.type == "MESH"}


def made_of(mesh, scene, table):
    """The ids of the blocks a mesh's faces came from (the numbers on them are its own scene's)."""
    if mesh.get("giant_uid") != scene.get("giant_uid"):
        return []
    layer = mesh.attributes.get(MADE_OF)
    if layer is None or layer.domain != "FACE" or layer.data_type != "INT" or not len(layer.data):
        return []
    numbers = numpy.empty(len(layer.data), numpy.int32)
    layer.data.foreach_get("value", numbers)
    return [table[n - 1] for n in numpy.unique(numbers).tolist() if 0 < n <= len(table)]


def kept_list(holder, name):
    return json.loads(holder.get(name, "[]"))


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
        raise Refused("Not a Giant blockout (the editor's \"Export the blockout to Blender\" writes them). Other .glb files: File > Import > glTF 2.0")
    scene = context.scene
    first_time = "giant_origin" not in scene
    if first_time:
        hide_startup_cube(scene)
        scene["giant_origin"] = [float(v) for v in origin]
        scene.unit_settings.system = "METRIC"
        scene.unit_settings.length_unit = "METERS"
    scene["giant_source"] = os.path.abspath(path)
    # A second blockout in this scene stands where it stands in the engine, seen from the first one's zero.
    shift = [float(a) - b for a, b in zip(origin, scene["giant_origin"])]
    unit = 1.0 / metres(scene)
    settle_copies(scene)
    home = collection(context, BLOCKS)
    had = block_owners(scene)
    table = kept_list(scene, "giant_blocks")
    numbers = {key: i + 1 for i, key in enumerate(table)}
    joined = set()  # blocks that are part of another mesh now
    for o in scene.objects:
        if o.type == "MESH" and "giant_from" not in o:
            joined.update(made_of(o.data, scene, table))
        elif o.type == "MESH" and o.data.attributes.get(MADE_OF) is not None:
            others = [key for key in made_of(o.data, scene, table) if key != o["giant_id"]]
            joined.update(others)
    done = {"made": 0, "updated": 0, "kept": 0, "gone": 0, "same": 0}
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
        obj = had.get(key)
        said = what_it_says(glb, node, place)
        if obj is not None and obj.get("giant_from") == said:
            done["same"] += 1
            continue
        if (obj is None and key in joined) or (obj is not None and not untouched(obj)):
            done["kept"] += 1  # (worked on here: it stays as it is)
            continue
        if key not in numbers:
            table.append(key)
            numbers[key] = len(table)
        mesh = mesh_of(glb, node["mesh"], unit, numbers[key])
        mesh["giant_uid"] = scene["giant_uid"]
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
        if obj.parent is None:
            obj.matrix_basis = place
        else:
            obj.matrix_world = place
        obj["giant_id"] = key
        obj["giant_from"] = said
        for k in ("giant_block", "giant_model"):
            if k in extras:
                obj[k] = extras[k]
            elif k in obj:
                del obj[k]
        fresh.append(obj)
    context.view_layer.update()
    for obj in fresh:
        obj["giant_was"] = what_it_is(obj)
        obj["giant_at"] = flat_matrix(where_it_is(obj))
    scene["giant_blocks"] = json.dumps(table)
    settle_copies(scene)
    done["gone"] = sum(1 for key in had if key not in seen)
    show(context, fresh, first_time)
    return done


def what_it_says(glb, node, place):
    """A mark of all the file says of a thing."""
    h = hashlib.sha1(json.dumps([node.get("name"), node.get("extras"), flat_matrix(place)], sort_keys=True).encode())
    for p in glb.json["meshes"][node["mesh"]]["primitives"]:
        for index in [*p["attributes"].values(), *([p["indices"]] if "indices" in p else [])]:
            a = glb.json["accessors"][index]
            h.update(json.dumps([a.get("byteOffset", 0), a["componentType"], a["count"], a["type"]]).encode())
            h.update(glb.view(a["bufferView"]))
        if "material" in p:
            h.update(json.dumps(glb.json["materials"][p["material"]], sort_keys=True).encode())
    return h.hexdigest()


def hide_startup_cube(scene):
    """Blender's own starting cube, never touched, would go to the engine as a piece."""
    o = scene.objects.get("Cube")
    if o is not None and o.type == "MESH" and len(o.data.vertices) == 8 and not o.modifiers and o.name in bpy.context.view_layer.objects:
        if any(s.material is not None and s.material.name != "Material" for s in o.material_slots):
            return
        if same(o.dimensions, (2, 2, 2)) and same(o.location, (0, 0, 0)) and same(o.rotation_euler, (0, 0, 0)):
            o.hide_set(True)


def show(context, objects, colours):
    """Far enough to see it all, colours on."""
    far_out = max((o.matrix_world.translation.length + max(o.dimensions) for o in objects), default=0.0)
    for screen in bpy.data.screens:
        for area in screen.areas:
            for space in area.spaces:
                if space.type == "VIEW_3D":
                    space.clip_end = max(space.clip_end, far_out * 4)
                    if colours and space.shading.type == "SOLID":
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


def shape_of(place):
    """Turn, and what is left of it: scale, mirroring and shear, which go into the mesh."""
    turn = place.to_quaternion()
    bare = turn.to_matrix().inverted() @ place.to_3x3()
    return turn, bare, tuple(round(v, 5) + 0.0 for row in bare for v in row)


def find_pieces(context, only_selected, made):
    """What goes: every shown mesh, curve or text that is not an untouched block; linked copies and instances too.
    Returns [(source, holder, part, name, key, place)], notes. The same key is the same mesh; a `part` is what
    a holder of several is to call each. `made` gets the meshes that only instances have."""
    out, notes = [], []
    breakables, helpers, touched, parts = set(), set(), {}, {}
    graph = context.evaluated_depsgraph_get()
    for it in graph.object_instances:
        source = it.object.original
        holder = it.parent.original if it.is_instance and it.parent is not None else source
        if source.type not in {"MESH", "CURVE", "SURFACE", "FONT", "META"} or not it.show_self:
            continue
        if not holder.visible_get() or (only_selected and not holder.select_get()):
            continue
        # (What geometry nodes set down comes from sources that are often not rendered themselves.)
        if any(o.hide_render or o.display_type in {"WIRE", "BOUNDS"} for o in ((source,) if holder.type == "EMPTY" else (holder,))):
            helpers.add(holder.name)
            continue
        root = breakable_root(holder)
        if root is not None:
            breakables.add(root.name)
            continue
        if not it.is_instance:
            if source.name_full not in touched:
                # (Sent before and now as it was again: the engine is to hear of that.)
                touched[source.name_full] = "giant_files" in source or not untouched(source)
            if not touched[source.name_full]:
                continue
        name, part = (source.name, "") if holder is source else (f"{holder.name} {source.name}", source.name)
        # (A curve's or text's solid comes as an instance of itself; with modifiers it comes as both.)
        own = source.type != "MESH" and holder is source
        plain = own and not source.modifiers
        if not plain and it.is_instance and it.object.type == "MESH" and it.object.data is not None \
                and it.object.data.as_pointer() != pointer_of(source.evaluated_get(graph).data):
            # (Geometry nodes made it: no object has this mesh.)
            at = it.object.data.as_pointer()
            if at not in made:
                made[at] = it.object.data.copy()
            key = ("made", at)
            number = parts.setdefault(holder.name_full, {}).setdefault(at, len(parts[holder.name_full]))
            part, name = (f"made {number}", f"{holder.name} part") if number or not own else ("", source.name)
        elif source.type == "MESH" and not source.modifiers and all(s.link == "DATA" for s in source.material_slots):
            key = ("mesh", source.data.name_full)
        else:
            key = ("object", source.name_full)
        out.append((source, holder, part, name, key, it.matrix_world.copy()))
    solid, seen = {p[0].name_full for p in out if p[4][0] == "made"}, set()
    for p in [p for p in out if p[0].type != "MESH" and p[1] == p[0] and p[4][0] == "object"]:
        if p[0].name_full in solid or p[0].name_full in seen:
            out.remove(p)
        seen.add(p[0].name_full)
    if breakables:
        notes.append(f"{len(breakables)} breakable left out, such as {min(breakables)}: send those with Export Breakable .glb")
    if helpers:
        notes.append(f"{len(helpers)} helpers left out, such as {min(helpers)} (drawn as wires, or not rendered)")
    return out, notes


def pointer_of(data):
    return data.as_pointer() if data is not None else 0


def exporter_problem():
    try:
        bpy.ops.export_scene.gltf.get_rna_type()
    except (KeyError, AttributeError):
        return "Blender's glTF add-on is off: switch on Edit > Preferences > Add-ons > glTF 2.0 format"
    return None


def files_of(holder):
    return json.loads(holder.get("giant_files", "{}"))


def name_files(by_file, scene, others):
    """A file name for each group of equal pieces: the one it had before, else its object's name; never one that
    belongs to something else: a piece not sent this time, or (`others`) another .blend's."""
    holders = {}  # file -> [(object, part)]
    for o in scene.objects:
        if o.library is None:
            for part, word in files_of(o).items():
                holders.setdefault(word, []).append((o, part))
    words, taken = {}, {w.lower() for w in (*holders, *others)}
    group_of = {(p[1].name_full, p[2]): e for e, group in by_file.items() for p in group}
    for word, all_of in sorted(holders.items()):
        for o, part in all_of:
            entry = group_of.get((o.name_full, part))
            if entry is None and part == "" and o.type == "MESH" and not o.modifiers:
                # (Not sent now, but equal to one that is: a linked copy.)
                entry = (("mesh", o.data.name_full), shape_of(o.matrix_world)[2])
            if entry in by_file and entry not in words:
                # (Equal pieces share a file; one of them changed since leaves it to those that did not.)
                rest = [group_of.get((a.name_full, b)) for a, b in all_of]
                if entry in rest and rest.count(entry) < max(rest.count(e) for e in rest if e is not None):
                    continue
                words[entry] = word
                break
    for e in sorted(by_file, key=lambda e: by_file[e][0][3]):
        if e in words:
            continue
        word = free = file_word(by_file[e][0][3])
        n = 1
        while free.lower() in taken:
            n += 1
            free = f"{word}_{n}"
        taken.add(free.lower())
        words[e] = free
    return words


def blocks_replaced(source, holder, scene, owners, table):
    """The ids of the blocks a piece takes the place of: those it was told (Make Pieces, Set Blocks It Replaces),
    the one it is itself, and those joined into it. A copy of a block takes nobody's place."""
    ids = str(holder.get("giant_replaces", "")).split()
    if "giant_id" in holder:
        ids.append(holder["giant_id"])
    if not holder.get("giant_just"):
        if source.type == "MESH" and holder is source:
            for key in made_of(source.data, scene, table):
                owner = owners.get(key)
                if owner is None or (owner.get("giant_copied") and not owner.visible_get()):
                    ids.append(key)
    return [int(i) for i in dict.fromkeys(ids) if i.isdigit()]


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
    problem = exporter_problem()
    if problem:
        raise Refused(problem)
    try:
        os.makedirs(folder, exist_ok=True)
    except OSError as e:
        raise Refused(f"Cannot make {folder}: {e.strerror}") from e
    settle_copies(scene)
    settle_colours(bpy.data.materials)
    made = {}
    window, shown = context.window_manager, [(w, w.scene, w.view_layer) for w in context.window_manager.windows]
    # (Blender's exporter walks the whole scene for every file: each piece is alone in a scene of its own.)
    bench = bpy.data.scenes.new("Giant export")
    window.progress_begin(0, 100)
    try:
        return send_found(folder, context, only_selected, made, bench)
    finally:
        window.progress_end()
        for w, was, layer in shown:  # (the exporter leaves its window in the scene it was given)
            w.scene, w.view_layer = was, layer
        bpy.data.scenes.remove(bench)
        for mesh in made.values():
            bpy.data.meshes.remove(mesh)


def send_found(folder, context, only_selected, made, bench):
    scene = context.scene
    found, notes = find_pieces(context, only_selected, made)
    unit = metres(scene)
    owners, table = block_owners(scene), kept_list(scene, "giant_blocks")
    by_file = {}  # (key, scale and shear) -> the pieces drawing it
    flat = []
    for source, holder, part, name, key, place in found:
        turn, bare, shape = shape_of(place)
        if abs(bare.determinant()) < 1e-12:
            flat.append(name)
            continue
        by_file.setdefault((key, shape), []).append((source, holder, part, name, turn, place.translation * unit, bare))
    if flat:
        notes.append(f"{len(flat)} scaled to nothing left out, such as {flat[0]}")
    for group in by_file.values():
        group.sort(key=lambda p: p[3])
    me = scene["giant_uid"]
    whose = read_files(folder)
    words = name_files(by_file, scene, [w for w, who in whose.items() if who != me])
    options = exporter_options()
    graph = context.evaluated_depsgraph_get()
    pieces, files, no_block, many, remember = [], [], 0, [], {}
    # (All worked out before the first file: the exporter shows its own scene meanwhile, where nothing is visible.)
    stands_for = {p[1].name_full + "\n" + p[0].name_full: blocks_replaced(p[0], p[1], scene, owners, table) for g in by_file.values() for p in g}
    for count, e in enumerate(sorted(by_file, key=lambda e: by_file[e][0][3])):
        context.window_manager.progress_update(100 * count // len(by_file))
        source, bare = by_file[e][0][0], by_file[e][0][6]
        mesh = made[e[0][1]].copy() if e[0][0] == "made" else mesh_for(source, graph)
        written = write_piece(mesh, bare, unit, os.path.join(folder, words[e] + ".glb"), words[e], options, bench, context)
        if written is None:
            continue  # (nothing to see: no faces)
        files.append(words[e])
        if written > MOST_MATERIALS:
            many.append(words[e])
        for source, holder, part, name, turn, at, _ in by_file[e]:
            piece = {"name": name, "file": words[e] + ".glb", "position": [round(v, 6) for v in from_blender(at)],
                     "rotation": [round(v, 8) for v in turn_from_blender(turn)], "scale": [1.0, 1.0, 1.0]}
            ids = stands_for[holder.name_full + "\n" + source.name_full]
            if ids:
                piece["replaces"] = ids[0] if len(ids) == 1 else ids
            else:
                no_block += 1
            pieces.append(piece)
            remember.setdefault(holder.name_full, (holder, {}))[1][part] = words[e]
    for holder, parts in remember.values():
        if holder.library is None:
            # (A part hidden now is still that part; one geometry nodes no longer make is not.)
            kept = {part: word for part, word in files_of(holder).items() if part in bpy.data.objects}
            holder["giant_files"] = json.dumps({**kept, **parts})
    settle_copies(scene)
    # What was sent once and is no more in this file (hidden is not gone).
    there = {w for o in scene.objects for w in files_of(o).values()}
    mine = {w for w, who in whose.items() if who == me}
    gone = [w + ".glb" for w in sorted(mine - there)]
    if not pieces and not gone:
        raise Refused("; ".join(["No pieces to send: model over a block, or add a mesh (blocks not worked on stay in the engine as they are)", *notes]))
    if many:
        notes.append(f"{many[0]} has more than {MOST_MATERIALS} materials, the most Giant draws on one mesh")
    if no_block:
        notes.append(f"{no_block} take no block's place (Set Blocks It Replaces)")
    write_json(os.path.join(folder, FILES), {**whose, **{w: me for w in files}})
    write_json(os.path.join(folder, MANIFEST), {"giant_pieces": 1, "units": "metres", "up": "y", "origin": list(scene["giant_origin"]), "pieces": pieces, "gone": gone})
    return len(pieces), len(files), notes


def write_json(path, what):
    """Whole or not at all: the engine never reads half of it."""
    try:
        with open(path + ".new", "w", encoding="utf-8") as f:
            json.dump(what, f, indent=1)
        os.replace(path + ".new", path)
    except OSError as e:
        raise Refused(f"Cannot write {path}: {e.strerror}") from e


def read_files(folder):
    """Whose each file in the folder is: {name: a scene's giant_uid}."""
    try:
        with open(os.path.join(folder, FILES), encoding="utf-8") as f:
            read = json.load(f)
        return {str(w): str(who) for w, who in read.items()} if isinstance(read, dict) else {}
    except (OSError, ValueError):
        return {}


def mesh_for(source, graph):
    """A copy of what an object shows, modifiers applied."""
    mesh = bpy.data.meshes.new_from_object(source.evaluated_get(graph), preserve_all_data_layers=True, depsgraph=graph)
    for i, slot in enumerate(source.material_slots):
        if slot.link == "OBJECT" and i < len(mesh.materials):
            mesh.materials[i] = slot.material
    return mesh


def write_piece(mesh, bare, unit, path, word, options, bench, context):
    """A mesh (taken over) as a .glb at zero, its scale worked in. Returns how many materials it has (None: it has
    no faces)."""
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
            why = [line for line in str(e).splitlines() if line.strip() and not line.startswith("Location:")]
            raise Refused(f"Cannot write {path}: {why[-1] if why else 'no reason given'}") from e
        return len({p.material_index for p in mesh.polygons})
    finally:
        if obj is not None:
            bpy.data.objects.remove(obj)
        bpy.data.meshes.remove(mesh)


# ---- Buttons ----

def leave_mode(context):
    """Object Mode, where edits are in the mesh. Returns the mode to go back to."""
    obj = context.active_object
    mode = obj.mode if obj is not None else "OBJECT"
    if mode != "OBJECT":
        bpy.ops.object.mode_set(mode="OBJECT")
    return mode


def enter_mode(mode):
    if mode != "OBJECT":
        bpy.ops.object.mode_set(mode=mode)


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
        leave_mode(context)
        try:
            done = open_blockout(bpy.path.abspath(self.filepath), context)
        except Refused as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        said = [f"{done['made']} blocks opened"]
        if done["updated"]:
            said.append(f"{done['updated']} updated")
        if done["same"]:
            said.append(f"{done['same']} as they were")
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
        settle_copies(context.scene)
        home = collection(context, PIECES)
        blocks = [o for o in context.selected_objects if "giant_id" in o and o.type == "MESH"]
        for block in blocks:
            piece = block.copy()
            piece.data = block.data.copy()
            piece["giant_replaces"] = str(block["giant_id"])
            # (A block sent before as it was: the piece is that thing in the engine from now on.)
            if "giant_files" in block:
                del block["giant_files"]
            block["giant_copied"] = True
            for k in ("giant_thing", "giant_id", "giant_was", "giant_at", "giant_from", "giant_block", "giant_model", "giant_copied"):
                if k in piece:
                    del piece[k]
            home.objects.link(piece)
            piece.name = block.name + " piece"
            piece.select_set(True)
            context.view_layer.objects.active = piece
            block.select_set(False)
            block.hide_set(True)
        settle_copies(context.scene)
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
        piece["giant_just"] = True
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
        mode = leave_mode(context)
        seen, count = set(), 0
        for o in context.selected_objects:
            if o.type == "MESH" and o.data.library is None and o.data.name not in seen:
                seen.add(o.data.name)
                settle_colours([s.material for s in o.material_slots])
                count += retile(o.data, metres(context.scene))
                bake_colours(o.data, [s.material for s in o.material_slots])
        enter_mode(mode)
        self.report({"INFO"}, f"Grid laid again on {count} faces")
        return {"FINISHED"}


class GIANT_OT_send_pieces(bpy.types.Operator):
    bl_idname = "giant.send_pieces"
    bl_label = "Send Pieces to Giant"
    bl_description = "Write every piece (what you modelled or changed, as shown) beside the blockout; in Giant choose \"Bring back pieces made in Blender\". Blocks you left alone are not sent"
    bl_options = {"REGISTER", "UNDO"}

    directory: StringProperty(subtype="DIR_PATH", options={"SKIP_SAVE"})
    only_selected: BoolProperty(name="Only the Selected", default=False, options={"SKIP_SAVE"})

    @classmethod
    def poll(cls, context):
        return "giant_origin" in context.scene

    def invoke(self, context, event):
        if self.directory or self.folder(context):
            return self.execute(context)
        context.window_manager.fileselect_add(self)
        return {"RUNNING_MODAL"}

    @staticmethod
    def folder(context):
        """Where they went last if it was picked, else beside the blockout (None: neither is there)."""
        picked = context.scene.get("giant_folder")
        if picked and os.path.isdir(picked):
            return picked
        beside = os.path.dirname(context.scene.get("giant_source", ""))
        return os.path.join(beside, "blockout_pieces") if beside and os.path.isdir(beside) else None

    def execute(self, context):
        folder = bpy.path.abspath(self.directory) if self.directory else self.folder(context)
        if folder is None:
            self.report({"ERROR"}, "The blockout's folder is gone: pick one")
            return {"CANCELLED"}
        mode = leave_mode(context)
        try:
            pieces, files, notes = send_pieces(folder, context, self.only_selected)
        except Refused as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        finally:
            enter_mode(mode)
        if self.directory:
            context.scene["giant_folder"] = folder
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
