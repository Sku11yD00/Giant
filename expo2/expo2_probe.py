#!/usr/bin/env python3
"""The bright part kept from burning (exposure_bright), off against on, in each view: what the meter read
(scene_stops, bright_stops, the 64 bins), the multiplier, and a picture each (expo2_<view>_off.png, _on.png).
python expo2_probe.py <giant_editor.exe> wood <tree.assembly> | house"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import ALL_ON

ed = Editor(os.path.abspath(sys.argv[1]), ["--muted", "--background"], "expo2", timeout=900)
t = ed.tool


def view(name, eye=None, at=None, settle=5.0):
    if eye is not None:
        t("set_camera", {"position": eye, "look_at": at})
    for on in (False, True):
        t("set_render_settings", {"auto_exposure": True, "exposure_bright": on})
        time.sleep(settle)
        e = ed.last_frame().get("exposure")
        print("expo2:", name, "on" if on else "off", json.dumps(e), flush=True)
        t("capture_screenshot", {"max_width": 1920, "file_name": "expo2_%s_%s" % (name, "on" if on else "off")})


try:
    t("new_scene")
    if sys.argv[2] == "wood":
        t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 32,
                             "hills": {"base": 10, "amplitude": 0.0, "size": 500, "octaves": 1, "seed": 5}})
        t("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
        t("set_render_settings", ALL_ON)
        y = t("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0]
        view("bare", [0.0, y + 1.7, 0.0], [8.0, y + 0.4, 8.0])
        print("expo2: strewn", json.dumps(t("scatter_asset", {"path": sys.argv[3].replace("\\", "/"), "wait": True}))[:300], flush=True)
        print("expo2: layers", json.dumps(t("get_scatter"))[:600], flush=True)
        until = time.time() + 40.0
        while t("get_textures").get("pending") and time.time() < until:
            time.sleep(1.0)
        time.sleep(8.0)
        view("wood_ground", [0.0, y + 1.7, 0.0], [8.0, y + 0.4, 8.0])
        view("wood_level", [0.0, y + 1.7, 0.0], [20.0, y + 1.7, 20.0])
        view("wood_up", [0.0, y + 1.7, 0.0], [6.0, y + 9.0, 6.0])
        view("wood_above", [0.0, y + 60.0, 0.0], [20.0, y, 20.0])
        t("set_camera", {"position": [0.0, y + 1.7, 0.0], "look_at": [20.0, y + 1.0, 20.0]})
        for hours in (7.0, 10.0, 16.0, 18.7, 23.0):
            t("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
            time.sleep(4.0)
            view("wood_h%d" % int(hours * 10))
    else:
        t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
        t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
        t("set_render_settings", ALL_ON)
        t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
        t("set_time", {"on": True, "hours": 13.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
        view("room", [-3.0, 1.7, -14.5], [4.0, 2.0, -18.0], settle=12.0)
        view("room_window_near", [1.0, 1.7, -16.0], [4.0, 1.6, -18.0])
        view("room_wall", [0.0, 1.7, -16.0], [-4.0, 1.2, -13.0])
        view("room_up", [-3.0, 4.7, -14.5], [4.0, 5.0, -18.0])
        view("outside", [14.0, 6.0, -2.0], [0.0, 3.0, -16.0])
        view("door_in", [0.0, 1.7, -8.0], [0.0, 1.7, -16.0])
        view("door_out", [0.0, 1.7, -15.0], [0.0, 1.7, 0.0])
        lamp = t("create_entity", {"name": "lamp", "shape": "sphere", "position": [-2.0, 2.4, -15.0], "scale": [0.2, 0.2, 0.2], "base_color": [1, 1, 1],
                                   "lamp": {"on": True, "intensity": 60.0, "range": 20.0, "color": [1.0, 0.8, 0.6], "source_radius": 0.1}})
        print("expo2: lamp", json.dumps(lamp)[:200], flush=True)
        view("room_lamp_day", [-3.0, 1.7, -14.5], [4.0, 2.0, -18.0], settle=8.0)
        t("set_time", {"on": True, "hours": 23.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
        view("room_lamp_night", settle=10.0)
        view("outside_night", [14.0, 6.0, -2.0], [0.0, 3.0, -16.0])
    print("DONE", flush=True)
finally:
    ed.close()
