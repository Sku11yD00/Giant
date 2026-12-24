"""Exports meshes of an Unreal project for Giant (foliage plan, piece 2), read-only: no asset is saved.

Run with the project's engine, headless:

  UnrealEditor-Cmd.exe <project>.uproject -run=pythonscript -script=<this file> -unattended -nosplash -nullrhi

What to export comes from the environment:

  GIANT_EXPORT_ASSETS   ';'-separated content paths: a mesh ("/Game/Pack/Meshes/SM_Tree") or a folder
                        ("/Game/Pack/Meshes/"; every static mesh under it)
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

Each .glb's materials are named after the Unreal material and point at the exported PNGs beside it
(base colour, normal, occlusion by the parameter's name). Unreal's normal maps have green pointing
down where glTF's point up; they are written as they are (flip green on import where it shows).

Assets bought on Fab stay on your machine: do not commit what this writes.
"""
import json
import os
import re
import struct
import time

import unreal


def content_assets(spec):
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    out = []
    for item in [s.strip() for s in spec.split(";") if s.strip()]:
        if item.endswith("/"):
            for a in reg.get_assets_by_path(item.rstrip("/"), recursive=True):
                if str(a.asset_class_path.asset_name) == "StaticMesh":
                    out.append(str(a.package_name))
        else:
            out.append(item)
    seen = set()
    return [p for p in out if not (p in seen or seen.add(p))]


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


def write_png(path, width, height, rows):
    import struct
    import zlib

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    raw = b"".join(b"\x00" + row for row in rows)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def read_exr(path):
    """An OpenEXR file of scan lines, not compressed or zip (what Unreal writes): (width, height,
    {channel: list of floats, rows top down}). Raises ValueError for any other kind."""
    import itertools
    import struct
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


def material_record(material, textures):
    """A material instance's parameters by name: what a pack's master material is fed."""
    rec = {"path": material.get_path_name() if material else None, "name": material.get_name() if material else None,
           "textures": {}, "scalars": {}, "vectors": {}}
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
            if t is not None:
                rec["textures"][str(name)] = t.get_name()
                textures[t.get_path_name()] = t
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
    else:
        try:
            for t in lib.get_used_textures(material):
                rec["textures"][t.get_name()] = t.get_name()
                textures[t.get_path_name()] = t
        except Exception:
            pass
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
                if mine and mine != name:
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

BASE_NAMES = ("albedo", "basecolor", "base color", "base_color", "diffuse", "color", "colour")
NORMAL_NAMES = ("normal",)
OCCLUSION_NAMES = ("ao", "occlusion", "ambient occlusion")


def pick_texture(material, names):
    found = {k.lower(): v for k, v in material.get("textures", {}).items()}
    for n in names:
        if n in found:
            return found[n]
    return None


TINT_NAMES = ("color tint", "colour tint", "base color tint", "basecolor tint", "albedo tint", "tint", "tint color",
              "color", "colour", "base color", "basecolor", "albedo color")
INTENSITY_NAMES = ("color intensity", "colour intensity", "base color intensity", "albedo intensity", "brightness")


def base_tint(material):
    """The colour a pack's master material multiplies its base colour map by (a vector named as a tint,
    times a scalar named as its intensity), for glTF's baseColorFactor: None when the instance names
    neither. Kept within 0..1 (glTF's range): a tint brighter than that is left at 1."""
    vectors = {k.lower(): v for k, v in material.get("vectors", {}).items()}
    scalars = {k.lower(): v for k, v in material.get("scalars", {}).items()}
    tint = next((vectors[n] for n in TINT_NAMES if n in vectors), None)
    gain = next((scalars[n] for n in INTENSITY_NAMES if n in scalars), None)
    if tint is None and gain is None:
        return None
    rgb = list(tint[:3]) if tint is not None else [1.0, 1.0, 1.0]
    return [min(1.0, max(0.0, c * (gain if gain is not None else 1.0))) for c in rgb]


SSS_NAMES = ("sss color tint", "sss colour tint", "subsurface color", "subsurface colour", "sss color", "sss tint",
             "transmission color", "translucency color")
SSS_INTENSITY_NAMES = ("sss color intensity", "sss intensity", "subsurface intensity", "transmission intensity")


def brightness(rgb):
    return 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]


def leaf_through(material, tint):
    """How much of the light on a leaf's far side comes through it, for a foliage material (Unreal's
    two-sided foliage or subsurface shading, or an instance that names a subsurface colour): the
    subsurface colour's brightness against the base tint's, as both multiply the same map. None for
    any other material; 0.35 (Giant's own leaves') when the instance names no subsurface colour."""
    vectors = {k.lower(): v for k, v in material.get("vectors", {}).items()}
    scalars = {k.lower(): v for k, v in material.get("scalars", {}).items()}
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


