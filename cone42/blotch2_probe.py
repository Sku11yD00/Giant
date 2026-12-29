#!/usr/bin/env python3
"""The grey-box house of thin walls, three views, 8 s after it is built (the light settles in 2)."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import ALL_ON, set_resolution  # noqa: E402

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "blotch2", timeout=900)
t = ed.tool
VIEWS = {"inside": ([-3.0, 1.7, -14.5], [4.0, 2.0, -18.0]), "upstairs": ([-3.0, 4.7, -14.5], [4.0, 4.0, -18.0]),
         "corner": ([-16.0, 9.0, -2.0], [0.0, 3.0, -16.0])}
try:
    set_resolution(ed, 3840, 2160)
    t("new_scene")
    t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
    t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
    t("set_render_settings", ALL_ON)
    t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
    t("set_camera", {"position": VIEWS["inside"][0], "look_at": VIEWS["inside"][1]})
    time.sleep(14.0)
    for name, (eye, at) in VIEWS.items():
        t("set_camera", {"position": eye, "look_at": at})
        time.sleep(3.0)
        t("capture_screenshot", {"max_width": 3840, "file_name": "blotch2_" + name})
        time.sleep(0.5)
        t("set_render_settings", {"debug_view": "bounce_light"})
        time.sleep(1.0)
        t("capture_screenshot", {"max_width": 3840, "file_name": "blotch2_" + name + "_bounce"})
        time.sleep(0.5)
        time.sleep(1.5)
        t("capture_screenshot", {"max_width": 3840, "file_name": "blotch2_" + name + "_bounce2"})
        time.sleep(0.5)
        t("set_render_settings", {"debug_view": "lit"})
    # How fast the room follows the day: 9 in the morning settled, then 3 in the afternoon at once.
    t("set_camera", {"position": VIEWS["inside"][0], "look_at": VIEWS["inside"][1]})
    t("set_render_settings", {"debug_view": "bounce_light"})
    t("set_time", {"on": True, "hours": 9.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    time.sleep(12.0)
    t("capture_screenshot", {"max_width": 3840, "file_name": "blotch2_day_before"})
    time.sleep(0.5)
    began = time.time()
    t("set_time", {"on": True, "hours": 15.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    for at in (0.5, 2.0, 5.0, 12.0):
        time.sleep(max(0.0, began + at - time.time()))
        t("capture_screenshot", {"max_width": 3840, "file_name": "blotch2_day_%03d" % round(at * 10)})
    time.sleep(0.5)
    t("set_render_settings", {"debug_view": "lit"})
    passes = ed.gpu_passes(30)
    print("blotch2: passes", {k: round(v, 3) for k, v in passes.items() if "gi" in k or "light" in k or "voxel" in k}, flush=True)
    gi = ed.last_frame().get("gi")
    print("blotch2: gi", gi, flush=True)
finally:
    ed.close()
print("DONE", flush=True)
