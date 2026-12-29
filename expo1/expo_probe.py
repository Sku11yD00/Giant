#!/usr/bin/env python3
"""What auto exposure meters in a view, and how far its bright part lies over the mean: each view once with auto
exposure (the scene_stops it read, the picture), then at fixed exposures two stops apart with the linear tone
mapper, to put the view's light together again from the pictures (expo_<view>_auto.png, expo_<view>_e<n>.png).
python expo_probe.py <giant_editor.exe> wood <tree.assembly> | house"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    from chop_probe import ALL_ON, Editor
except ImportError:
    from gate_common import Editor
    from n2_gate import ALL_ON

ed = Editor(os.path.abspath(sys.argv[1]), ["--muted", "--background"], "expo", timeout=900)
t = ed.tool


def wait(seconds):
    time.sleep(seconds)


def view(name, eye, at, settle=6.0):
    t("set_camera", {"position": eye, "look_at": at})
    t("set_render_settings", {"auto_exposure": True, "tone_mapper": "aces"})
    t("set_lighting", {"exposure": 1.0})
    wait(settle)
    s = t("get_render_settings")
    f = ed.last_frame()
    print("expo:", name, "auto", json.dumps(f.get("exposure")), "max", s.get("exposure_max"), flush=True)
    t("capture_screenshot", {"max_width": 1920, "file_name": "expo_%s_auto" % name})
    t("set_render_settings", {"auto_exposure": False, "tone_mapper": "linear", "bloom": False})
    for n in range(-2, 4):  # exposures 1/16 to 64 in steps of two stops (the editor allows at most 100)
        e = 2.0 ** (2 * n)
        t("set_lighting", {"exposure": e})
        wait(0.4)
        t("capture_screenshot", {"max_width": 1920, "file_name": "expo_%s_e%d" % (name, n + 2)})
    t("set_lighting", {"exposure": 1.0})
    t("set_render_settings", {"auto_exposure": True, "tone_mapper": "aces", "bloom": True})


try:
    t("new_scene")
    if sys.argv[2] == "wood":
        t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 32,
                             "hills": {"base": 10, "amplitude": 0.0, "size": 500, "octaves": 1, "seed": 5}})
        t("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
        t("set_render_settings", ALL_ON)
        y = t("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0]
        view("bare", [0.0, y + 1.7, 0.0], [8.0, y + 0.4, 8.0])
        print("expo: strewn", json.dumps(t("scatter_asset", {"path": sys.argv[3].replace("\\", "/"), "wait": True}))[:300], flush=True)
        until = time.time() + 40.0
        while t("get_textures").get("pending") and time.time() < until:
            wait(1.0)
        wait(8.0)
        view("wood_ground", [0.0, y + 1.7, 0.0], [8.0, y + 0.4, 8.0])
        view("wood_level", [0.0, y + 1.7, 0.0], [20.0, y + 1.7, 20.0])
        view("wood_up", [0.0, y + 1.7, 0.0], [6.0, y + 9.0, 6.0])
        view("wood_above", [0.0, y + 60.0, 0.0], [20.0, y, 20.0])
    else:
        t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
        t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
        t("set_render_settings", ALL_ON)
        t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
        t("set_time", {"on": True, "hours": 13.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
        view("room", [-3.0, 1.7, -14.5], [4.0, 2.0, -18.0], settle=14.0)
        view("room_window_near", [1.0, 1.7, -16.0], [4.0, 1.6, -18.0])
        view("room_wall", [0.0, 1.7, -16.0], [-4.0, 1.2, -13.0])
        view("room_up", [-3.0, 4.7, -14.5], [4.0, 5.0, -18.0])
        view("outside", [14.0, 6.0, -2.0], [0.0, 3.0, -16.0])
        view("door_in", [0.0, 1.7, -8.0], [0.0, 1.7, -16.0])
finally:
    ed.close()
print("DONE", flush=True)
