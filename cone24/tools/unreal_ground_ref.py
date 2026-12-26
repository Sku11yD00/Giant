"""Reference pictures of ground texture sets (scans) in Unreal, for laying beside Giant's
(tools/ground_look_shots.py: the same sets, tiling, views and sun, read from its ground_views.json).

Run in the full editor on any project, which is left as it was (nothing is saved: the images are
imported into memory under /Game/_GiantGroundRef, the scene is spawned into the open level, and
the editor quits without saving):

    UnrealEditor.exe <project.uproject> -ExecCmds="py <this file>"

Env: GROUND_SETS (folder with one folder a surface), GROUND_VIEWS (Giant's ground_views.json),
GROUND_REF_OUT (folder for the pictures), GROUND_ONLY (surface names, comma separated),
GROUND_REF_EXPOSURE (manual exposure bias, default 10: higher is darker), GROUND_REF_WARM seconds
before the first picture (default 120: shaders and textures), GROUND_REF_SIZE "width,height"
(default 1920,1080), GROUND_REF_GREEN_UP (default 1: the sets' normal maps have green up, as
OpenGL; 0 for sets exported for Unreal), GROUND_REF_CVARS (console commands to run first, ";"
between), GROUND_REF_SOURCE (the capture's source, default SCS_FINAL_TONE_CURVE_HDR). A scene
capture takes next to nothing of the sky light (shade comes out black): judge colour in the sun. The plane has no displacement: compare with Giant's
"plain" pictures first."""
import json
import math
import os
import time

import unreal

SETS = os.environ["GROUND_SETS"]
VIEWS_FILE = os.environ["GROUND_VIEWS"]
OUT = os.environ.get("GROUND_REF_OUT", os.path.join(unreal.Paths.project_saved_dir(), "giant_ground_ref"))
ONLY = [s for s in os.environ.get("GROUND_ONLY", "").split(",") if s]
EXPOSURE = float(os.environ.get("GROUND_REF_EXPOSURE", "10"))
WARM = float(os.environ.get("GROUND_REF_WARM", "120"))
SIZE = [int(v) for v in os.environ.get("GROUND_REF_SIZE", "1920,1080").split(",")]
GREEN_UP = os.environ.get("GROUND_REF_GREEN_UP", "1") == "1"
os.makedirs(OUT, exist_ok=True)
LOG = open(os.path.join(OUT, "log.txt"), "a")


def log(msg):
    LOG.write("%s %s\n" % (time.strftime("%H:%M:%S"), msg))
    LOG.flush()
    unreal.log("giant ground ref: " + msg)


def ue(p):  # Giant metres (x, y up, z) -> Unreal centimetres (x, y, z up)
    return unreal.Vector(p[0] * 100.0, p[2] * 100.0, p[1] * 100.0)


def find(folder, words):
    for root, _, names in os.walk(folder):
        for name in sorted(names):
            low = name.lower()
            if low.endswith((".png", ".jpg", ".jpeg")) and any(w in low for w in words):
                return os.path.join(root, name)
    return ""


def bring_in(path, name, kind):
    """One image as a texture in memory: kind 'color', 'normal' or 'mask'."""
    task = unreal.AssetImportTask()
    task.set_editor_property("filename", path)
    task.set_editor_property("destination_path", "/Game/_GiantGroundRef")
    task.set_editor_property("destination_name", name)
    task.set_editor_property("automated", True)
    task.set_editor_property("save", False)
    task.set_editor_property("replace_existing", True)
    unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
    tex = unreal.load_asset("/Game/_GiantGroundRef/" + name)
    if kind == "normal":
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_NORMALMAP)
        tex.set_editor_property("srgb", False)
        tex.set_editor_property("flip_green_channel", GREEN_UP)
    elif kind == "mask":
        tex.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_MASKS)
        tex.set_editor_property("srgb", False)
    return tex


