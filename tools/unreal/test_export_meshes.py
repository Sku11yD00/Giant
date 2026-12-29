"""Checks export_meshes.py without Unreal: python3 test_export_meshes.py. A small stand-in for Unreal's
Python (assets, their exporters) gives it packs named every way packs are; what it writes is read back."""
import importlib.util
import json
import os
import random
import struct
import subprocess
import sys
import tempfile
import threading
import time
import types
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = {}  # path -> asset
TGA = [True]  # whether the stand-in's TGA exporter works


class Asset:
    def __init__(self, path, **more):
        self.path = path
        self.properties = more
        ASSETS[path] = self

    def get_name(self):
        return self.path.rsplit("/", 1)[1]

    def get_path_name(self):
        return self.path + "." + self.get_name()

    def get_editor_property(self, name):
        if name not in self.properties:
            raise Exception("no property " + name)
        return self.properties[name]


class Texture2D(Asset):
    """`pixels`: rows top down of (r, g, b, a)."""

    def __init__(self, path, pixels, compression="TC_DEFAULT", flip=False, grey=False):
        super().__init__(path, compression_settings=compression, flip_green_channel=flip, srgb=False)
        self.pixels = pixels
        self.grey = grey

    def blueprint_get_size_x(self):
        return len(self.pixels[0])

    def blueprint_get_size_y(self):
        return len(self.pixels)


class MaterialInterface(Asset):
    def get_blend_mode(self):
        return self.properties.get("blend", "BLEND_OPAQUE")

    def get_base_material(self):
        return self

    def is_two_sided(self):
        return self.properties.get("two_sided", False)


class Material(MaterialInterface):
    pass


class MaterialInstance(MaterialInterface):
    pass


class MaterialInstanceConstant(MaterialInstance):
    def __init__(self, path, textures, scalars=None, vectors=None, **more):
        super().__init__(path, parent=None, **more)
        self.textures, self.scalars, self.vectors = textures, scalars or {}, vectors or {}


class StaticMesh(Asset):
    def __init__(self, path, *materials):
        super().__init__(path, nanite_settings=types.SimpleNamespace(enabled=False, export_text=lambda: ""))
        self.static_materials = [types.SimpleNamespace(material_interface=m, material_slot_name="slot") for m in materials]

    def get_num_triangles(self, lod):
        return 12

    def get_num_sections(self, lod):
        return len(self.static_materials)

    def get_bounds(self):
        return types.SimpleNamespace(box_extent=types.SimpleNamespace(x=100, y=200, z=300))


def filtered_png(path, pixels, grey):
    """A PNG that uses every filter in turn, as real writers do."""
    step = 1 if grey else 4
    raw, last = b"", bytes(len(pixels[0]) * step)
    for y, line in enumerate(pixels):
        row = bytes(p[0] for p in line) if grey else b"".join(bytes(p) for p in line)
        how, out = y % 5, bytearray()
        for x, v in enumerate(row):
            a = row[x - step] if x >= step else 0
            b, c = last[x], last[x - step] if x >= step else 0
            near = min((abs(b - c), 0, a), (abs(a - c), 1, b), (abs(a + b - 2 * c), 2, c))[2]
            out.append((v - (0, a, b, (a + b) >> 1, near)[how]) & 255)
        raw += bytes([how]) + out
        last = row

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    packed = zlib.compress(raw)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", len(pixels[0]), len(pixels), 8, 0 if grey else 6, 0, 0, 0)) +
                chunk(b"IDAT", packed[:7]) + chunk(b"IDAT", packed[7:]) + chunk(b"IEND", b""))


