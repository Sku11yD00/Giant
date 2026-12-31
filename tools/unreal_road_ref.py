"""Reference pictures of a road pack's own road pieces in Unreal, for laying beside Giant's roads wearing the
same images (trails_stress_probe.py P, TRAILS_P=picture). Run in the full editor on OUR copy of the project;
nothing is saved, the editor quits by itself:

    UnrealEditor.exe <copy.uproject> -ExecCmds="py <this file>"

Env: ROAD_REF_OUT (folder for the pictures), ROAD_REF_FOLDER (default /Game/Brushify/Meshes/Roads),
ROAD_REF_WARM (seconds, default 100), ROAD_REF_EXPOSURE (manual bias, default 10)."""
import math
import os
import time

import unreal

OUT = os.environ["ROAD_REF_OUT"]
FOLDER = os.environ.get("ROAD_REF_FOLDER", "/Game/Brushify/Meshes/Roads")
WARM = float(os.environ.get("ROAD_REF_WARM", "100"))
EXPOSURE = float(os.environ.get("ROAD_REF_EXPOSURE", "10"))
WANTED = ("Asphalt_01", "Concrete_01", "Dirt_01", "Gravel_01")
os.makedirs(OUT, exist_ok=True)
LOG = open(os.path.join(OUT, "log.txt"), "a")


def log(msg):
    LOG.write("%s %s\n" % (time.strftime("%H:%M:%S"), msg))
    LOG.flush()


def grey(name, value):
    lib = unreal.MaterialEditingLibrary
    mat = unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, "/Game/_GiantRoadRef", unreal.Material, unreal.MaterialFactoryNew())
    c = lib.create_material_expression(mat, unreal.MaterialExpressionConstant3Vector, -300, 0)
    c.set_editor_property("constant", unreal.LinearColor(value[0], value[1], value[2], 1.0))
    lib.connect_material_property(c, "", unreal.MaterialProperty.MP_BASE_COLOR)
    r = lib.create_material_expression(mat, unreal.MaterialExpressionConstant, -300, 200)
    r.set_editor_property("r", 0.8)
    lib.connect_material_property(r, "", unreal.MaterialProperty.MP_ROUGHNESS)
    lib.recompile_material(mat)
    return mat


