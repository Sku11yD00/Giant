"""Exports meshes of an Unreal project for Giant (foliage plan, piece 2), read-only: no asset is saved.

Run with the project's engine, headless:

  UnrealEditor-Cmd.exe <project>.uproject -run=pythonscript -script=<this file> -unattended -nosplash -nullrhi

What to export comes from the environment:

  GIANT_EXPORT_ASSETS   ';'-separated content paths: a mesh ("/Game/Pack/Meshes/SM_Tree"), a material, a
                        texture, or a folder ("/Game/Pack/"; every static mesh, material and texture under it)
  GIANT_EXPORT_OUT      folder to write (default <project>/Saved/giant_export/out)
  GIANT_EXPORT_TEXTURES "0" to leave textures out (default: the textures the meshes' materials name, as PNG)
  GIANT_EXPORT_LOD      level of detail to export (default 0)

It writes, per mesh, <name>.glb (metres, +Y up, as Giant reads glTF), every texture as <name>.png, and
export.json: per mesh its file, triangles, bounds and materials, each material with the textures and
numbers its instance sets (so the import can map base colour, normal and the packed maps by name).

A tree made of repeated parts (an Unreal Nanite assembly, as the Procedural Vegetation Editor makes:
the static mesh holds the wood alone, its Nanite settings the branch meshes and where each is placed)
also gets <name>.assembly: Giant's text file of parts and placements (docs/architecture.md "Plant
assemblies"), the wood placed once and each branch mesh a part per material. The branch meshes are
exported with it. GIANT_EXPORT_ASSEMBLY "0" leaves that out.

Each .glb's materials are named after the Unreal material and point at the exported PNGs beside it,
found by the parameter's name and by how the texture's own name ends (T_Rock_D, _N, _ORM ...), and made
into what glTF (and so Giant) reads, so nothing is left to set by hand:
  - normal maps have their green turned up (Unreal's point down; one the project itself flips is not turned);
  - roughness and metal: a map packed as occlusion, roughness, metal is used as it is; one packed in
    another order, or maps of one thing each (gloss turned to roughness), are written as one packed PNG;
  - an opacity map apart from the colour map becomes the colour map's alpha.
Files of the same name in different folders are told apart by a number, kept from one export into a
folder to the next. Textures of the engine itself
(flat normals and the like) are left out.

Assets bought on Fab stay on your machine: do not commit what this writes.
"""
import json
import os
import re
import struct
import time

import unreal


TEXTURE_CLASSES = ("Texture2D",)
MATERIAL_CLASSES = ("MaterialInstanceConstant", "Material")


def content_assets(spec):
    """The content paths asked for, folders opened: (meshes and whatever was named itself, materials,
    textures), the last two those found in folders."""
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    named, materials, textures = [], [], []
    for item in [s.strip() for s in spec.split(";") if s.strip()]:
        if item.endswith("/"):
            for a in reg.get_assets_by_path(item.rstrip("/"), recursive=True):
                kind = str(a.asset_class_path.asset_name)
                into = (named if kind == "StaticMesh" else materials if kind in MATERIAL_CLASSES else
                        textures if kind in TEXTURE_CLASSES else None)
                if into is not None:
                    into.append(str(a.package_name))
        else:
            named.append(item)
    return tuple(list(dict.fromkeys(paths)) for paths in (named, materials, textures))


class Names:
    """File names (no extension) for assets: each its own, whatever the case, however many share a name."""

    def __init__(self, before=None):
        self.of = dict(before or {})  # (an earlier export's into the same folder: they stay whose they were)
        self.taken = {stem.lower() for stem in self.of.values()}

    def get(self, key, name):
        if key not in self.of:
            stem, n = token(name), 1
            while stem.lower() in self.taken:
                n += 1
                stem = "%s_%d" % (token(name), n)
            self.taken.add(stem.lower())
            self.of[key] = stem
        return self.of[key]


def export_asset(obj, filename, options=None):
    task = unreal.AssetExportTask()
    task.object = obj
    task.filename = filename
    task.automated = True
    task.replace_identical = True
    task.prompt = False
    if options is not None:
        task.options = options
    ok = unreal.Exporter.run_asset_export_task(task)
    return bool(ok) and os.path.exists(filename)


def read_radiance(path):
    """A Radiance .hdr file as (width, height, rows of (r, g, b, e) bytes objects per row)."""
    with open(path, "rb") as f:
        data = f.read()
    at = data.index(b"\n\n") + 2
    end = data.index(b"\n", at)
    words = data[at:end].split()
    height, width = int(words[1]), int(words[3])
    at = end + 1
    rows = []
    for _ in range(height):
        if width < 8 or width > 32767 or data[at] != 2 or data[at + 1] != 2:
            raise ValueError("not a run-length Radiance file")
        at += 4
        channels = []
        for _c in range(4):
            out = bytearray()
            while len(out) < width:
                n = data[at]
                if n > 128:
                    out += bytes([data[at + 1]]) * (n - 128)
                    at += 2
                else:
                    out += data[at + 1:at + 1 + n]
                    at += 1 + n
            channels.append(bytes(out))
        rows.append(channels)
    return width, height, rows


def write_png(path, width, height, rows, alpha=False):
    """An 8-bit PNG of `rows` (bytes, top down, 3 a pixel, 4 with `alpha`)."""
    import zlib

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    raw = b"".join(b"\x00" + row for row in rows)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6 if alpha else 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 4)) + chunk(b"IEND", b""))


