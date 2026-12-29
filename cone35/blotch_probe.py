#!/usr/bin/env python3
"""Blotchy bounce light in a house of thin kit walls (the building probe's grey-box house): the same views
after the light says it is settled, and seconds later; with smooth cones off, the bounce pass at full size,
and the bounce light alone. Pictures to screenshots/blotch_*.png.
    python blotch_probe.py giant_editor.exe"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import ALL_ON, set_resolution, settle  # noqa: E402

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "blotch", timeout=900)
t = ed.tool


def say(*a):
    print("blotch:", *a, flush=True)


def shot(name):
    t("capture_screenshot", {"max_width": 3840, "file_name": "blotch_" + name})
    f = ed.last_frame()
    say(name, "gi", f.get("gi"), "voxels pending", f.get("voxels", {}).get("pending"))
    time.sleep(0.4)


VIEWS = {"inside": ([-3.0, 1.7, -14.5], [4.0, 2.0, -18.0]), "upstairs": ([-3.0, 4.7, -14.5], [4.0, 4.0, -18.0]),
         "corner": ([-16.0, 9.0, -2.0], [0.0, 3.0, -16.0])}
try:
    say(set_resolution(ed, 3840, 2160))
    t("new_scene")
    t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
    t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
    t("set_render_settings", ALL_ON)
    house = t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
    say("house pieces", len(house.get("ids", [])))
    began = time.time()
    t("set_camera", {"position": VIEWS["inside"][0], "look_at": VIEWS["inside"][1]})
    _, ok = settle(ed, 1500)
    say("settled", ok, "after %.1f s" % (time.time() - began))
    shot("inside_settled")
    for wait in (5, 20):
        time.sleep(wait - (5 if wait == 20 else 0))
        shot("inside_plus%d" % wait)
    for name, (eye, at) in VIEWS.items():
        t("set_camera", {"position": eye, "look_at": at})
        time.sleep(4.0)
        shot(name + "_late")
        for view in ("bounce_light", "lighting"):
            try:
                t("set_render_settings", {"debug_view": view})
                time.sleep(1.5)
                shot(name + "_" + view)
            except RuntimeError as e:
                say("debug view", view, "refused:", e)
        t("set_render_settings", {"debug_view": "none"})
    t("set_camera", {"position": VIEWS["inside"][0], "look_at": VIEWS["inside"][1]})
    for name, on, off in (("sharp_cones", {"gi_smooth_cones": False}, {"gi_smooth_cones": True}),
                          ("full_bounce", {"half_size_bounce": False}, {"half_size_bounce": True}),
                          ("no_ao", {"ambient_occlusion": False}, {"ambient_occlusion": True}),
                          ("no_aa", {"antialiasing": False}, {"antialiasing": True})):
        t("set_render_settings", on)
        time.sleep(6.0)
        shot("inside_" + name)
        t("set_render_settings", off)
    # A small move of the camera: do the blotches stay on the wall or go with the eye?
    time.sleep(3.0)
    t("set_camera", {"position": [-2.6, 1.7, -14.3], "look_at": VIEWS["inside"][1]})
    time.sleep(5.0)
    shot("inside_moved")
finally:
    ed.close()
print("DONE", flush=True)
