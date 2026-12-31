#!/usr/bin/env python3
"""A hip roof's corner from inside: the pale spot, and which light it is."""
import os, shutil, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import ALL_ON, set_resolution, settle
from building_probe import write_pictured_folder
ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "hip", timeout=900)
t = ed.tool
folder = tempfile.mkdtemp(prefix="giant_hip_")
try:
    set_resolution(ed, 3840, 2160)
    t("new_scene")
    t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
    t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
    t("set_render_settings", ALL_ON)
    write_pictured_folder(folder)
    t("make_building_set", {"name": "pictured kit", "folder": folder.replace("\\", "/")})
    t("build_building", {"set": "pictured kit", "points": [[-30, 0, 60], [-18, 0, 60], [-18, 0, 66], [-30, 0, 66]], "roof": "hip"})
    for name, eye, at in (("far", [-25.0, 1.7, 64.5], [-21.0, 3.1, 60.0]), ("near", [-20.2, 2.2, 62.0], [-18.2, 3.2, 60.2])):
        t("set_camera", {"position": eye, "look_at": at})
        settle(ed, 1500)
        for view in ("lit", "bounce_light", "diffuse_light", "specular_light", "voxels"):
            t("set_render_settings", {"debug_view": view})
            ed.hover(30)
            t("capture_screenshot", {"max_width": 3840, "file_name": "hip_%s_%s" % (name, view)})
        t("set_render_settings", {"debug_view": "lit"})
    print("hip: gi", ed.last_frame().get("gi"), flush=True)
finally:
    ed.close()
    shutil.rmtree(folder, ignore_errors=True)
print("DONE", flush=True)