def run_export(task):
    asset, path = task.object, task.filename
    if isinstance(asset, StaticMesh):
        doc = json.dumps({"asset": {"version": "2.0"}, "materials": [{"name": "x"} for _ in asset.static_materials]}).encode()
        doc += b" " * (-len(doc) % 4)
        with open(path, "wb") as f:
            f.write(struct.pack("<IIIII", 0x46546C67, 2, 20 + len(doc), len(doc), 0x4E4F534A) + doc)
        return True
    if path.endswith(".tga"):
        if not TGA[0]:
            return False
        rows = asset.pixels if asset.grey else asset.pixels[::-1]  # (one top down, one bottom up)
        with open(path, "wb") as f:
            f.write(struct.pack("<BBBHHBHHHHBB", 3, 0, 3 if asset.grey else 2, 0, 0, 0, 0, 0, len(rows[0]), len(rows),
                                8 if asset.grey else 32, 0x20 if asset.grey else 8) + b"id!")
            for row in rows:
                f.write(b"".join(bytes([p[0]]) if asset.grey else bytes((p[2], p[1], p[0], p[3])) for p in row))
        return True
    if path.endswith(".png"):
        filtered_png(path, asset.pixels, asset.grey)
        return True
    return False


class Registry:
    def get_assets_by_path(self, path, recursive):
        return [types.SimpleNamespace(package_name=p, asset_class_path=types.SimpleNamespace(asset_name=type(a).__name__))
                for p, a in ASSETS.items() if p.startswith(path + "/")]


    def get_dependencies(self, package, options):
        return ["/Script/Engine", "/Engine/EngineMaterials/FlatNormal"] + [t.path for t in ASSETS[package].properties["used"]]


class Library:
    get_texture_parameter_names = staticmethod(lambda m: list(m.textures))
    get_material_instance_texture_parameter_value = staticmethod(lambda m, n: m.textures[n])
    get_scalar_parameter_names = staticmethod(lambda m: list(m.scalars))
    get_material_instance_scalar_parameter_value = staticmethod(lambda m, n: m.scalars[n])
    get_vector_parameter_names = staticmethod(lambda m: list(m.vectors))
    get_material_instance_vector_parameter_value = staticmethod(lambda m, n: types.SimpleNamespace(**dict(zip("rgba", m.vectors[n]))))
    get_used_textures = staticmethod(lambda m: [] if m.get_name().startswith("M_Quiet") else m.properties.get("used", []))


def stand_in():
    u = types.ModuleType("unreal")
    for c in (Texture2D, MaterialInterface, Material, MaterialInstance, MaterialInstanceConstant, StaticMesh):
        setattr(u, c.__name__, c)
    u.AssetRegistryHelpers = types.SimpleNamespace(get_asset_registry=Registry)
    u.MaterialEditingLibrary = Library
    u.AssetRegistryDependencyOptions = lambda: None
    u.AssetExportTask = types.SimpleNamespace
    u.Exporter = types.SimpleNamespace(run_asset_export_task=run_export)
    u.GLTFExportOptions = lambda: types.SimpleNamespace(set_editor_property=lambda k, v: None)
    u.GLTFMaterialBakeMode = types.SimpleNamespace(DISABLED=0)
    u.SystemLibrary = types.SimpleNamespace(get_engine_version=lambda: "stand-in")
    u.StaticMeshEditorSubsystem = None
    u.get_editor_subsystem = lambda c: types.SimpleNamespace(get_lod_material_slot=lambda m, lod, s: s)
    u.load_asset = lambda path: ASSETS.get(path.split(".")[0])
    u.log = lambda text: None
    return u


def export(spec, out):
    os.environ.update({"GIANT_EXPORT_ASSETS": spec, "GIANT_EXPORT_OUT": out})
    found = importlib.util.spec_from_file_location("export_meshes", os.path.join(HERE, "export_meshes.py"))
    module = importlib.util.module_from_spec(found)
    found.loader.exec_module(module)  # (it runs as it is read, as in Unreal)
    with open(os.path.join(out, "export.json"), encoding="utf-8") as f:
        return module, json.load(f)


def material_of(out, mesh, index=0):
    with open(os.path.join(out, mesh + ".glb"), "rb") as f:
        data = f.read()
    doc = json.loads(data[20:20 + struct.unpack_from("<I", data, 12)[0]])
    m = doc["materials"][index]
    pbr = m["pbrMetallicRoughness"]

    def file(t):
        return doc["images"][doc["textures"][t["index"]]["source"]]["uri"] if t else None
    return {"base": file(pbr.get("baseColorTexture")), "normal": file(m.get("normalTexture")),
            "packed": file(pbr.get("metallicRoughnessTexture")), "occlusion": file(m.get("occlusionTexture")),
            "roughness": pbr["roughnessFactor"], "metallic": pbr["metallicFactor"], "name": m["name"]}