def name_glb_materials(path, record):
    """Rewrites the glb's JSON: each material named after its Unreal material, with base colour, normal
    and occlusion textures as PNG files beside the glb. Sets record["glb_materials"] (names by glb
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
        name = token(src.get("name") or "material%d" % i)
        names.append(name)
        m["name"] = name
        pbr = m.setdefault("pbrMetallicRoughness", {})
        scalars = {k.lower(): v for k, v in src.get("scalars", {}).items()}
        rough = scalars.get("roughness")  # (not "roughness amount": that scales a map, and alone made leaves glossy)
        if rough is None and "glossiness" in scalars:
            rough = 1.0 - scalars["glossiness"]
        pbr["roughnessFactor"] = min(1.0, max(0.05, rough if rough is not None else 0.8))
        pbr["metallicFactor"] = min(1.0, max(0.0, scalars.get("metalness", 0.0)))
        t = texture(pick_texture(src, BASE_NAMES))
        if t:
            pbr["baseColorTexture"] = t
        tint = base_tint(src)
        if tint is not None:
            pbr["baseColorFactor"] = tint + [1.0]
        t = texture(pick_texture(src, NORMAL_NAMES))
        if t:
            m["normalTexture"] = t
        t = texture(pick_texture(src, OCCLUSION_NAMES))
        if t:
            m["occlusionTexture"] = t
        blend = src.get("blend_mode", "")
        if "MASKED" in blend:
            m["alphaMode"] = "MASK"
            m["alphaCutoff"] = scalars.get("opacity mask clip value", 0.333)
        elif "TRANSLUCENT" in blend:
            m["alphaMode"] = "BLEND"
        if src.get("two_sided"):
            m["doubleSided"] = True
        through = leaf_through(src, tint)
        if through is not None:
            # (Giant's own keys, flat: its glTF reader lights such a material as leaves.)
            extras = m.get("extras") if isinstance(m.get("extras"), dict) else {}
            extras.update({"giant_leaves": True, "giant_through": round(through, 4)})
            m["extras"] = extras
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


def main():
    spec = os.environ.get("GIANT_EXPORT_ASSETS", "")
    out_dir = os.environ.get("GIANT_EXPORT_OUT") or os.path.join(unreal.Paths.project_saved_dir(), "giant_export", "out")
    lod = int(os.environ.get("GIANT_EXPORT_LOD", "0"))
    with_textures = os.environ.get("GIANT_EXPORT_TEXTURES", "1") != "0"
    os.makedirs(out_dir, exist_ok=True)
    report = {"engine": str(unreal.SystemLibrary.get_engine_version()), "meshes": [], "textures": [], "errors": []}

    def save():
        with open(os.path.join(out_dir, "export.json"), "w", encoding="utf-8") as f:
            json.dump(report, f, indent=1)

    with_assembly = os.environ.get("GIANT_EXPORT_ASSEMBLY", "1") != "0"
    textures = {}
    queue = content_assets(spec)
    assemblies = []  # (record, parsed) of the meshes that are assemblies: written once their parts are out
    by_asset = {}
    at = 0
    while at < len(queue):
        path = queue[at]
        at += 1
        started = time.time()
        mesh = unreal.load_asset(path)
        if mesh is None or not isinstance(mesh, unreal.StaticMesh):
            report["errors"].append("%s: not a static mesh (or it did not load)" % path)
            save()
            continue
        name = mesh.get_name()
        record = {"asset": path, "file": name + ".glb", "materials": []}
        try:
            record["triangles"] = mesh.get_num_triangles(lod)
            b = mesh.get_bounds()
            # Unreal: centimetres, +Z up. Giant: metres, +Y up (as the glTF comes out).
            record["extent_m"] = [b.box_extent.x * 0.01, b.box_extent.z * 0.01, b.box_extent.y * 0.01]
            record["nanite"] = bool(mesh.get_editor_property("nanite_settings").enabled)
            for slot in mesh.static_materials:
                m = material_record(slot.material_interface, textures)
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
        if ok:
            try:
                name_glb_materials(os.path.join(out_dir, record["file"]), record)
            except Exception as e:
                report["errors"].append("%s: naming the glb's materials failed: %s" % (path, e))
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
    for record, parsed in assemblies:
        try:
            write_assembly(record, parsed, by_asset, out_dir, report)
        except Exception as e:
            report["errors"].append("%s: writing the assembly failed: %s" % (record["asset"], e))
    save()
    if with_textures:
        for path, texture in sorted(textures.items()):
            file = texture.get_name() + ".png"
            ok = False
            try:
                ok = export_asset(texture, os.path.join(out_dir, file))
            except Exception as e:
                report["errors"].append("%s: %s" % (path, e))
            floats = False
            tried = []
            if not ok:
                try:
                    ok = floats = export_float_texture(texture, os.path.join(out_dir, file), tried)
                except Exception as e:
                    report["errors"].append("%s: as floats: %s" % (path, e))
            rec = {"asset": path, "file": file, "ok": ok, "from_floats": floats}
            if tried:
                rec["float_notes"] = tried
            try:
                rec["size"] = [texture.blueprint_get_size_x(), texture.blueprint_get_size_y()]
                rec["srgb"] = bool(texture.get_editor_property("srgb"))
                rec["compression"] = str(texture.get_editor_property("compression_settings"))
            except Exception:
                pass
            report["textures"].append(rec)
            save()
    report["done"] = True
    save()


main()