def material_of(surface, folder, tiling):
    """A plain lit material: the set's images laid from above every `tiling` metres, u along
    Giant's +x and v along its +z (Unreal's x and y), as Giant lays them with patches off."""
    lib = unreal.MaterialEditingLibrary
    mat = unreal.AssetToolsHelpers.get_asset_tools().create_asset(
        "M_" + surface, "/Game/_GiantGroundRef", unreal.Material, unreal.MaterialFactoryNew())
    pos = lib.create_material_expression(mat, unreal.MaterialExpressionWorldPosition, -900, 0)
    mask = lib.create_material_expression(mat, unreal.MaterialExpressionComponentMask, -750, 0)
    mask.set_editor_property("r", True)
    mask.set_editor_property("g", True)
    mask.set_editor_property("b", False)
    mask.set_editor_property("a", False)
    lib.connect_material_expressions(pos, "", mask, "")
    scale = lib.create_material_expression(mat, unreal.MaterialExpressionConstant, -750, 150)
    scale.set_editor_property("r", 1.0 / (tiling * 100.0))
    uv = lib.create_material_expression(mat, unreal.MaterialExpressionMultiply, -600, 0)
    lib.connect_material_expressions(mask, "", uv, "A")
    lib.connect_material_expressions(scale, "", uv, "B")
    used = {}

    def sample(words, kind, sampler, y):
        path = find(folder, words)
        if not path:
            return None
        tex = bring_in(path, "T_%s_%s" % (surface, kind + str(y)), kind)
        node = lib.create_material_expression(mat, unreal.MaterialExpressionTextureSample, -400, y)
        node.set_editor_property("texture", tex)
        node.set_editor_property("sampler_type", sampler)
        lib.connect_material_expressions(uv, "", node, "UVs")
        used[words[0]] = os.path.basename(path)
        return node

    col = sample(("basecolor", "albedo", "diffuse"), "color", unreal.MaterialSamplerType.SAMPLERTYPE_COLOR, 0)
    nor = sample(("normal",), "normal", unreal.MaterialSamplerType.SAMPLERTYPE_NORMAL, 250)
    orm = sample(("_orm", "_arm"), "mask", unreal.MaterialSamplerType.SAMPLERTYPE_MASKS, 500)
    rgh = None if orm else sample(("_roughness.",), "mask", unreal.MaterialSamplerType.SAMPLERTYPE_MASKS, 500)
    amb = None if orm else sample(("_ao", "occlusion"), "mask", unreal.MaterialSamplerType.SAMPLERTYPE_MASKS, 750)
    if col:
        lib.connect_material_property(col, "RGB", unreal.MaterialProperty.MP_BASE_COLOR)
    if nor:
        lib.connect_material_property(nor, "RGB", unreal.MaterialProperty.MP_NORMAL)
    if orm:  # (occlusion, roughness, metal in red, green, blue)
        lib.connect_material_property(orm, "R", unreal.MaterialProperty.MP_AMBIENT_OCCLUSION)
        lib.connect_material_property(orm, "G", unreal.MaterialProperty.MP_ROUGHNESS)
    if rgh:
        lib.connect_material_property(rgh, "R", unreal.MaterialProperty.MP_ROUGHNESS)
    if amb:
        lib.connect_material_property(amb, "R", unreal.MaterialProperty.MP_AMBIENT_OCCLUSION)
    lib.recompile_material(mat)
    log("%s: %s" % (surface, json.dumps(used)))
    return mat