def read_png(path):
    """A PNG (8 or 16 bits a channel, grey or colour, not interlaced) as (width, height, [R, G, B, A]):
    each channel its bytes, rows top down; 16-bit ones as their high bytes. Raises ValueError for others."""
    import itertools
    import zlib

    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    at, packed, head = 8, [], None
    while at + 8 <= len(data):
        size, kind = struct.unpack_from(">I4s", data, at)
        if kind == b"IHDR":
            head = struct.unpack_from(">IIBBBBB", data, at + 8)
        elif kind == b"IDAT":
            packed.append(data[at + 8:at + 8 + size])
        at += 12 + size
    if head is None:
        raise ValueError("a PNG without a header")
    width, height, bits, color, _, _, interlaced = head
    count = {0: 1, 2: 3, 4: 2, 6: 4}.get(color)
    if bits not in (8, 16) or count is None or interlaced:
        raise ValueError("a PNG of a kind not read here (%d bits, colour type %d)" % (bits, color))
    raw = zlib.decompress(b"".join(packed))
    step = count * bits // 8
    wide = width * step
    if len(raw) < height * (wide + 1):
        raise ValueError("a PNG cut short")
    whole = bytearray()
    last = bytes(wide)
    for y in range(height):
        start = y * (wide + 1)
        how = raw[start]
        row = bytearray(raw[start + 1:start + 1 + wide])
        if how == 1:
            for c in range(step):
                row[c::step] = bytes(v & 255 for v in itertools.accumulate(row[c::step]))
        elif how == 2:
            row = bytearray((a + b) & 255 for a, b in zip(row, last))
        elif how == 3:
            for x in range(wide):
                row[x] = (row[x] + (((row[x - step] if x >= step else 0) + last[x]) >> 1)) & 255
        elif how == 4:
            for x in range(wide):
                a = row[x - step] if x >= step else 0
                b = last[x]
                c = last[x - step] if x >= step else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                row[x] = (row[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        elif how != 0:
            raise ValueError("a PNG with an unknown filter")
        whole += row
        last = row
    planes = [bytes(whole[c * bits // 8::step]) for c in range(count)]
    alpha = planes.pop() if count in (2, 4) else b"\xff" * (width * height)
    return width, height, (planes * 3 if len(planes) == 1 else planes) + [alpha]


def read_tga(path):
    """A TGA of 8, 24 or 32 bits, plain (what Unreal writes), as read_png. Raises ValueError for others."""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 18:
        raise ValueError("a TGA cut short")
    width, height, bits, how = struct.unpack_from("<HHBB", data, 12)
    if data[1] or (data[2], bits) not in ((2, 24), (2, 32), (3, 8)) or how & 0x10:
        raise ValueError("a TGA of a kind not read here (type %d, %d bits)" % (data[2], bits))
    count, start = bits // 8, 18 + data[0]
    body = data[start:start + width * height * count]
    if len(body) < width * height * count or not width or not height:
        raise ValueError("a TGA cut short")
    if not how & 0x20:  # (rows bottom up)
        wide = width * count
        body = b"".join(body[y * wide:(y + 1) * wide] for y in range(height - 1, -1, -1))
    if count == 1:
        return width, height, [body, body, body, b"\xff" * len(body)]
    return width, height, [body[2::count], body[1::count], body[0::count],
                           body[3::4] if count == 4 else b"\xff" * (width * height)]


def sized(plane, width, height, to_width, to_height):
    """One channel at another size (nearest)."""
    if (width, height) == (to_width, to_height):
        return plane
    columns = [x * width // to_width for x in range(to_width)]
    rows = {}
    out = []
    for y in range(to_height):
        at = y * height // to_height
        if at not in rows:
            line = plane[at * width:(at + 1) * width]
            rows = {at: bytes(line[x] for x in columns)}
        out.append(rows[at])
    return b"".join(out)


INVERTED = bytes(255 - v for v in range(256))


def write_planes(path, width, height, planes):
    """An 8-bit PNG of 3 or 4 channels (bytes each, rows top down)."""
    count = len(planes)
    whole = bytearray(width * height * count)
    for c, plane in enumerate(planes):
        whole[c::count] = plane
    wide = width * count
    write_png(path, width, height, [bytes(whole[y * wide:(y + 1) * wide]) for y in range(height)], count == 4)


def read_exr(path):
    """An OpenEXR file of scan lines, not compressed or zip (what Unreal writes): (width, height,
    {channel: list of floats, rows top down}). Raises ValueError for any other kind."""
    import itertools
    import zlib

    with open(path, "rb") as f:
        data = f.read()
    if struct.unpack_from("<I", data, 0)[0] != 20000630 or data[5] & 0x1A:
        raise ValueError("not a plain scan line OpenEXR file")
    at = 8
    head = {}
    while data[at] != 0:
        end = data.index(b"\0", at)
        name = data[at:end].decode("ascii")
        at = end + 1
        end = data.index(b"\0", at)
        at = end + 1
        size = struct.unpack_from("<i", data, at)[0]
        head[name] = data[at + 4:at + 4 + size]
        at += 4 + size
    at += 1
    compression = head["compression"][0]
    if compression not in (0, 2, 3):
        raise ValueError("OpenEXR compression %d is not read here" % compression)
    x0, y0, x1, y1 = struct.unpack("<4i", head["dataWindow"])
    width, height = x1 - x0 + 1, y1 - y0 + 1
    channels = []  # (name, bytes a value, struct letter), in the file's order
    c = head["channels"]
    i = 0
    while c[i] != 0:
        end = c.index(b"\0", i)
        kind, _linear, xs, ys = struct.unpack_from("<iB3xii", c, end + 1)
        if xs != 1 or ys != 1 or kind not in (0, 1, 2):
            raise ValueError("a channel sampled apart")
        channels.append((c[i:end].decode("ascii"), (4, 2, 4)[kind], ("I", "e", "f")[kind]))
        i = end + 17
    row_bytes = width * sum(n for _, n, _ in channels)
    per_chunk = 16 if compression == 3 else 1
    chunks = (height + per_chunk - 1) // per_chunk
    offsets = struct.unpack_from("<%dQ" % chunks, data, at)
    out = {name: [0.0] * (width * height) for name, _, _ in channels}
    for offset in offsets:
        y, size = struct.unpack_from("<ii", data, offset)
        raw = data[offset + 8:offset + 8 + size]
        lines = min(per_chunk, y1 - y + 1)
        if compression and size < lines * row_bytes:
            packed = zlib.decompress(raw)
            # (Zip's own filter undone: each byte a step from the last, then the halves woven.)
            summed = bytes(itertools.accumulate(packed, lambda a, b: (a + b - 128) & 255))
            half = (len(summed) + 1) // 2
            raw = bytearray(len(summed))
            raw[0::2] = summed[:half]
            raw[1::2] = summed[half:]
            raw = bytes(raw)
        p = 0
        for line in range(lines):
            row = (y - y0 + line) * width
            for name, n, letter in channels:
                out[name][row:row + width] = struct.unpack_from("<%d%s" % (width, letter), raw, p)
                p += width * n
    return width, height, out


def float_rows(width, height, red, green, blue):
    """Rows of 8-bit RGB from three lists of floats: 0 to 1 as they are, or -1 to 1 (a normal kept
    signed) moved to 0 to 1."""
    def finite(channel):  # (a pixel that is no number, or endless: 0)
        return [v if -1e30 < v < 1e30 else 0.0 for v in channel]

    red, green, blue = finite(red), finite(green), finite(blue)
    low = min(min(red), min(green), min(blue))
    scale, offset = (127.5, 127.5) if low < -0.01 else (255.0, 0.0)
    rows = []
    for y in range(height):
        row = bytearray(3 * width)
        for k, channel in enumerate((red, green, blue)):
            row[k::3] = bytes(min(255, max(0, int(v * scale + offset + 0.5))) for v in channel[y * width:(y + 1) * width])
        rows.append(bytes(row))
    return rows


def export_float_texture(texture, filename, note=None):
    """A texture the PNG exporter refuses (kept as floats: a normal or roughness map marked HDR): out as
    OpenEXR or Radiance .hdr, whichever Unreal has an exporter for, then written as an 8-bit PNG of
    its values as they are (no curve). `note`: a list that gets a line for each way that failed."""
    stem = os.path.splitext(filename)[0]
    for extension in (".exr", ".hdr"):
        between = stem + extension
        try:
            if not export_asset(texture, between):
                if note is not None:
                    note.append("no %s export" % extension)
                continue
            if extension == ".exr":
                width, height, found = read_exr(between)
                red = found.get("R") or found.get("Y")
                if red is None:
                    raise ValueError("no R or Y channel (%s)" % ",".join(sorted(found)))
                rows = float_rows(width, height, red, found.get("G", red), found.get("B", red))
            else:
                width, height, lines = read_radiance(between)
                tables = {}
                rows = []
                for r, g, b, e in lines:
                    row = bytearray(3 * width)
                    for x in range(width):
                        scale = tables.get(e[x])
                        if scale is None:
                            scale = tables[e[x]] = 255.0 * 2.0 ** (e[x] - 136) if e[x] else 0.0
                        row[3 * x] = min(255, int(r[x] * scale + 0.5))
                        row[3 * x + 1] = min(255, int(g[x] * scale + 0.5))
                        row[3 * x + 2] = min(255, int(b[x] * scale + 0.5))
                    rows.append(bytes(row))
            write_png(filename, width, height, rows)
            os.remove(between)
            return os.path.exists(filename)
        except Exception as e:  # (the file between is left beside, to be looked at)
            if note is not None:
                note.append("%s: %s" % (extension, e))
    return False


def gltf_options(lod):
    o = unreal.GLTFExportOptions()
    for key, value in [("export_uniform_scale", 0.01), ("export_vertex_colors", True),
                       ("bake_material_inputs", unreal.GLTFMaterialBakeMode.DISABLED),
                       ("default_level_of_detail", lod), ("export_preview_mesh", False),
                       ("use_mesh_quantization", False), ("export_unlit_materials", False)]:
        try:
            o.set_editor_property(key, value)
        except Exception:
            pass
    return o


def texture_name(texture, textures, names):
    """The file name a material's texture gets, noted to be written; None for the engine's own."""
    path = texture.get_path_name()
    if path.startswith("/Engine/"):
        return None
    file = names.get(path, texture.get_name())
    if path not in textures:
        # (Not the texture itself: a folder's hundreds would all stay in memory.)
        info = textures[path] = {"file": file, "srgb": False, "compression": ""}
        try:
            info["srgb"] = bool(texture.get_editor_property("srgb"))
            info["compression"] = str(texture.get_editor_property("compression_settings"))
            info["size"] = [texture.blueprint_get_size_x(), texture.blueprint_get_size_y()]
        except Exception:
            pass
    return file


def graph_textures(material):
    """The textures a material's own graph names: as Unreal says, else (nothing is compiled in a run
    without a window, and it then says none) the textures its package needs."""
    try:
        base = material.get_base_material()
    except Exception:
        base = material
    try:
        found = [t for t in unreal.MaterialEditingLibrary.get_used_textures(base) if isinstance(t, unreal.Texture2D)]
        if found:
            return found
    except Exception:
        pass
    found = []
    try:
        reg = unreal.AssetRegistryHelpers.get_asset_registry()
        needs = reg.get_dependencies(base.get_path_name().split(".")[0], unreal.AssetRegistryDependencyOptions())
        for package in needs or []:
            path = str(package)
            if path.startswith("/Engine/") or path.startswith("/Script/"):
                continue
            t = unreal.load_asset(path)
            if isinstance(t, unreal.Texture2D):
                found.append(t)
    except Exception:
        pass
    return found


def material_record(material, textures, names):
    """A material instance's parameters by name: what a pack's master material is fed."""
    rec = {"path": material.get_path_name() if material else None, "name": material.get_name() if material else None,
           "textures": {}, "scalars": {}, "vectors": {}, "srgb": {}}
    if material is None:
        return rec
    lib = unreal.MaterialEditingLibrary
    try:
        parent = material.get_editor_property("parent") if isinstance(material, unreal.MaterialInstance) else None
        rec["parent"] = parent.get_path_name() if parent else None
    except Exception:
        pass
    if isinstance(material, unreal.MaterialInstanceConstant):
        for name in lib.get_texture_parameter_names(material):
            try:
                t = lib.get_material_instance_texture_parameter_value(material, name)
            except Exception:
                t = None
            file = texture_name(t, textures, names) if t is not None else None
            if file:
                rec["textures"][str(name)] = file
                rec["srgb"][file] = textures[t.get_path_name()]["srgb"]
        for name in lib.get_scalar_parameter_names(material):
            try:
                rec["scalars"][str(name)] = float(lib.get_material_instance_scalar_parameter_value(material, name))
            except Exception:
                pass
        for name in lib.get_vector_parameter_names(material):
            try:
                c = lib.get_material_instance_vector_parameter_value(material, name)
                rec["vectors"][str(name)] = [c.r, c.g, c.b, c.a]
            except Exception:
                pass
    if not rec["textures"]:
        # A material itself, or an instance of one whose maps are set in its graph, not by parameters.
        for t in graph_textures(material):
            file = texture_name(t, textures, names)
            if file:
                rec["textures"][file] = file
                rec["srgb"][file] = textures[t.get_path_name()]["srgb"]
    try:
        rec["blend_mode"] = str(material.get_blend_mode())
    except Exception:
        pass
    try:
        rec["shading_model"] = str(material.get_base_material().get_editor_property("shading_model"))
    except Exception:
        pass
    try:
        # (An instance may override its parent's.)
        over = material.get_editor_property("base_property_overrides")
        if over.get_editor_property("override_shading_model"):
            rec["shading_model"] = str(over.get_editor_property("shading_model"))
    except Exception:
        pass
    for read in (lambda: material.is_two_sided(),
                 lambda: material.get_base_material().get_editor_property("two_sided")):
        try:
            rec["two_sided"] = bool(read())
            break
        except Exception:
            pass
    return rec


# --- Nanite assemblies ---

def assembly_text(mesh):
    """The mesh's Nanite assembly as Unreal writes it out (its fields are closed to Python), or ""."""
    try:
        data = mesh.get_editor_property("nanite_settings").get_editor_property("nanite_assembly_data")
        return str(data.export_text())
    except Exception:
        return ""


def numbers(text, keys, default):
    out = []
    for k in keys:
        m = re.search(r"\b%s=([-+0-9.eE]+)" % k, text or "")
        out.append(float(m.group(1)) if m else default)
    return out


def parse_assembly(text):
    """{"parts": [{"asset", "remap"}], "nodes": [{"part", "rotation" xyzw, "translation", "scale"}]} of
    an exported FNaniteAssemblyData: (Parts=((MeshObjectPath="..",MaterialRemap=(0,1)),..),
    Nodes=((PartIndex=0,Transform=(Rotation=(..),Translation=(..),Scale3D=(..)),BoneInfluences=..),..))."""
    cut = text.find("Nodes=(")
    head = text if cut < 0 else text[:cut]
    tail = "" if cut < 0 else text[cut:]
    parts = []
    for m in re.finditer(r'MeshObjectPath="?([^",)]*)"?(?:,MaterialRemap=\(([^)]*)\))?', head):
        remap = [int(v) for v in (m.group(2) or "").split(",") if v.strip().lstrip("-").isdigit()]
        parts.append({"asset": m.group(1).split(".")[0], "remap": remap})
    nodes = []
    # A node's text runs from its "PartIndex=" (or its "Transform=" when Unreal left the index out)
    # to the next node's.
    starts = [m.start() for m in re.finditer(r"\((?:PartIndex=\d+,)?Transform=\(", tail)]
    for i, start in enumerate(starts):
        t = tail[start:starts[i + 1] if i + 1 < len(starts) else len(tail)]
        index = re.match(r"\(PartIndex=(\d+)", t)
        def field(name):
            f = re.search(r"%s=\(([^)]*)\)" % name, t)
            return f.group(1) if f else ""
        r = field("Rotation")
        nodes.append({"part": int(index.group(1)) if index else 0,
                      "rotation": numbers(r, "XYZ", 0.0) + numbers(r, "W", 1.0),
                      "translation": numbers(field("Translation"), "XYZ", 0.0),
                      "scale": numbers(field("Scale3D"), "XYZ", 1.0)})
    return {"parts": parts, "nodes": nodes}


def giant_placement(node):
    """Unreal (centimetres, +Z up, left-handed) to Giant (metres, +Y up, as the glTF comes out): y and
    z change places, which mirrors, so a rotation's axis turns over."""
    x, y, z = node["translation"]
    qx, qy, qz, qw = node["rotation"]
    sx, sy, sz = node["scale"]
    return [x * 0.01, z * 0.01, y * 0.01], [-qx, -qz, -qy, qw], [sx, sz, sy]


def token(name):
    return re.sub(r"[^A-Za-z0-9_.-]", "_", name) or "none"


def material_name(record, index):
    """The name a mesh's glb material and the assembly's part lines share: the Unreal material's."""
    mats = record.get("glb_materials") or []
    return mats[index] if index < len(mats) else ""


def write_assembly(record, parsed, by_asset, out_dir, report):
    """<tree>.assembly from the tree's record, its parsed assembly and the exported part meshes."""
    lines = ["# %s: Unreal Nanite assembly, %d parts, %d placements (tools/unreal/export_meshes.py)"
             % (record["asset"], len(parsed["parts"]), len(parsed["nodes"])), "assembly 1"]
    tree_mats = record.get("glb_materials") or []
    if record.get("ok") and record.get("triangles", 0) > 0:
        for i, name in enumerate(tree_mats):
            lines.append("part wood%d %s %s" % (i, record["file"], name))
    part_lines = []  # per part: the names of the part lines made for it
    for p, part in enumerate(parsed["parts"]):
        rec = by_asset.get(part["asset"])
        names = []
        if rec is None or not rec.get("ok"):
            report["errors"].append("%s: part %s was not exported" % (record["asset"], part["asset"]))
        else:
            for k, name in enumerate(rec.get("glb_materials") or []):
                slot = rec["glb_slots"][k] if k < len(rec.get("glb_slots", [])) else k
                over = part["remap"][slot] if slot < len(part["remap"]) else -1
                mine = record["materials"][over].get("name") if 0 <= over < len(record["materials"]) else None
                its = rec["materials"][slot].get("name") if slot < len(rec["materials"]) else name
                if mine and mine != its:
                    report["errors"].append("%s: part %s material %s is drawn with %s in Unreal; kept its own"
                                            % (record["asset"], rec["file"], name, mine))
                n = "p%d_%d" % (p, k)
                lines.append("part %s %s %s" % (n, rec["file"], name))
                names.append(n)
        part_lines.append(names)
    for i in range(len(tree_mats) if record.get("ok") and record.get("triangles", 0) > 0 else 0):
        lines.append("place wood%d 0 0 0 0 0 0 1 1 1 1" % i)
    placed = 0
    for node in parsed["nodes"]:
        if not 0 <= node["part"] < len(part_lines):
            continue
        pos, rot, scale = giant_placement(node)
        text = " ".join("%.6g" % v for v in pos + rot + scale)
        for n in part_lines[node["part"]]:
            lines.append("place %s %s" % (n, text))
            placed += 1
    file = os.path.splitext(record["file"])[0] + ".assembly"
    with open(os.path.join(out_dir, file), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    record["assembly"] = {"file": file, "parts": len(parsed["parts"]), "nodes": len(parsed["nodes"]), "placements": placed}


# --- The glb's materials: named, with the exported textures beside the file ---

TINT_NAMES = ("color tint", "colour tint", "base color tint", "basecolor tint", "albedo tint", "tint", "tint color",
              "color", "colour", "base color", "basecolor", "albedo color")
INTENSITY_NAMES = ("color intensity", "colour intensity", "base color intensity", "albedo intensity", "brightness",
                   "color brightness", "base color brightness", "color multiplier", "colour multiplier", "base color multiplier",
                   "albedo multiplier", "color brghtness")


def base_tint(material):
    """The colour a pack's master material multiplies its base colour map by (a vector named as a tint,
    times a scalar named as its intensity), for glTF's baseColorFactor: None when the instance names
    neither. Kept within 0..1 (glTF's range): a tint brighter than that is left at 1."""
    vectors = {k.lower().replace("_", " "): v for k, v in material.get("vectors", {}).items()}
    scalars = numbers_by_name(material)
    tint = next((vectors[n] for n in TINT_NAMES if n in vectors), None)
    gain = next((scalars[n] for n in INTENSITY_NAMES if n in scalars), None)
    if tint is None and gain is None:
        return None
    rgb = list(tint[:3]) if tint is not None else [1.0, 1.0, 1.0]
    return [min(1.0, max(0.0, c * (gain if gain is not None else 1.0))) for c in rgb]


SSS_NAMES = ("sss color tint", "sss colour tint", "subsurface color", "subsurface colour", "sss color", "sss tint",
             "transmission color", "translucency color")
SSS_INTENSITY_NAMES = ("sss color intensity", "sss intensity", "subsurface intensity", "transmission intensity",
                       "subsurface multiplier", "sss multiplier", "subsurface strength", "sss strength")


def brightness(rgb):
    return 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]


def leaf_through(material, tint):
    """How much of the light on a leaf's far side comes through it, for a foliage material (Unreal's
    two-sided foliage or subsurface shading, or an instance that names a subsurface colour): the
    subsurface colour's brightness against the base tint's, as both multiply the same map. None for
    any other material; 0.35 (Giant's own leaves') when the instance names no subsurface colour."""
    vectors = {k.lower().replace("_", " "): v for k, v in material.get("vectors", {}).items()}
    scalars = numbers_by_name(material)
    model = str(material.get("shading_model", "")).upper()
    sss = next((vectors[n] for n in SSS_NAMES if n in vectors), None)
    # Leaves: Unreal's two-sided foliage shading; or a two-sided cut-out of plain subsurface shading
    # (not a subsurface profile: skin) or, where the shading model could not be read, one that names
    # a subsurface colour. Wax, ice and skin name such colours too and are none of these.
    card = bool(material.get("two_sided")) and "MASKED" in str(material.get("blend_mode", "")).upper()
    plain = "SUBSURFACE" in model and "PROFILE" not in model
    if not ("FOLIAGE" in model or (card and (plain or (not model and sss is not None)))):
        return None
    if sss is None:
        return 0.35
    gain = next((scalars[n] for n in SSS_INTENSITY_NAMES if n in scalars), 1.0)
    base = brightness(tint) if tint is not None else 1.0
    return min(1.0, max(0.05, brightness(sss[:3]) * gain / max(base, 0.05)))


# --- What a texture is to a material, by the parameter it is given to and by its own name ---

# A word (or a run of them) and what it says a map holds: c colour, n normal, r roughness, s smoothness, m metal,
# o occlusion, a opacity, - something not used here.
KIND_WORDS = {
    "basecolor": "c", "basecolour": "c", "albedo": "c", "diffuse": "c", "color": "c", "colour": "c", "diff": "c", "alb": "c",
    "normal": "n", "normals": "n", "nrm": "n", "nor": "n", "norm": "n", "normaldx": "n", "normalgl": "n",
    "roughness": "r", "rough": "r", "rgh": "r", "smoothness": "s", "glossiness": "s", "gloss": "s",
    "metallic": "m", "metalness": "m", "metal": "m",
    "ambientocclusion": "o", "occlusion": "o", "ao": "o", "occ": "o",
    "opacity": "a", "opacitymask": "a", "alpha": "a", "alphamask": "a", "transparency": "a",
    "height": "-", "displacement": "-", "specular": "-", "scolor": "-", "disp": "-", "spec": "-", "curvature": "-", "cavity": "-"}
# The short endings of a texture's name (T_Rock_BC); one letter alone counts only beside another map of the same name.
KIND_ENDS = {"bc": "c", "bco": "c", "col": "c", "dif": "c", "d": "c", "bo": "c", "c": "c", "n": "n", "nm": "n", "r": "r", "mt": "m", "met": "m"}
WEAK_ENDS = {"d", "c", "r", "bo", "metal", "rough", "color", "colour"}
PACKED_ANY_CASE = {"orm", "aorm", "rma", "mra", "mrao", "rmao", "ord", "ordp", "orh", "ormh", "dpr"}  # (no words of a language)
# Names (without their numbers) that say only "a map".
FILLER = {"map", "maps", "texture", "textures", "tex", "sampler", "param", "t", "tx", "main", "input"}
# Parameters over a second scale of the surface, or of something that is not its look: never its own maps.
NOT_THE_SURFACE = {"detail", "macro", "micro", "variation", "vari", "noise", "wind", "grunge", "emissive", "emission", "glow",
                   "transmission", "translucency", "translucent", "subsurface", "sss", "distance", "far", "flow", "lightmap", "id", "tint"}
# A second layer over the surface: used only where the surface has nothing else of the kind.
LAYERS = {"moss", "snow", "dust", "dirt", "puddle", "fall", "secondary", "second", "layer", "overlay", "decal", "blend", "wet",
          "tileable", "tiling", "edge", "top", "middle", "fuzz", "cap", "trim"}
NOISE_PIECE = re.compile(r"(?i)[0-9]+k?|lod[0-9]*|x[0-9]+|v[0-9]+|low|high|mid|raw|inst|ue[45]?|udim|vt|directx|opengl|dx|gl|png|tga")


def words(name):
    """A name's words, lower case: "BaseColor_Map2" gives base, color, map, 2."""
    return [w.lower() for w in re.findall(r"[A-Z]+(?![a-z])|[A-Z]?[a-z]+|[0-9]+", name)]


def packed_letters(piece):
    """What the letters of a packed map's ending hold ("ORM" -> "orm", "HRAO" -> "-ro", "ORDp" -> "or-"), or None."""
    low = piece.lower()
    capitals = sum(c.isupper() for c in piece)
    if low not in PACKED_ANY_CASE and (capitals < 2 or capitals < len(piece) - 1):
        return None  # (T_Robot_Arm, T_Farm)
    letters = low.replace("ao", "o").replace("dp", "d")
    if not re.fullmatch(r"[ormashde]{2,4}", letters):
        return None
    out = ""
    for c in letters:
        said = "o" if c == "a" and "o" not in letters else c if c in "orm" else "-"
        if said != "-" and said in out:
            return None
        out += said
    good = "r" in out and (("m" in out or "o" in out) or low == "dpr")
    return out if good else None


def word_run(name_words):
    """The run of words at the end of a list that say what a map holds: ("orm" and the like, how many words)."""
    out, at = "", len(name_words)
    while at > 0:
        for n in (3, 2, 1):  # ("ambient occlusion", "base color", "normal dx" are one)
            kind = KIND_WORDS.get("".join(name_words[at - n:at])) if at >= n else None
            if kind:
                break
        else:
            if name_words[at - 1] == "mask" and at > 1 and name_words[at - 2] in ("opacity", "alpha"):
                at -= 1
                continue
            break
        out, at = kind + out, at - n
    return out, len(name_words) - at


def run_holds(run, joined):
    """What a run of kinds means: one kind, or a packed map's red, green, blue and alpha."""
    if len(run) < 2 or run[0] in "cna":
        return run[:1]  # (a colour with something in its alpha is a colour)
    if joined in ("metallicroughness", "metalroughness", "metalnessroughness"):
        return "-rm"  # (glTF's own map, named so everywhere)
    if run == "ms":
        return "m--s"  # (Unity's: smoothness in alpha)
    return run[:4] if len(set(run.replace("-", ""))) == len(run.replace("-", "")) else ""


class MapName:
    """A texture's name taken apart: `stem` (what the maps of one surface share), `holds` (what it is by its
    ending, "" when that says nothing) and `weak` (an ending that may be part of the thing's own name)."""

    def __init__(self, name):
        pieces = [p for p in re.split(r"[^A-Za-z0-9]+", name) if p]
        sized = False
        while len(pieces) > 1 and NOISE_PIECE.fullmatch(pieces[-1]):
            sized = sized or pieces[-1][-1] in "kK"
            pieces.pop()
        if len(pieces) > 2 and len(pieces[-1]) == 1 and pieces[-1].lower() not in "rmn" and self.ending(pieces[:-1])[0]:
            pieces.pop()  # (T_Rock_BC_A: a variant of it)
        self.whole = "_".join(pieces).lower()
        self.words = [w for w in words(name) if not w.isdigit()]
        self.holds, self.weak, stem = self.ending(pieces)
        while len(stem) > 1 and NOISE_PIECE.fullmatch(stem[-1]):
            stem = stem[:-1]
        self.stem = "_".join(stem).lower()

    @staticmethod
    def ending(pieces):
        """(what it holds, weak, the pieces before)"""
        if not pieces:
            return "", False, pieces
        last, before = pieces[-1], pieces[:-1]
        low = last.lower().rstrip("0123456789") or last.lower()
        if len(before) >= 1 and [p.lower() for p in pieces[-3:]] == ["ao", "r", "m"]:
            return "orm", False, pieces[:-3]
        letters = packed_letters(last.rstrip("0123456789")) if before else None
        if letters:
            return letters, len(letters) < 3, before
        if before and low == "b" and re.fullmatch(r"(?i)[0-9]+k", before[-1]):
            return "c", False, before  # (Quixel's T_Rock_2K_B; after a name alone a B is a second one of it)
        if before and low == "o" and before[-1].lower() in ("b", "bc"):
            return "c", False, before[:-1]  # (Quixel's T_Rock_2K_BC-O: opacity in its alpha)
        run, count = "", 0
        spelled = [(w, i) for i, p in enumerate(pieces) for w in words(p) if not w.isdigit()]
        if low in KIND_WORDS:
            spelled = [(w, i) for w, i in spelled if i < len(pieces) - 1] + [(low, len(pieces) - 1)]
        run, count = word_run([w for w, _ in spelled])
        if run and count < len(spelled):
            holds = run_holds(run, "".join(w for w, _ in spelled[len(spelled) - count:]))
            left = spelled[:len(spelled) - count]
            first = spelled[len(spelled) - count][1]
            stem = pieces[:first]
            inside = "".join(w for w, i in left if i == first)  # ("RockNormal": Rock)
            weak = count == 1 and spelled[-1][0] in WEAK_ENDS
            return holds, weak, stem + ([inside] if inside else [])
        if before and low in KIND_ENDS:
            return KIND_ENDS[low], low in WEAK_ENDS, before
        return "", False, pieces


def stand_in_texture(name):
    """A pack's own flat stand-in (T_Default_Black, T_FlatNormal), given where a map is not used."""
    said = [w for w in name.words if w not in FILLER]
    return (bool({"default", "dummy", "placeholder", "blank"}.intersection(said)) or
            (bool(said) and said[-1] in ("black", "white", "grey", "gray", "flat")) or ("flat" in said and name.holds == "n"))


def read_parameter(parameter, blend):
    """(what it says its map holds, the words left over, its number)."""
    spelled = words(parameter)
    number = next((int(w) for w in spelled if w.isdigit()), 0)
    kept = [w for w in spelled if not w.isdigit() and w not in FILLER]
    pieces = [p for p in re.split(r"[^A-Za-z0-9]+", parameter) if p and p.lower() not in FILLER]
    for i, piece in enumerate(pieces):
        letters = packed_letters(piece)
        if letters and len(letters) > 2:
            return letters, [w for p in pieces[:i] + pieces[i + 1:] for w in words(p)], number
    if kept in ([], ["base"]):
        return "c" if spelled and not kept or kept else "", [], number  # ("Texture", "Base Map")
    if kept == ["mask"]:
        return "a" if "MASKED" in blend else "", [], number
    joined = "".join(kept)
    if joined in KIND_WORDS:
        return KIND_WORDS[joined], [], number
    run, count = word_run(kept)
    if not run:  # ("Albedo Bark", "Normal Strength Map")
        head = next((n for n in (3, 2, 1) if len(kept) > n and "".join(kept[:n]) in KIND_WORDS), 0)
        return (KIND_WORDS["".join(kept[:head])] if head else ""), kept[head:], number
    return run_holds(run, "".join(kept[len(kept) - count:])), kept[:len(kept) - count], number


def material_maps(material):
    """The material's own maps: {"c": texture, "n": texture, "a": texture, "r", "s", "m", "o": (texture, channel)}."""
    blend = str(material.get("blend_mode", ""))
    entries = []  # (parameter's words left over, texture, its name, what it holds, score)
    names = {t: MapName(t) for t in material.get("textures", {}).values()}
    stems = [n.stem for n in names.values()]
    unknown = []
    for parameter, texture in material.get("textures", {}).items():
        name = names[texture]
        if stand_in_texture(name):
            continue
        plain = parameter == texture  # (a material that is no instance names no parameters)
        beside = stems.count(name.stem) > 1
        by_name = name.holds if beside or not name.weak else ""
        if stems.count(name.whole) > (1 if name.stem == name.whole else 0):
            by_name = "c"  # (T_Rusty_Metal beside T_Rusty_Metal_N)
        if plain:
            if NOT_THE_SURFACE.intersection(name.words):
                continue
            by_parameter, left, number, score = "", [], 0, 0
        else:
            by_parameter, left, number = read_parameter(parameter, blend)
            said = set(words(parameter))
            if NOT_THE_SURFACE.intersection(said):
                continue
            score = -50 if LAYERS.intersection(said) else 0
        holds = by_parameter or by_name
        if by_parameter:
            score += (100 if not left else 60) - 2 * len(left) - min(number, 9)
            if len(name.holds) > 1 and by_parameter not in ("c", "n", "a"):
                holds = name.holds  # (the texture's own name says best how it is packed)
        elif by_name:
            score += 40
        else:
            unknown.append((texture, score))
            continue
        if score > 0 and holds:
            entries.append((left, texture, name, holds, score))
    out = {}
    colors = [e for e in entries if e[3] == "c"]
    base = max(colors, key=lambda e: e[4]) if colors else None
    if base:
        out["c"] = base[1]
    else:
        srgb = material.get("srgb", {})
        left = [t for t, score in unknown if srgb.get(t) and score >= 0]
        if len(left) == 1:
            out["c"] = left[0]
            base = ([], left[0], names[left[0]], "c", 0)

    def fits(entry):
        """An entry's score beside the colour map chosen: the same surface's own maps first, another's never."""
        left, _, name, _, score = entry
        if base is None:
            return score
        same = name.stem in (base[2].stem, base[2].whole)
        if left and base[0] and left != base[0] and not same:
            return -1
        return score + (30 if same else 0) + (30 if left == base[0] else 0)

    def best(good):
        found = [(fits(e), -i, e) for i, e in enumerate(entries) if good(e[3]) and e[1] != out.get("c")]
        found = max(found, default=None, key=lambda f: f[:2])
        return found[2] if found and found[0] > 0 else None

    for kind in "na":
        entry = best(lambda holds: holds == kind)
        if entry:
            out[kind] = entry[1]
    packed = best(lambda holds: len(holds) > 1)
    if packed:
        for channel, kind in enumerate(packed[3]):
            if kind != "-":
                out[kind] = (packed[1], channel)
    for kind in "rsmo":
        entry = best(lambda holds: holds == kind)
        if entry and kind not in out and not (kind == "s" and "r" in out):
            out[kind] = (entry[1], 0)
    return out


# A map of the light's colour through a leaf, by its parameter or (named by none) its own name; and what
# says it holds something else of it.
THROUGH_WORDS = {"subsurface", "sss", "translucency", "translucent", "transmission", "scolor"}
NOT_A_THROUGH_COLOR = {"mask", "amount", "power", "strength", "intensity", "weight", "scale", "opacity", "thickness", "roughness",
                       "profile", "normal", "noise", "detail"}


def through_map(material):
    """The texture a foliage material gives its subsurface colour, or None. A linear one is a strength, not a colour."""
    for parameter, texture in material.get("textures", {}).items():
        spelled, name = words(parameter), MapName(texture)
        said = set(spelled)
        if any(pair in (("s", "color"), ("s", "colour")) for pair in zip(spelled, spelled[1:])):
            said.add("scolor")  # (T_Plant_SColor; not a parameter LeavesColor)
        if (THROUGH_WORDS & said and not NOT_A_THROUGH_COLOR & said and material.get("srgb", {}).get(texture, True) and
                name.holds in ("", "c", "-") and not stand_in_texture(name)):
            return texture
    return None


def light_through(material, maps):
    """A leaf's glTF diffuse transmission: (factor, colour, texture), or None when the material says no colour of
    its own for it. Factor times colour is half of Unreal's subsurface colour: glTF parts the light between the two
    faces, Unreal adds the far side's to the near one's. A colour over 1 goes into the factor."""
    if leaf_through(material, base_tint(material)) is None:
        return None
    vectors = {k.lower().replace("_", " "): v for k, v in material.get("vectors", {}).items()}
    scalars = numbers_by_name(material)
    color = next((vectors[n] for n in SSS_NAMES if n in vectors), None)
    texture = maps.get("through")
    if color is None and texture is None:
        return None
    gain = next((scalars[n] for n in SSS_INTENSITY_NAMES if n in scalars), 1.0)
    rgb = [max(0.0, c * gain) for c in (color[:3] if color is not None else (1.0, 1.0, 1.0))]
    peak = min(2.0, max(1.0, *rgb))
    # (No map of its own: both colours multiply the leaf's colour map.)
    return 0.5 * peak, [round(min(1.0, c / peak), 4) for c in rgb], texture or maps.get("base") or maps.get("plain_base")


def surface_maps(material, names, made):
    """What a material's glTF maps are, as file names: {"base", "normal", "packed", "occlusion", "through"} (those
    it has; "through" is a leaf's subsurface colour), whether "packed" holds "roughness" and "metal", and "plain_base" (the colour map without the
    opacity put into it). Files to be put together from the project's textures are noted in `made`: file
    name -> channels, each (texture, channel 0-3, inverted, sRGB to be undone[, times]) or a constant; or, for
    a normal map, [texture, how much stronger its bumps are]."""
    found = material_maps(material)
    srgb = material.get("srgb", {})
    out = {}

    def make(name, channels):
        file = names.get("made " + json.dumps(channels), name)
        made[file] = channels
        return file

    base = found.get("c")
    if base:
        opacity = found.get("a")
        if opacity and any(k in str(material.get("blend_mode", "")) for k in ("MASKED", "TRANSLUCENT")):
            out["plain_base"] = base
            base = make(base + "_cut", [(base, 0, False, False), (base, 1, False, False), (base, 2, False, False),
                                        (opacity, 0, False, False)])
        out["base"] = base
    if "n" in found:
        out["normal"] = out["plain_normal"] = found["n"]
        gain = normal_gain(material)
        if gain != 1.0:
            out["normal"] = names.get("bumps %s %s" % (found["n"], gain), found["n"] + "_bumps")
            made[out["normal"]] = [found["n"], gain]
    occlusion = found.get("o")
    rough, metal = found.get("r") or found.get("s"), found.get("m")
    if leaf_through(material, base_tint(material)) is not None:
        # (A glossy map on a crown's leaves costs reflections for each of them, and shows as sparkle.)
        rough = metal = None
        occlusion = occlusion if occlusion and occlusion[1] == 0 else None
        through = through_map(material)
        if through:
            out["through"] = through
    if rough or metal:
        out["roughness"], out["metal"] = bool(rough), bool(metal)
        scalar = metal_scalar(material)
        source = (rough or metal)[0]
        gain = roughness_gain(material) if rough else 1.0
        out["roughness_factor"] = min(1.0, gain)
        direct = (gain <= 1.0 and rough == (source, 1) and "r" in found and metal in (None, (source, 2)) and not srgb.get(source) and
                  not (metal is None and scalar > 0))
        if direct:
            out["packed"] = source
            out["blue_is_other"] = metal is None
        else:
            def channel(which, inverted=False):
                return (which[0], which[1], inverted, bool(srgb.get(which[0])) and which[1] < 3) if which else 255
            mine = occlusion if occlusion and (occlusion[0] in (rough or metal, source) or occlusion[1] != 0) else None
            rough_channel = channel(rough, "r" not in found)
            if gain > 1.0:
                rough_channel += (gain,)
            out["packed"] = make(source + "_orm", [channel(mine), rough_channel, channel(metal)])
            if mine:
                out["occlusion"] = out["packed"]
    if occlusion and "occlusion" not in out:
        out["occlusion"] = occlusion[0] if occlusion[1] == 0 else make(occlusion[0] + "_ao", [(occlusion[0], occlusion[1], False, False)] * 3)
    return out


ROUGHNESS_GAINS = ("roughness intensity", "roughness multiplier", "roughness strength", "roughness multiply", "roughness scale",
                   "roughness brightness")


def numbers_by_name(material):
    """The material's scalars by their names in lower case, "_" as a space."""
    return {k.lower().replace("_", " "): v for k, v in material.get("scalars", {}).items()}


def roughness_gain(material):
    """What the pack multiplies its roughness map by: a scalar named so, or one named plainly "Roughness"
    that is over 1 (no roughness of its own can be; a stone pack's 3.35 over a dark map, 2026-12-25)."""
    scalars = numbers_by_name(material)
    gain = next((scalars[n] for n in ROUGHNESS_GAINS if n in scalars), None)
    if gain is None and scalars.get("roughness", 0.0) > 1.0:
        gain = scalars["roughness"]
    return round(min(16.0, max(0.0, gain)), 4) if gain is not None else 1.0


def normal_gain(material):
    """What the pack's bumps are made stronger or weaker by: Unreal's "flatten normal" (a scalar named
    flatness: 0 as they are, 1 flat, below 0 stronger), or an intensity over 1. An intensity up to 1 is left
    alone: packs mean opposite things by it."""
    scalars = numbers_by_name(material)
    for name in ("normal flatness", "flatness", "flatness (s)", "flatten normal"):
        if -2.0 <= scalars.get(name, 9.0) <= 1.0:
            return round(1.0 - scalars[name], 4)
    for name in ("normal intensity", "normal strength", "normal scale", "nrmintensity", "nrm intensity", "bump intensity"):
        if 1.0 < scalars.get(name, 0.0) <= 4.0:
            return round(scalars[name], 4)
    return 1.0


def metal_scalar(material):
    scalars = numbers_by_name(material)
    return min(1.0, max(0.0, scalars.get("metalness", scalars.get("metallic", 0.0))))


def name_glb_materials(path, record, out_dir):
    """Rewrites the glb's JSON: each material named after its Unreal material, with its maps
    (src["maps"], of surface_maps) as PNG files beside the glb, those that were written. Sets record["glb_materials"] (names by glb
    material) and record["glb_slots"] (the mesh's material slot of each)."""
    with open(path, "rb") as f:
        data = f.read()
    magic, version, _ = struct.unpack_from("<III", data, 0)
    length, kind = struct.unpack_from("<II", data, 12)
    if magic != 0x46546C67 or kind != 0x4E4F534A:
        return False
    doc = json.loads(data[20:20 + length].decode("utf-8"))
    rest = data[20 + length:]
    slots = record.get("section_slots") or []
    count = len(doc.get("materials", []))
    # A section with no triangles has no material in the glb: when the counts differ, the glb's are
    # taken as the mesh's first slots (noted in the record).
    if len(slots) != count:
        record["material_guess"] = True
        slots = list(range(count))
    images, textures, names = [], [], []
    own = Names()  # (two materials of one name on a mesh are two)

    def texture(name):
        if not name:
            return None
        uri = name + ".png"
        if uri not in images:
            images.append(uri)
            textures.append({"source": len(images) - 1, "sampler": 0})
        return {"index": images.index(uri)}

    for i, m in enumerate(doc.get("materials", [])):
        slot = slots[i]
        src = record["materials"][slot] if slot < len(record["materials"]) else {}
        name = own.get(i, src.get("name") or "material%d" % i)
        names.append(name)
        m["name"] = name
        pbr = m.setdefault("pbrMetallicRoughness", {})
        scalars = {k.lower(): v for k, v in src.get("scalars", {}).items()}
        rough = scalars.get("roughness")  # (not "roughness amount": that scales a map, and alone made leaves glossy)
        if rough is None and "glossiness" in scalars:
            rough = 1.0 - scalars["glossiness"]
        pbr["roughnessFactor"] = min(1.0, max(0.05, rough if rough is not None else 0.8))
        pbr["metallicFactor"] = metal_scalar(src)
        maps = {k: v for k, v in src.get("maps", {}).items()
                if not isinstance(v, str) or os.path.exists(os.path.join(out_dir, v + ".png"))}
        t = texture(maps.get("base") or maps.get("plain_base"))
        if t:
            pbr["baseColorTexture"] = t
        tint = base_tint(src)
        if tint is not None:
            pbr["baseColorFactor"] = tint + [1.0]
        t = texture(maps.get("normal") or maps.get("plain_normal"))
        if t:
            m["normalTexture"] = t
        t = texture(maps.get("occlusion"))
        if t:
            m["occlusionTexture"] = t
        through = leaf_through(src, tint)
        t = texture(maps.get("packed"))
        if t:
            pbr["metallicRoughnessTexture"] = t
            if maps.get("roughness"):
                pbr["roughnessFactor"] = maps["roughness_factor"]
            if maps.get("metal"):
                pbr["metallicFactor"] = 1.0
            elif maps.get("blue_is_other"):
                pbr["metallicFactor"] = 0.0
        blend = src.get("blend_mode", "")
        if "MASKED" in blend:
            m["alphaMode"] = "MASK"
            m["alphaCutoff"] = scalars.get("opacity mask clip value", 0.333)
        elif "TRANSLUCENT" in blend:
            m["alphaMode"] = "BLEND"
        if src.get("two_sided"):
            m["doubleSided"] = True
        if through is not None:
            # (Giant's own keys, flat: its glTF reader lights such a material as leaves.)
            extras = m.get("extras") if isinstance(m.get("extras"), dict) else {}
            extras.update({"giant_leaves": True, "giant_through": round(through, 4)})
            m["extras"] = extras
        light = light_through(src, maps)
        if light:
            said = {"diffuseTransmissionFactor": light[0], "diffuseTransmissionColorFactor": light[1]}
            t = texture(light[2])
            if t:
                said["diffuseTransmissionColorTexture"] = t
            m.setdefault("extensions", {})["KHR_materials_diffuse_transmission"] = said
            if "KHR_materials_diffuse_transmission" not in doc.setdefault("extensionsUsed", []):
                doc["extensionsUsed"].append("KHR_materials_diffuse_transmission")
    if images:
        doc["images"] = [{"uri": u} for u in images]
        doc["textures"] = textures
        doc["samplers"] = [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]
    record["glb_materials"] = names
    record["glb_slots"] = slots
    text = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as f:
        f.write(struct.pack("<III", magic, version, 12 + 8 + len(text) + len(rest)))
        f.write(struct.pack("<II", len(text), kind))
        f.write(text)
        f.write(rest)
    return True


def section_slots(mesh, lod):
    """The material slot of each of the mesh's sections, or [] when Unreal will not say."""
    try:
        sub = unreal.get_editor_subsystem(unreal.StaticMeshEditorSubsystem)
        n = mesh.get_num_sections(lod)
        return [int(sub.get_lod_material_slot(mesh, lod, s)) for s in range(n)]
    except Exception:
        return []


LINEAR = bytes(int((v / 255.0 / 12.92 if v <= 10 else ((v / 255.0 + 0.055) / 1.055) ** 2.4) * 255.0 + 0.5) for v in range(256))


def tga_planes(texture, stem, out_dir):
    """A texture's channels (as read_png) by a TGA export, quick to take apart; None where that does not work."""
    tga = os.path.join(out_dir, stem + ".giant.tga")
    try:
        return read_tga(tga) if export_asset(texture, tga) else None
    except Exception:
        return None
    finally:
        if os.path.exists(tga):
            os.remove(tga)


def green_down(texture, is_normal, compression):
    """Whether a texture is a normal map whose green points down, as Unreal's do: not one the project
    has Unreal flip itself (made for green up)."""
    if not is_normal and "NORMALMAP" not in compression.upper():
        return False
    try:
        return not texture.get_editor_property("flip_green_channel")
    except Exception:
        return True


def write_textures(textures, normals, made, out_dir, report, save):
    """Every texture as <name>.png, normal maps turned green up, then the packed maps in `made`."""
    paths, floats = {}, set()
    for count, (path, info) in enumerate(sorted(textures.items())):
        stem = info["file"]
        paths[stem] = path
        target = os.path.join(out_dir, stem + ".png")
        if os.path.exists(target):
            os.remove(target)  # (an earlier export's: never taken for this one's)
        rec = dict(info, asset=path, file=stem + ".png", ok=False, from_floats=False)
        tried = []
        texture = unreal.load_asset(path)
        try:
            turn = green_down(texture, stem in normals, info["compression"])
            planes = tga_planes(texture, stem, out_dir) if turn else None
            if planes is None:
                try:
                    rec["ok"] = export_asset(texture, target)
                except Exception as e:
                    report["errors"].append("%s: %s" % (path, e))
                if not rec["ok"]:
                    rec["ok"] = rec["from_floats"] = export_float_texture(texture, target, tried)
                if turn and rec["ok"]:
                    planes = read_png(target)
            if planes is not None:
                width, height, planes = planes
                write_planes(target, width, height, [planes[0], planes[1].translate(INVERTED), planes[2]])
                rec["ok"] = rec["green_turned_up"] = True
        except Exception as e:
            report["errors"].append("%s: %s%s" % (path, "its green was left pointing down: " if rec["ok"] else "", e))
        if not rec["ok"]:
            report["errors"].append("%s: Unreal did not export it" % path)
        if rec["from_floats"]:
            floats.add(stem)
        if tried:
            rec["float_notes"] = tried
        report["textures"].append(rec)
        save()
        if count % 32 == 31:
            texture = None
            try:
                unreal.SystemLibrary.collect_garbage()
            except Exception:
                pass
    report["made"] = []
    good = {r["file"] for r in report["textures"] if r["ok"]}
    last = {}  # (the textures read last: maps made of the same ones follow each other)

    def planes_of(stem):
        if stem not in last:
            if stem + ".png" not in good:
                raise ValueError("%s was not exported" % stem)
            while len(last) > 2:
                last.pop(next(iter(last)))
            last[stem] = ((None if stem in floats else tga_planes(unreal.load_asset(paths[stem]), stem, out_dir)) or
                          read_png(os.path.join(out_dir, stem + ".png")))
        return last[stem]

    for stem, channels in sorted(made.items()):
        target = os.path.join(out_dir, stem + ".png")
        if os.path.exists(target):
            os.remove(target)
        bumps = isinstance(channels[0], str)
        rec = {"file": stem + ".png", "of": [channels[0]] if bumps else sorted({c[0] for c in channels if isinstance(c, tuple)}), "ok": False}
        try:
            if bumps:
                if channels[0] + ".png" not in good:
                    raise ValueError("%s was not exported" % channels[0])
                # (From the file written: its green is up by now. Blue is worked out from the two by who reads it.)
                width, height, planes = read_png(os.path.join(out_dir, channels[0] + ".png"))
                steeper = bytes(min(255, max(0, int(127.5 + (v - 127.5) * channels[1] + 0.5))) for v in range(256))
                write_planes(target, width, height, [planes[0].translate(steeper), planes[1].translate(steeper), planes[2]])
                rec["ok"] = True
                report["made"].append(rec)
                save()
                continue
            read = {name: planes_of(name) for name in rec["of"]}
            width, height = max(r[0] for r in read.values()), max(r[1] for r in read.values())
            planes = []
            for at, c in enumerate(channels):
                if not isinstance(c, tuple):
                    planes.append(bytes([c]) * (width * height))
                    continue
                w, h, source = read[c[0]]
                plane = source[c[1]]
                if at == 3 and plane.count(plane[0]) == len(plane):
                    # (An opacity map of one value is one the material does not use: the colour's own alpha.)
                    w, h, source = read[channels[0][0]]
                    plane = source[3]
                plane = sized(plane, w, h, width, height)
                plane = plane.translate(LINEAR) if c[3] else plane
                plane = plane.translate(INVERTED) if c[2] else plane
                planes.append(plane.translate(bytes(min(255, int(v * c[4] + 0.5)) for v in range(256))) if len(c) > 4 else plane)
            write_planes(target, width, height, planes)
            rec["ok"] = True
        except Exception as e:
            report["errors"].append("%s: could not be put together from %s: %s" % (stem, ", ".join(rec["of"]), e))
        report["made"].append(rec)
        save()


def main():
    spec = os.environ.get("GIANT_EXPORT_ASSETS", "")
    out_dir = os.environ.get("GIANT_EXPORT_OUT") or os.path.join(unreal.Paths.project_saved_dir(), "giant_export", "out")
    lod = int(os.environ.get("GIANT_EXPORT_LOD", "0"))
    with_textures = os.environ.get("GIANT_EXPORT_TEXTURES", "1") != "0"
    os.makedirs(out_dir, exist_ok=True)
    report = {"engine": str(unreal.SystemLibrary.get_engine_version()), "meshes": [], "textures": [], "errors": []}

    record_path = os.path.join(out_dir, "export.json")
    try:
        with open(record_path, encoding="utf-8") as f:
            before = json.load(f).get("names", {})
    except (OSError, ValueError, AttributeError):
        before = {}
    files, mesh_files = Names(before.get("textures")), Names(before.get("meshes"))
    report["names"] = {"textures": files.of, "meshes": mesh_files.of}
    saved = [0.0]

    def save(now=False):
        # (Now and then, for whoever watches a long export: each time would cost more than the export.)
        if now or time.time() - saved[0] > 5.0:
            with open(record_path, "w", encoding="utf-8") as f:
                f.write(json.dumps(report, indent=1 if now else None))
            saved[0] = time.time()

    with_assembly = os.environ.get("GIANT_EXPORT_ASSEMBLY", "1") != "0"
    textures = {}  # by asset path: every texture to write
    made = {}  # packed maps put together from textures (surface_maps)
    queue, folder_materials, folder_textures = content_assets(spec)
    surfaces = {}  # by asset path: materials asked for themselves or found in a folder
    assemblies = []  # (record, parsed) of the meshes that are assemblies: written once their parts are out
    by_asset = {}
    at = 0
    while at < len(queue):
        path = queue[at]
        at += 1
        started = time.time()
        mesh = unreal.load_asset(path)
        if isinstance(mesh, unreal.Texture2D):
            texture_name(mesh, textures, files)
            continue
        if isinstance(mesh, unreal.MaterialInterface):
            surfaces[path] = mesh
            continue
        if mesh is None or not isinstance(mesh, unreal.StaticMesh):
            report["errors"].append("%s: not a static mesh, material or texture (or it did not load)" % path)
            save()
            continue
        name = mesh_files.get(path, mesh.get_name())
        record = {"asset": path, "file": name + ".glb", "materials": []}
        try:
            record["triangles"] = mesh.get_num_triangles(lod)
            b = mesh.get_bounds()
            # Unreal: centimetres, +Z up. Giant: metres, +Y up (as the glTF comes out).
            record["extent_m"] = [b.box_extent.x * 0.01, b.box_extent.z * 0.01, b.box_extent.y * 0.01]
            record["nanite"] = bool(mesh.get_editor_property("nanite_settings").enabled)
            for slot in mesh.static_materials:
                m = material_record(slot.material_interface, textures, files)
                m["slot"] = str(slot.material_slot_name)
                record["materials"].append(m)
        except Exception as e:
            report["errors"].append("%s: %s" % (path, e))
        ok = False
        try:
            ok = export_asset(mesh, os.path.join(out_dir, record["file"]), gltf_options(lod))
        except Exception as e:
            report["errors"].append("%s: export failed: %s" % (path, e))
        record["ok"] = ok
        record["section_slots"] = section_slots(mesh, lod)
        by_asset[path] = record
        if with_assembly:
            parsed = parse_assembly(assembly_text(mesh))
            if parsed["nodes"]:
                assemblies.append((record, parsed))
                for part in parsed["parts"]:
                    if part["asset"] and part["asset"] not in queue:
                        queue.append(part["asset"])
        record["bytes"] = os.path.getsize(os.path.join(out_dir, record["file"])) if ok else 0
        record["seconds"] = round(time.time() - started, 2)
        report["meshes"].append(record)
        unreal.log("giant export: %s ok=%s %.1fs" % (path, ok, record["seconds"]))
        save()
    # Materials and textures of a folder that no mesh of it names, too.
    for path in folder_materials:
        material = unreal.load_asset(path)
        if isinstance(material, unreal.MaterialInterface):
            surfaces.setdefault(path, material)
    report["materials"] = []
    for record in report["meshes"]:
        for m in record["materials"]:
            m["maps"] = surface_maps(m, files, made)
    for path, material in sorted(surfaces.items()):
        try:
            rec = material_record(material, textures, files)
            rec["maps"] = surface_maps(rec, files, made)
            report["materials"].append(rec)
        except Exception as e:
            report["errors"].append("%s: %s" % (path, e))
    if with_textures:
        for path in folder_textures:
            texture = unreal.load_asset(path)
            if isinstance(texture, unreal.Texture2D):
                texture_name(texture, textures, files)
        save()
        normals = {m["maps"]["plain_normal"] for r in report["meshes"] + [report] for m in r["materials"] if "plain_normal" in m["maps"]}
        write_textures(textures, normals, made, out_dir, report, save)
    # The glbs' materials last: they point only at files that were written.
    for record in report["meshes"]:
        if record["ok"]:
            try:
                name_glb_materials(os.path.join(out_dir, record["file"]), record, out_dir)
            except Exception as e:
                report["errors"].append("%s: naming the glb's materials failed: %s" % (record["asset"], e))
    for record, parsed in assemblies:
        try:
            write_assembly(record, parsed, by_asset, out_dir, report)
        except Exception as e:
            report["errors"].append("%s: writing the assembly failed: %s" % (record["asset"], e))
    report["done"] = True
    save(True)


main()
