#!/usr/bin/env python3
"""The dark smears at the foot of the grey-box house's walls: lit, without ambient occlusion, and the bounce light alone."""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import ALL_ON, set_resolution
ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "foot", timeout=300); t = ed.tool
try:
    set_resolution(ed, 3840, 2160); t("new_scene")
    t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
    t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9}); t("set_render_settings", ALL_ON)
    t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
    t("set_camera", {"position": [-3.0, 1.7, -14.5], "look_at": [4.0, 0.9, -18.0]}); time.sleep(float(os.environ.get("FOOT_WAIT", "12")))
    def shot(n): time.sleep(1.5); t("capture_screenshot", {"max_width": 3840, "file_name": "foot_" + n})
    shot("lit"); t("set_render_settings", {"ambient_occlusion": False}); shot("no_ao"); t("set_render_settings", {"ambient_occlusion": True})
    for v in ("bounce_light", "diffuse_light", "voxels"):
        t("set_render_settings", {"debug_view": v}); shot(v)
finally: ed.close()
print("DONE", flush=True)
