#!/usr/bin/env python3
"""The grey-box house, indoors under the roof line: the gable wall the modular thread saw sky-coloured cells on, and
the usual views to see nothing else changed. 4K."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import ALL_ON, set_resolution  # noqa: E402

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "gable", timeout=900)
t = ed.tool
VIEWS = {"gable": ([-5.0, 4.7, -13.5], [5.0, 4.5, -19.0]), "gable_near": ([0.0, 4.7, -15.0], [5.0, 5.2, -19.0])}
try:
    set_resolution(ed, 3840, 2160)
    t("new_scene")
    t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
    t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
    t("set_render_settings", ALL_ON)
    t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
    t("set_camera", {"position": VIEWS["gable"][0], "look_at": VIEWS["gable"][1]})
    time.sleep(14.0)
    for name, (eye, at) in VIEWS.items():
        t("set_camera", {"position": eye, "look_at": at})
        time.sleep(3.0)
        t("capture_screenshot", {"max_width": 3840, "file_name": "gable_" + name})
        t("set_render_settings", {"debug_view": "bounce_light"})
        time.sleep(1.0)
        t("capture_screenshot", {"max_width": 3840, "file_name": "gable_" + name + "_bounce"})
        t("set_render_settings", {"debug_view": "lit"})
finally:
    ed.close()
print("DONE", flush=True)