def check(what, got, wanted):
    if got != wanted:
        check.failed += 1
        print("FAILED %s:\n  got    %r\n  wanted %r" % (what, got, wanted))


check.failed = 0


def giant_export_checks(check):
    """giant_export.py with a shell script for Unreal: what it wrote is told, and a stop file ends it at once."""
    with tempfile.TemporaryDirectory() as folder:
        engine = os.path.join(folder, "UE", "Engine", "Binaries", "Linux")
        os.makedirs(engine)
        unreal = os.path.join(engine, "UnrealEditor-Cmd")
        project = os.path.join(folder, "P.uproject")
        with open(project, "w", encoding="utf-8") as f:
            f.write("{}")
        out, stop = os.path.join(folder, "out"), os.path.join(folder, "stop")
        os.makedirs(out)

        def run(body, *more):
            with open(unreal, "w", encoding="utf-8") as f:
                f.write("#!/bin/sh\n" + body)
            os.chmod(unreal, 0o755)
            started = time.monotonic()
            done = subprocess.run([sys.executable, "-B", os.path.join(HERE, "giant_export.py"), project, "/Game/A/", "--out", out, "--engine",
                                   os.path.join(folder, "UE"), "--stop-file", stop, *more], capture_output=True, text=True, timeout=60)
            return done.returncode, done.stdout + done.stderr, time.monotonic() - started

        code, said, _ = run('echo \'{"meshes": [], "textures": [1, 2], "errors": []}\' > "$GIANT_EXPORT_OUT/export.json"\n')
        check("an export", (code, "0 mesh(es), 2 texture(s) written." in said), (0, True))
        code, said, _ = run("echo it broke\nexit 3\n")
        check("a failed one", (code, "it broke" in said, "exit code 3" in said), (1, True, True))
        # Its own process id is left behind to see that it is gone after the stop.
        pid_file = os.path.join(folder, "pid")
        code, said, took = run('echo $$ > "%s"\ntouch "%s"\nexec sleep 50\n' % (pid_file, stop))
        with open(pid_file, encoding="utf-8") as f:
            pid = int(f.read())
        try:
            os.kill(pid, 0)
            gone = False
        except ProcessLookupError:
            gone = True
        os.remove(stop)
        owner = subprocess.Popen(["sleep", "1"])
        watcher = threading.Thread(target=owner.wait)  # (ended and taken away, as a program that is gone is)
        watcher.start()
        lost, said_lost, took_lost = run("exec sleep 50\n", "--owner", str(owner.pid))
        watcher.join()
        check("its owner gone", (lost, "is gone" in said_lost, took_lost < 20.0), (1, True, True))
        check("a stopped one", (code, said.strip().endswith("stopped"), took < 20.0, gone), (1, True, True, True))