VIEWS, state = [], {}
try:
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    unreal.SystemLibrary.execute_console_command(world, "t.IdleWhenNotForeground 0")
    actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
    meshes, instances = [], {}
    for path in unreal.EditorAssetLibrary.list_assets(FOLDER, recursive=True, include_folder=False):
        asset = unreal.load_asset(path.split(".")[0])
        if isinstance(asset, unreal.StaticMesh):
            meshes.append(asset)
            b = asset.get_bounding_box()
            log("mesh %s size %s own materials %s" % (asset.get_name(), b.max - b.min, [str(m.material_interface.get_name()) if m.material_interface else None for m in asset.static_materials]))
        elif isinstance(asset, unreal.MaterialInterface):
            for w in WANTED:
                if w in asset.get_name():
                    instances.setdefault(w, asset)
                    log("material %s %s" % (w, asset.get_name()))
    main = next((m for m in meshes if "main" in m.get_name().lower()), meshes[0] if meshes else None)
    plain = next((m for m in meshes if m is not main), main)
    away = unreal.Vector(-0.45, 0.45, -0.77)  # (the sun 50 degrees up)
    sun = actors.spawn_actor_from_class(unreal.DirectionalLight, unreal.Vector(0, 0, 3000), unreal.MathLibrary.find_look_at_rotation(unreal.Vector(0, 0, 0), away))
    actors.spawn_actor_from_class(unreal.SkyAtmosphere, unreal.Vector(0, 0, 0), unreal.Rotator(0, 0, 0))
    sky = actors.spawn_actor_from_class(unreal.SkyLight, unreal.Vector(0, 0, 3000), unreal.Rotator(0, 0, 0))
    try:
        sky.light_component.set_editor_property("real_time_capture", True)
        sun.light_component.set_editor_property("intensity", 10.0)
    except Exception as e:
        log("light: %r" % e)
    ground = actors.spawn_actor_from_object(unreal.load_asset("/Engine/BasicShapes/Plane"), unreal.Vector(0, 0, -20), unreal.Rotator(0, 0, 0))
    ground.set_actor_scale3d(unreal.Vector(3000, 3000, 1))
    ground.static_mesh_component.set_material(0, grey("M_ground", (0.09, 0.06, 0.025)))
    light_grey, dark_grey = grey("M_grey2", (0.2, 0.2, 0.2)), grey("M_grey1", (0.1, 0.1, 0.1))
    for i, w in enumerate(k for k in WANTED if k in instances):
        mesh = main if w.startswith("Asphalt") else plain
        at = unreal.Vector(0, 6000.0 * i, 0)
        piece = actors.spawn_actor_from_object(mesh, at, unreal.Rotator(0, 0, 0))
        for slot in range(max(1, len(mesh.static_materials))):
            piece.static_mesh_component.set_material(slot, instances[w])
        centre, half = piece.get_actor_bounds(False)
        side = min(half.x, half.y)
        for k, m in enumerate((light_grey, dark_grey)):
            cube = actors.spawn_actor_from_object(unreal.load_asset("/Engine/BasicShapes/Cube"), unreal.Vector(centre.x + 250 * k, centre.y + half.y + 150, centre.z), unreal.Rotator(0, 0, 0))
            cube.set_actor_scale3d(unreal.Vector(1.5, 1.5, 0.4))
            cube.static_mesh_component.set_material(0, m)
        VIEWS.append((w + "_above", centre + unreal.Vector(0, half.y * 0.6 + 200, 1600), centre + unreal.Vector(0, 100, 0)))
        along = unreal.Vector(1, 0, 0) if half.x >= half.y else unreal.Vector(0, 1, 0)
        VIEWS.append((w + "_along", centre - along * (max(half.x, half.y) * 0.9) + unreal.Vector(0, 0, 170), centre + along * (max(half.x, half.y) * 0.5)))
        log("%s on %s, half size %s" % (w, mesh.get_name(), half))
    cap = actors.spawn_actor_from_class(unreal.SceneCapture2D, unreal.Vector(0, 0, 500), unreal.Rotator(0, 0, 0))
    comp = cap.capture_component2d
    target = unreal.RenderingLibrary.create_render_target2d(world, 1600, 900, unreal.TextureRenderTargetFormat.RTF_RGBA8_SRGB)
    comp.set_editor_property("texture_target", target)
    comp.set_editor_property("capture_source", unreal.SceneCaptureSource.SCS_FINAL_TONE_CURVE_HDR)
    comp.set_editor_property("capture_every_frame", False)
    comp.set_editor_property("capture_on_movement", False)
    pp = comp.get_editor_property("post_process_settings")
    for key, value in (("auto_exposure_method", unreal.AutoExposureMethod.AEM_MANUAL), ("auto_exposure_bias", EXPOSURE)):
        pp.set_editor_property("override_" + key, True)
        pp.set_editor_property(key, value)
    comp.set_editor_property("post_process_settings", pp)
    comp.set_editor_property("post_process_blend_weight", 1.0)
    log("set up, %d views" % len(VIEWS))
except Exception as e:
    log("SETUP ERROR %r" % e)

state = {"began": time.time(), "tick": 0, "i": 0, "step": 0, "mark": 0, "handle": None}


def place(i):
    cap.set_actor_location_and_rotation(VIEWS[i][1], unreal.MathLibrary.find_look_at_rotation(VIEWS[i][1], VIEWS[i][2]), False, False)
    comp.capture_scene()


def tick(_dt):
    try:
        state["tick"] += 1
        t = state["tick"]
        if time.time() - state["began"] < WARM and VIEWS:
            if t % 30 == 0:
                place((t // 30) % len(VIEWS))
            return
        if state["i"] >= len(VIEWS):
            unreal.unregister_slate_post_tick_callback(state["handle"])
            log("done")
            LOG.close()
            unreal.SystemLibrary.quit_editor()
            return
        if state["step"] == 0 or t - state["mark"] >= 40:
            if state["step"] == 2:
                unreal.RenderingLibrary.export_render_target(world, target, OUT, "ref_%s.png" % VIEWS[state["i"]][0])
                log("%s exported" % VIEWS[state["i"]][0])
                state["i"] += 1
                state["step"] = 0
                return
            place(state["i"])
            state["mark"] = t
            state["step"] += 1
    except Exception as e:
        log("TICK ERROR %r" % e)
        state["i"] = len(VIEWS)


state["handle"] = unreal.register_slate_post_tick_callback(tick)
