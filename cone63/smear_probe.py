#!/usr/bin/env python3
"""Does bounce light trail behind what moves? In the grey-box house: a lamp switched off at night, a lamp
carried across the room, a giant walking past the windows by day. The bounce light alone, a picture at set
times after each (smear_<test>_<tenths of a second>.png, 1600 wide)."""
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402
from n2_gate import ALL_ON  # noqa: E402

folder = tempfile.TemporaryDirectory()
whole = os.path.join(folder.name, "person.glb").replace("\\", "/")
write_person(whole, detail=0.3)
ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "smear", timeout=900)
t = ed.tool
EYE, AT = [-3.0, 1.7, -14.5], [4.0, 2.0, -18.0]


def shots(test, began, times):
    for at in times:
        time.sleep(max(0.0, began + at - time.time()))
        t("capture_screenshot", {"max_width": 1600, "file_name": "smear_%s_%03d" % (test, round(at * 10))})
        print("smear:", test, at, "taken at %.2f" % (time.time() - began), flush=True)


try:
    t("new_scene")
    t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
    t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
    t("set_render_settings", ALL_ON)
    t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
    t("set_camera", {"position": EYE, "look_at": AT})
    t("set_lighting", {"exposure": 1.0})
    # 1. A giant (9 m) walks past the windows outside at 3 m/s, by day.
    t("set_time", {"on": True, "hours": 13.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    t("import_mesh", {"path": whole})
    giant = t("create_entity", {"name": "giant", "shape": "mesh", "mesh": whole, "position": [-40.0, 0.0, -24.0], "scale": [5.0, 5.0, 5.0],
                                "body": "none", "base_color": [0.6, 0.6, 0.6], "roughness": 0.8})["id"]
    t("set_render_settings", {"debug_view": "bounce_light"})
    time.sleep(14.0)
    t("capture_screenshot", {"max_width": 1600, "file_name": "smear_walk_before"})
    time.sleep(0.3)
    began = time.time()
    shot = {2.0: "020", 4.0: "040", 6.0: "060"}
    done = set()
    while True:
        now = time.time() - began
        if now > 8.0:
            break
        t("set_entity", {"id": giant, "position": [-12.0 + 3.0 * now, 0.0, -24.0]})
        for at, name in shot.items():
            if now >= at and at not in done:
                done.add(at)
                t("capture_screenshot", {"max_width": 1600, "file_name": "smear_walk_" + name})
                print("smear: walk", at, "taken at %.2f, giant at x %.1f" % (time.time() - began, -12.0 + 3.0 * now), flush=True)
    t("set_entity", {"id": giant, "position": [-200.0, 0.0, -24.0]})
    shots("gone", time.time(), (0.3, 1.0, 2.0, 5.0, 10.0))
    print("smear: gi", ed.last_frame().get("gi"), flush=True)
    # 2. Night: a lamp in the room, switched off.
    t("set_time", {"on": True, "hours": 0.5, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    lamp = t("create_entity", {"name": "lamp", "shape": "sphere", "position": [0.0, 2.2, -16.0], "scale": [0.2, 0.2, 0.2], "base_color": [1, 1, 1],
                               "lamp": {"on": True, "intensity": 60.0, "range": 20.0, "color": [1.0, 0.8, 0.6], "source_radius": 0.1}})["id"]
    time.sleep(12.0)
    t("capture_screenshot", {"max_width": 1600, "file_name": "smear_lamp_on"})
    time.sleep(0.3)
    # 3. The lamp carried 6 m across the room in 2 s.
    began = time.time()
    while time.time() - began < 2.0:
        t("set_entity", {"id": lamp, "position": [-3.0 + 3.0 * (time.time() - began), 2.2, -16.0]})
    t("set_entity", {"id": lamp, "position": [3.0, 2.2, -16.0]})
    shots("carried", time.time(), (0.1, 0.5, 1.0, 2.0, 5.0, 10.0))
    t("set_entity", {"id": lamp, "lamp": {"on": False}})
    shots("off", time.time(), (0.1, 0.5, 1.0, 2.0, 5.0))
    t("set_render_settings", {"debug_view": "lit"})
finally:
    ed.close()
    folder.cleanup()
print("DONE", flush=True)
