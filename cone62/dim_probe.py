#!/usr/bin/env python3
"""Does old bounce light linger along the bricks' edges when the light goes? Noon turned to midnight at once, the
bounce light alone, in the grey-box house's upper room and outside it (dim_<view>_<tenths of a second>.png)."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import ALL_ON  # noqa: E402

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "dim", timeout=900)
t = ed.tool
NOON = {"on": True, "hours": 13.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0}
try:
    t("new_scene")
    t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
    t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
    t("set_render_settings", ALL_ON)
    t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
    t("set_lighting", {"exposure": 1.0})
    t("set_render_settings", {"debug_view": "bounce_light"})
    for name, eye, at in (("up", [-3.0, 4.7, -14.5], [4.0, 4.0, -18.0]), ("out", [-14.0, 5.0, -2.0], [-4.0, 0.0, -14.0])):
        t("set_time", NOON)
        t("set_camera", {"position": eye, "look_at": at})
        time.sleep(9.0)
        t("capture_screenshot", {"max_width": 1920, "file_name": "dim_%s_before" % name})
        time.sleep(0.3)
        t("set_time", dict(NOON, hours=0.5))
        began = time.time()
        for s in (0.1, 0.3, 0.6, 1.0, 2.0, 5.0):
            time.sleep(max(0.0, began + s - time.time()))
            t("capture_screenshot", {"max_width": 1920, "file_name": "dim_%s_%02d" % (name, round(s * 10))})
            print("dim:", name, s, "taken at %.2f" % (time.time() - began), flush=True)
finally:
    ed.close()
print("DONE", flush=True)