def main():
    dice = random.Random(7)

    def image(path, width=8, height=6, **more):
        grey = more.get("grey", False)
        pixels = [[(v, v, v, 255) if grey else tuple(dice.randrange(256) for _ in range(4))
                   for v in [dice.randrange(256) for _ in range(width)]] for _ in range(height)]
        return Texture2D(path, pixels, **more)

    sys.modules["unreal"] = stand_in()
    g = "/Game/Pack/"
    flat = image("/Engine/EngineMaterials/FlatNormal", compression="TC_NORMALMAP")
    d, n, orm = image(g + "T_Rock_2K_D"), image(g + "T_Rock_2K_N", compression="TC_NORMALMAP"), image(g + "T_Rock_2K_ORM")
    StaticMesh(g + "SM_Rock", MaterialInstanceConstant(g + "MI_Rock", {
        "Detail Normal": image(g + "T_Detail_N", compression="TC_NORMALMAP"), "Base Color Map": d, "Normal Map": n, "Packed": orm}))
    # Another folder with files of the same names, an RMA map and a normal map the project flips itself.
    d2, n2 = image(g + "B/T_Rock_2K_D"), image(g + "B/T_Rock_2K_N", compression="TC_NORMALMAP", flip=True)
    rma = image(g + "B/T_Rock_RMA")
    StaticMesh(g + "B/SM_Rock", MaterialInstanceConstant(g + "B/MI_Rock", {"Albedo": d2, "Normal": n2, "RMA": rma}, {"Metallic": 0.5}))
    # One of each, of unlike sizes, gloss for roughness; the maps' names alone say what they are.
    gloss, metal = image(g + "T_Pipe_Glossiness", 4, 3, grey=True), image(g + "T_PipeMetallic", 8, 6, grey=True)
    ao = image(g + "T_Pipe_AO", grey=True)
    StaticMesh(g + "SM_Pipe", Material(g + "M_Pipe", used=[image(g + "T_Pipe_BaseColor"), gloss, metal, ao, flat]),
               MaterialInstanceConstant(g + "MI_Plain", {}, {"Metalness": 0.25, "Roughness": 0.4}))
    # Quixel's own: occlusion, roughness, displacement (blue is no metal), on a metal.
    ordp = image(g + "T_Wood_xyz_4K_ORDp")
    StaticMesh(g + "SM_Scan", MaterialInstanceConstant(g + "MI_Scan", {
        "Albedo Map": image(g + "T_Wood_xyz_4K_B"), "ORD": ordp, "Normal": flat}, {"Metallic": 1.0}))
    # A cut-out with its opacity apart, and leaves (their roughness map is left out).
    leaf_color, mask = image(g + "T_Fern_Albedo"), image(g + "T_Fern_Opacity", grey=True)
    StaticMesh(g + "SM_Fern", MaterialInstanceConstant(g + "MI_Fern", {
        "Color": leaf_color, "Opacity": mask, "Rough": image(g + "T_Fern_Roughness", grey=True)},
        blend="BLEND_MASKED", shading_model="MSM_TWO_SIDED_FOLIAGE", two_sided=True))
    MaterialInstanceConstant("/Game/Surfaces/MI_Mud", {"Base": image("/Game/Surfaces/T_Mud_BC"),
                                                       "N": image("/Game/Surfaces/T_Mud_N", compression="TC_NORMALMAP")})
    lone = image("/Game/Surfaces/T_Lone_N", compression="TC_NORMALMAP")

    for TGA[0] in (True, False):
        with tempfile.TemporaryDirectory() as out:
            module, report = export("/Game/Pack/;/Game/Surfaces/", out)
            check("errors", report["errors"], [])
            check("left behind", [f for f in os.listdir(out) if f.endswith(".tga")], [])

            def planes(file):
                return module.read_png(os.path.join(out, file))

            def channel(texture, c):
                return bytes(p[c] for row in texture.pixels for p in row)

            def down(plane):
                return bytes(255 - v for v in plane)

            m = material_of(out, "SM_Rock")
            check("orm rock", m, {"base": "T_Rock_2K_D.png", "normal": "T_Rock_2K_N.png", "packed": "T_Rock_2K_ORM.png",
                                  "occlusion": "T_Rock_2K_ORM.png", "roughness": 1.0, "metallic": 1.0, "name": "MI_Rock"})
            check("normal turned up", planes("T_Rock_2K_N.png")[2][:3], [channel(n, 0), down(channel(n, 1)), channel(n, 2)])
            check("colour as it is", planes("T_Rock_2K_D.png")[2], [channel(d, c) for c in range(4)])
            m = material_of(out, "SM_Rock_2")
            check("rma rock", (m["base"], m["normal"], m["packed"], m["occlusion"], m["metallic"]),
                  ("T_Rock_2K_D_2.png", "T_Rock_2K_N_2.png", "T_Rock_RMA_orm.png", "T_Rock_RMA_orm.png", 1.0))
            check("rma as orm", planes(m["packed"])[2][:3], [channel(rma, 2), channel(rma, 0), channel(rma, 1)])
            check("a flipped normal stays", planes(m["normal"])[2][:3], [channel(n2, c) for c in range(3)])
            m = material_of(out, "SM_Pipe")
            check("pipe", (m["base"], m["normal"], m["packed"], m["occlusion"], m["roughness"], m["metallic"]),
                  ("T_Pipe_BaseColor.png", None, "T_Pipe_Glossiness_orm.png", "T_Pipe_AO.png", 1.0, 1.0))
            width, height, made = planes(m["packed"])
            check("pipe's packed map", (width, height, made[2]), (8, 6, channel(metal, 0)))
            check("gloss turned to roughness", made[1],
                  bytes(255 - gloss.pixels[y // 2][x // 2][0] for y in range(6) for x in range(8)))
            m = material_of(out, "SM_Pipe", 1)
            check("plain", (m["base"], m["packed"], m["roughness"], m["metallic"]), (None, None, 0.4, 0.25))
            m = material_of(out, "SM_Scan")
            check("scan", (m["base"], m["normal"], m["packed"], m["metallic"]), ("T_Wood_xyz_4K_B.png", None, "T_Wood_xyz_4K_ORDp_orm.png", 1.0))
            check("scan's blue is all metal", planes(m["packed"])[2][1:3], [channel(ordp, 1), b"\xff" * 48])
            m = material_of(out, "SM_Fern")
            check("fern", (m["base"], m["packed"], m["roughness"]), ("T_Fern_Albedo_cut.png", None, 0.8))
            check("fern's alpha", planes(m["base"])[2], [channel(leaf_color, c) for c in range(3)] + [channel(mask, 0)])
            mud = next(m for m in report["materials"] if m["name"] == "MI_Mud")
            check("a material alone", mud["maps"], {"base": "T_Mud_BC", "normal": "T_Mud_N", "plain_normal": "T_Mud_N"})
            check("a texture alone", planes("T_Lone_N.png")[2][1], down(channel(lone, 1)))
            check("nothing of the engine's", [t["asset"] for t in report["textures"] if t["asset"].startswith("/Engine/")], [])

    # A second export into the same folder: every file stays its asset's, and one that fails is not taken from the first.
    with tempfile.TemporaryDirectory() as out:
        TGA[0] = True
        export("/Game/Pack/", out)
        rma.pixels, kept = None, rma.pixels
        module, report = export("/Game/Pack/B/", out)
        rma.pixels = kept
        m = material_of(out, "SM_Rock_2")
        check("a failed map is left out", (m["base"], m["packed"], m["roughness"], m["metallic"]), ("T_Rock_2K_D_2.png", None, 0.8, 0.5))
        check("said so", len(report["errors"]) > 0, True)
        check("the first folder's rock stays", module.read_png(os.path.join(out, "T_Rock_2K_D.png"))[2][0],
              bytes(p[0] for row in d.pixels for p in row))

    # As a stone pack has it: a dark roughness map flagged as a colour, times 3.35. And a ground whose maps are in
    # its base material's graph, of which Unreal without a window says nothing.
    with tempfile.TemporaryDirectory() as out:
        dark = Texture2D(g + "T_Stone_Roughness", [[(128, 128, 128, 255), (250, 250, 250, 255)]] * 2)
        dark.properties["srgb"] = True
        StaticMesh(g + "D/SM_Stone", MaterialInstanceConstant(g + "D/MI_Stone", {"Color_Tex": d, "Normal_Tex": n, "Roughness_Tex": dark},
                                                               {"Roughness": 3.353, "Flatness": -0.5}))
        quiet = Material(g + "M_Quiet_Ground", used=[image(g + "T_Ground_Diffuse"), image(g + "T_Ground_Normal"), image(g + "T_Ground_Disp")])
        ground = MaterialInstanceConstant(g + "D/MI_Ground", {}, {"Roughness_Strength": 0.5})
        ground.get_base_material = lambda: quiet
        module, report = export(g + "D/", out)
        m = material_of(out, "SM_Stone")
        check("times the pack's number", module.read_png(os.path.join(out, m["packed"]))[2][1], bytes([184, 255, 184, 255]))
        check("stronger bumps, green up", module.read_png(os.path.join(out, m["normal"]))[2][1],
              bytes(min(255, max(0, int(127.5 + (127.5 - p[1]) * 1.5 + 0.5))) for row in n.pixels for p in row))
        check("a graph's maps", next(m for m in report["materials"] if m["name"] == "MI_Ground")["maps"],
              {"base": "T_Ground_Diffuse", "normal": "T_Ground_Normal", "plain_normal": "T_Ground_Normal"})

    # An opacity map of one value is one the material does not use; data flagged as a colour is made linear.
    with tempfile.TemporaryDirectory() as out:
        ASSETS.clear()
        color = image("/Game/C/T_Leaf_BC")
        black = Texture2D("/Game/C/T_Nothing", [[(0, 0, 0, 255)] * 4] * 4)
        rough = Texture2D("/Game/C/T_Leaf_Roughness", [[(128, 128, 128, 255)] * 4] * 4)
        rough.properties["srgb"] = True
        StaticMesh("/Game/C/SM_Leaf", MaterialInstanceConstant("/Game/C/MI_Leaf", {
            "BaseColor": color, "Opacity": black, "Roughness": rough}, blend="BLEND_MASKED"))
        module, report = export("/Game/C/", out)
        m = material_of(out, "SM_Leaf")
        check("own alpha", module.read_png(os.path.join(out, m["base"]))[2][3], bytes(p[3] for row in color.pixels for p in row))
        check("made linear", module.read_png(os.path.join(out, m["packed"]))[2][1], bytes([55]) * 16)

    def maps(textures, blend="BLEND_OPAQUE", srgb=()):
        """What a material's maps are found to be, as {kind: texture or texture:channel}; a list is a plain Material's."""
        if not isinstance(textures, dict):
            textures = {t: t for t in textures}
        found = module.material_maps({"textures": textures, "blend_mode": blend, "srgb": {t: True for t in srgb}})
        return {k: v if isinstance(v, str) else "%s:%d" % v for k, v in found.items()}

    def named(stem, base, normal, *packed):
        return ["T_" + stem + base, "T_" + stem + normal] + ["T_" + stem + p for p in packed]

    # By the textures' names alone: colour and normal first, then what the third holds.
    for textures, more in [
            (named("Moss", "_BC", "_N", "_ORM"), {"o": 0, "r": 1, "m": 2}),
            (named("Snow_Fresh", "_BC", "_N", "_ORM"), {"o": 0, "r": 1, "m": 2}),
            (named("Rock_2K", "_B", "_N", "_ORDp"), {"o": 0, "r": 1}),
            (named("Rock_2K", "_BC-O", "_N", "_DpR"), {"r": 1}),
            (named("Rock_2K", "_B-O", "_N", "_ORM"), {"o": 0, "r": 1, "m": 2}),
            (named("Crate", "_BaseColor", "_Normal", "_OcclusionRoughnessMetallic"), {"o": 0, "r": 1, "m": 2}),
            (named("Crate", "_BaseColor", "_Normal", "_Occlusion_Roughness_Metallic"), {"o": 0, "r": 1, "m": 2}),
            (named("Crate", "_BaseColor", "_Normal", "_Roughness_Metallic_AO"), {"r": 0, "m": 1, "o": 2}),
            (named("Crate", "_BaseColor", "_Normal", "_AO_R_M"), {"o": 0, "r": 1, "m": 2}),
            (named("Crate", "_baseColor", "_normal", "_metallicRoughness"), {"r": 1, "m": 2}),
            (named("Crate", "_AlbedoTransparency", "_Normal", "_MetallicSmoothness"), {"m": 0, "s": 3}),
            (named("Crate", "_Albedo", "_Normal_DirectX", "_MRAO"), {"m": 0, "r": 1, "o": 2}),
            (named("Crate", "_Albedo", "_NormalDX", "_RMA"), {"r": 0, "m": 1, "o": 2}),
            (named("Crate", "_diff_4k", "_nor_dx_4k", "_arm_4k"), None),
            (named("Crate", "_BC", "_N", "_HRAO"), {"r": 1, "o": 2}),
            (named("Crate", "_BC", "_N", "_MRAOD"), {"m": 0, "r": 1, "o": 2}),
            (named("Crate", "_BC", "_N", "_AMR"), {"o": 0, "m": 1, "r": 2}),
            (named("Crate", "_BC", "_N", "_SRM"), {"r": 1, "m": 2}),
            (named("Crate", "_BC_A", "_N_A", "_ORM_A"), {"o": 0, "r": 1, "m": 2}),
            (named("Crate", "_BC_v2", "_N_v2", "_ORM_v2"), {"o": 0, "r": 1, "m": 2}),
            (named("Crate_01", "_C", "_N", "_R"), {"r": 0}),
            (named("Soldier_M", "_BC", "_N", "_R"), {"r": 0}),
            (named("Door_R", "_D", "_N", "_M"), {}),
            (named("Bark_A", "_diffuse", "_normal", "_rough"), {"r": 0}),
            (named("Rusty_Metal", "", "_N", "_R"), {"r": 0}),
            (named("Leaf", "_BC", "_N", "_Transmission_Color"), {}),
            (named("Lamp", "_BC", "_N", "_Glow_Color"), {}),
            (named("Plant_01_Leaves", "_Color", "_Normal", "_SColor"), {})]:
        for order in (textures, textures[::-1]):
            want = None if more is None else dict({"c": textures[0], "n": textures[1]},
                                                  **{k: "%s:%d" % (textures[2], v) for k, v in more.items()})
            got = maps(order)
            if want is None:
                got = {k: got.get(k) for k in "cn"}
                want = {"c": textures[0], "n": textures[1]}
            check(textures[2], got, want)
    for alone in ("T_Robot_Arm", "T_Ram", "T_Rusty_Metal", "T_Concrete_Rough", "T_Farm", "T_Wall_OR_D", "PolygonCity_Texture_01_A"):
        check(alone, maps([alone], srgb=[alone]), {"c": alone})
    check("RockAlbedo", maps(["RockAlbedo", "RockNormal", "RockRoughness"]), {"c": "RockAlbedo", "n": "RockNormal", "r": "RockRoughness:0"})
    # By the parameters, whatever the textures are called.
    for textures, want in [
            ({"Base Color Map": "a", "Normal Map": "b", "Metallic/Roughness/AO": "c"}, {"c": "a", "n": "b", "m": "c:0", "r": "c:1", "o": "c:2"}),
            ({"BaseColorTexture": "a", "NormalTexture": "b", "MetallicRoughnessTexture": "c"}, {"c": "a", "n": "b", "r": "c:1", "m": "c:2"}),
            ({"Albedo": "a", "Roughness": "T_b_MRS"}, {"c": "a", "m": "T_b_MRS:0", "r": "T_b_MRS:1"}),
            ({"Albedo": "a", "AO": "T_Q_RMA"}, {"c": "a", "r": "T_Q_RMA:0", "m": "T_Q_RMA:1", "o": "T_Q_RMA:2"}),
            ({"Base_Texture": "a", "Normal": "b"}, {"c": "a", "n": "b"}),
            ({"Texture": "PolygonCity_Texture_01_A"}, {"c": "PolygonCity_Texture_01_A"}),
            ({"Normal 2": "T_Moss_N", "Albedo": "T_Brick_D", "Normal": "T_Brick_N"}, {"c": "T_Brick_D", "n": "T_Brick_N"}),
            ({"Albedo 02": "a", "Albedo 01": "b"}, {"c": "b"}),
            ({"Rock Normal": "x", "Grass Albedo": "y", "Grass ORM": "z"}, {"c": "y", "o": "z:0", "r": "z:1", "m": "z:2"}),
            ({"Top Normal": "T_T_N", "Base Albedo": "T_B_D", "Middle ORD": "T_M_ORD"}, {"c": "T_B_D"}),
            ({"Bark Cap BaseColor": "x", "Bark BaseColor": "y"}, {"c": "y"}),
            ({"Fuzz Mask": "T_Fuzz_R", "Albedo": "a", "Roughness": "b"}, {"c": "a", "r": "b:0"}),
            ({"Detail Normal": "T_D_N", "Albedo": "a"}, {"c": "a"}),
            ({"Decal Albedo": "a", "Decal Normal": "b", "Decal ORM": "c"}, {"c": "a", "n": "b", "o": "c:0", "r": "c:1", "m": "c:2"}),
            ({"Transmission Color": "T_Leaf_Transmission_Color", "Color Atlas": "T_Leaf_BC"}, {"c": "T_Leaf_BC"}),
            ({"Albedo": "T_a_D", "ORD": "T_a_ORDp", "Metalness": "T_a_Metalness"},
             {"c": "T_a_D", "o": "T_a_ORDp:0", "r": "T_a_ORDp:1", "m": "T_a_Metalness:0"}),
            ({"Albedo": "a", "Normal": "T_flat_normal", "Metallic": "T_Default_Black"}, {"c": "a"}),
            # (the maple's bark: its rough map tints its edges there)
            ({"Diffuse": "T_Bark_A_diffuse", "Normal": "T_Bark_A_normal", "Edge": "T_Bark_A_rough"}, {"c": "T_Bark_A_diffuse", "n": "T_Bark_A_normal"})]:
        check(str(textures), maps(textures), want)
    check("a mask", maps({"Albedo": "a", "Mask": "b"}, "BLEND_MASKED"), {"c": "a", "a": "b"})
    check("no mask", maps({"Albedo": "a", "Mask": "b"}), {"c": "a"})

    # The light through a leaf: its own map, or the leaf's colour map under a subsurface colour.
    def light(textures, vectors=None, scalars=None, model="MSM_TWO_SIDED_FOLIAGE", srgb=None):
        material = {"textures": textures, "vectors": vectors or {}, "scalars": scalars or {}, "shading_model": model,
                    "blend_mode": "BLEND_MASKED", "two_sided": True, "srgb": srgb or {}}
        return module.light_through(material, module.surface_maps(material, module.Names(), {}))

    plant = {"Color_Tex": "T_P_Color", "Normal_Tex": "T_P_Normal", "Subsurface_Tex": "T_P_SColor"}
    check("its own map", light(plant), (0.5, [1.0, 1.0, 1.0], "T_P_SColor"))
    check("stronger than white", light(plant, scalars={"Subsurface_Multiplier": 1.5}), (0.75, [1.0, 1.0, 1.0], "T_P_SColor"))
    check("no names", light({t: t for t in plant.values()}), (0.5, [1.0, 1.0, 1.0], "T_P_SColor"))
    check("a strength", light(plant, srgb={"T_P_SColor": False}), None)
    check("a mask", light({"Color": "a", "Translucency Mask": "b"}), None)
    check("the colour map again", light({"Albedo": "a", "Translucency": "a"}, {"SSS Color Tint": [0.2, 0.4, 0.1, 1.0]}), (0.5, [0.2, 0.4, 0.1], "a"))
    check("a colour alone", light({"Albedo": "a"}, {"SSS Color Tint": [0.2, 0.4, 0.1, 1.0]}, {"SSS Color Intensity": 5.0}),
          (1.0, [0.5, 1.0, 0.25], "a"))
    check("leaves' colour", light({"LeavesColor": "T_Oak_D"}), None)
    check("another colour first", light({"Albedo": "a", "MossColor": "b", "SColor": "c"}), (0.5, [1.0, 1.0, 1.0], "c"))
    for strength in ("Subsurface Intensity", "Subsurface Opacity", "Transmission Noise", "SSS Detail"):
        check(strength, light({"Albedo": "a", strength: "b"}), None)
    check("a packed map", light({"Albedo": "a", "TranslucencyMap": "T_x_ORM"}), None)
    check("nothing said", light({"Albedo": "a"}), None)
    check("no leaf", light(plant, model="MSM_DEFAULT_LIT"), None)

    if os.name == "posix":
        giant_export_checks(check)

    print("export_meshes: %s" % ("all good" if not check.failed else "%d failed" % check.failed))
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
