#!/usr/bin/env python3
"""The grey-box house of thin walls, at three places on the voxel grid, two rooms each: how even the bounce light is."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import ALL_ON, set_resolution  # noqa: E402

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "even", timeout=900)
t = ed.tool
SHIFTS = [0.0, 0.07, 0.17] # up: the rooms are laid out by x and z
VIEWS = {"inside": ([-3.0, 1.7, -14.5], [4.0, 2.0, -18.0]), "upstairs": ([-3.0, 4.7, -14.5], [4.0, 4.0, -18.0])}
WAIT = float(os.environ.get("EVEN_WAIT", "12"))
try:
    for k, dy in enumerate(SHIFTS):
        set_resolution(ed, 3840, 2160)
        t("new_scene")
        t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
        t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
        t("set_render_settings", ALL_ON)
        t("add_grey_box_building", {"position": [0.0, 6.0 + dy, -16.0]})
        for name, (eye, at) in VIEWS.items():
            t("set_camera", {"position": [eye[0], eye[1] + dy, eye[2]], "look_at": [at[0], at[1] + dy, at[2]]})
            time.sleep(WAIT if name == "inside" else 4.0)
            t("capture_screenshot", {"max_width": 3840, "file_name": "even_%s_%d" % (name, k)})
    print("even: passes", {k: round(v, 3) for k, v in ed.gpu_passes(60).items() if "gi" in k or "light" in k or "voxel" in k}, flush=True)
    print("even: gi", ed.last_frame().get("gi"), ed.last_frame().get("voxels"), flush=True)
finally:
    ed.close()
print("DONE", flush=True)