try:
    setup = json.load(open(VIEWS_FILE))
    VIEWS = [(v[0], v[1], v[2]) for v in setup["views"]]
    tiling = float(setup.get("tiling", 2.0))
    light = setup.get("lighting", {})
    elevation = math.radians(float(light.get("sun_elevation_degrees", 40.0)))
    azimuth = math.radians(float(light.get("sun_azimuth_degrees", 150.0)))
    # Giant: azimuth 0 is north (-z), 90 east (+x). Towards the sun, in Giant's axes:
    to_sun = (math.sin(azimuth) * math.cos(elevation), math.sin(elevation), -math.cos(azimuth) * math.cos(elevation))
    aspect = SIZE[0] / float(SIZE[1])
    fov_v = math.radians(float(setup.get("fov_vertical_degrees", 60.0)))
    fov_h = math.degrees(2.0 * math.atan(math.tan(fov_v / 2.0) * aspect))

    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    unreal.SystemLibrary.execute_console_command(world, "t.IdleWhenNotForeground 0")
    for cv in [c for c in os.environ.get("GROUND_REF_CVARS", "").split(";") if c.strip()]:
        unreal.SystemLibrary.execute_console_command(world, cv.strip())
        log("cvar " + cv.strip())
    actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
    plane = actors.spawn_actor_from_object(unreal.load_asset("/Engine/BasicShapes/Plane"), unreal.Vector(0, 0, 0), unreal.Rotator(0, 0, 0))
    plane.set_actor_scale3d(unreal.Vector(5000, 5000, 1))  # 5 km: to the horizon
    block = setup.get("block")
    if block:  # (a block whose shadow shows what the sky alone leaves of the ground)
        cube = actors.spawn_actor_from_object(unreal.load_asset("/Engine/BasicShapes/Cube"), ue(block[0]), unreal.Rotator(0, 0, 0))
        cube.set_actor_scale3d(unreal.Vector(block[1][0], block[1][2], block[1][1]))
    away = unreal.Vector(-to_sun[0], -to_sun[2], -to_sun[1])  # the way the light travels, in Unreal's axes
    sun_turn = unreal.MathLibrary.find_look_at_rotation(unreal.Vector(0, 0, 0), away)
    sun = actors.spawn_actor_from_class(unreal.DirectionalLight, unreal.Vector(0, 0, 3000), sun_turn)
    actors.spawn_actor_from_class(unreal.SkyAtmosphere, unreal.Vector(0, 0, 0), unreal.Rotator(0, 0, 0))
    sky = actors.spawn_actor_from_class(unreal.SkyLight, unreal.Vector(0, 0, 3000), unreal.Rotator(0, 0, 0))
    try:
        sky.light_component.set_editor_property("real_time_capture", True)
        sun.light_component.set_editor_property("atmosphere_sun_light", True)
        sun.light_component.set_editor_property("intensity", 10.0)
    except Exception as e:
        log("light setup: %s" % e)

    surfaces = sorted(d for d in os.listdir(SETS) if os.path.isdir(os.path.join(SETS, d)))
    surfaces = [s for s in surfaces if not ONLY or s in ONLY][:8]
    materials = []
    for s in surfaces:
        try:
            materials.append((s, material_of(s, os.path.join(SETS, s), tiling)))
        except Exception as e:
            log("%s: MATERIAL ERROR %r" % (s, e))
    if materials:
        plane.static_mesh_component.set_material(0, materials[0][1])

    cap = actors.spawn_actor_from_class(unreal.SceneCapture2D, ue(VIEWS[0][1]), unreal.Rotator(0, 0, 0))
    comp = cap.capture_component2d
    target = unreal.RenderingLibrary.create_render_target2d(world, SIZE[0], SIZE[1], unreal.TextureRenderTargetFormat.RTF_RGBA8_SRGB)
    comp.set_editor_property("texture_target", target)
    comp.set_editor_property("capture_source", getattr(unreal.SceneCaptureSource, os.environ.get("GROUND_REF_SOURCE", "SCS_FINAL_TONE_CURVE_HDR")))
    comp.set_editor_property("capture_every_frame", False)
    comp.set_editor_property("capture_on_movement", False)
    comp.set_editor_property("fov_angle", fov_h)
    pp = comp.get_editor_property("post_process_settings")
    pp.set_editor_property("override_auto_exposure_method", True)
    pp.set_editor_property("auto_exposure_method", unreal.AutoExposureMethod.AEM_MANUAL)
    pp.set_editor_property("override_auto_exposure_bias", True)
    pp.set_editor_property("auto_exposure_bias", EXPOSURE)
    comp.set_editor_property("post_process_settings", pp)
    comp.set_editor_property("post_process_blend_weight", 1.0)
    log("scene set up: %d surfaces, tiling %.2f m, sun elevation %.1f azimuth %.1f, fov %.1f across, exposure %.2f"
        % (len(materials), tiling, math.degrees(elevation), math.degrees(azimuth), fov_h, EXPOSURE))
except Exception as e:
    log("SETUP ERROR %r" % e)
    raise


def place(i):
    _, eye, look = VIEWS[i]
    at = ue(eye)
    cap.set_actor_location_and_rotation(at, unreal.MathLibrary.find_look_at_rotation(at, ue(look)), False, False)


state = {"began": time.time(), "tick": 0, "surface": 0, "view": 0, "step": 0, "mark": 0, "handle": None, "warm_i": 0, "since": time.time()}


def finish():
    unreal.unregister_slate_post_tick_callback(state["handle"])
    with open(os.path.join(OUT, "done.txt"), "w") as f:
        f.write("done\n")
    log("done")
    LOG.close()
    unreal.SystemLibrary.quit_editor()


def tick(_dt):
    try:
        state["tick"] += 1
        t = state["tick"]
        if time.time() - state["began"] < WARM:
            if t % 30 == 0:
                # (Every material once in view while warming up, so its shaders and images are ready.)
                plane.static_mesh_component.set_material(0, materials[state["warm_i"] % len(materials)][1])
                place(state["warm_i"] % len(VIEWS))
                comp.capture_scene()
                state["warm_i"] += 1
            return
        if state["surface"] >= len(materials):
            finish()
            return
        surface, mat = materials[state["surface"]]
        name = VIEWS[state["view"]][0]
        if state["step"] == 0:
            plane.static_mesh_component.set_material(0, mat)
            place(state["view"])
            comp.capture_scene()
            state["mark"] = t
            state["step"] = 1
        elif state["step"] == 1 and t - state["mark"] >= 40:
            comp.capture_scene()
            state["mark"] = t
            state["step"] = 2
        elif state["step"] == 2 and t - state["mark"] >= 40:
            unreal.RenderingLibrary.export_render_target(world, target, OUT, "ref_%s_%s.png" % (surface, name))
            log("%s %s exported" % (surface, name))
            state["step"] = 0
            state["view"] += 1
            if state["view"] >= len(VIEWS):
                state["view"] = 0
                state["surface"] += 1
    except Exception as e:
        log("TICK ERROR %r" % e)
        finish()


if materials:
    state["handle"] = unreal.register_slate_post_tick_callback(tick)
    log("tick registered")
else:
    log("no surface could be set up")
    LOG.close()
    unreal.SystemLibrary.quit_editor()
