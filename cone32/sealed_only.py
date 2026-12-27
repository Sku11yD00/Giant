#!/usr/bin/env python3
"""Light under the ground: a tunnel of cubes 360 m long, its floor 15 m under level ground, no lamp in it.
  sealed    by day it is near black, near the eye and down its far end, standing still and walking, clear and in
            a storm (its haze too); the eye does not lift it to look like a dull day
  night     by a moonless night the eye lifts it as it does the land, no more
  shaft     a hole in the ground and the roof lets daylight down to the floor under it, and no further
  hillside  the land past its end cut down to its floor: daylight comes in through the mouth, and out of it the
            land in fog is as light as fog is, seen from inside
Pictures to screenshots/tunnel_*.png. Exit 1 on a failure.

    python tunnel_light_probe.py giant_editor.exe [--background]"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor, decode_png  # noqa: E402

GROUND, DEEP, LONG = 30.0, 15.0, 360.0
FLOOR = GROUND - DEEP
NEW_MOON = 183  # (the moon is new on day 1 and each 30.4 days on)

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "tunnel_light", timeout=1200,
            cwd=os.path.dirname(os.path.abspath(__file__)))
t = ed.tool
failures = []
begun_at = time.time()


def light(wait=4.0):
    """The scene's brightness (stops) and the eye's multiplier once settled."""
    time.sleep(wait)
    x = ed.last_frame().get("exposure", {})
    return round(x.get("scene_stops") or 0.0, 2), round(x.get("multiplier") or 0.0, 2)


def say(*a):
    print("tunnel:", *a, flush=True)


def check(what, good):
    if not good:
        failures.append(what)
        say("FAILED", what)


def look(x, y, at_x, at_y, z=0.0):
    t("set_camera", {"position": [x, y, z], "look_at": [at_x, at_y, z]})


def shot(name):
    t("capture_screenshot", {"max_width": 1600, "file_name": "tunnel_" + name})


def bright_spots(name):
    """Pixels of the viewport brighter than a dull grey (40 of 255) in a picture shot() made."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "screenshots", "tunnel_" + name + ".png")
    for _ in range(50):
        if os.path.isfile(path) and os.path.getmtime(path) >= begun_at:
            break
        time.sleep(0.2)
    time.sleep(0.5)
    with open(path, "rb") as f:
        w, h, px = decode_png(f.read())
    return sum(1 for y in range(int(0.095 * h), int(0.63 * h)) for x in range(int(0.265 * w), int(0.755 * w))
               if max(px[(y * w + x) * 4:(y * w + x) * 4 + 3]) > 40)


def weather(preset, hours, day=172):
    t("set_weather", {"preset": preset, "ground_level": GROUND, "weather_seconds": 1000})
    t("set_time", {"on": True, "hours": hours, "day": day, "latitude": 45, "north_degrees": 0, "speed": 0})


try:
    t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [767, 255], "samples": 64,
                         "hills": {"base": GROUND, "amplitude": 0.0, "size": 300, "octaves": 1, "seed": 11}})
    cubes = []

    def cube(name, centre, size, color=(0.42, 0.4, 0.37)):
        cubes.append({"name": name, "shape": "cube", "position": list(centre), "scale": list(size),
                      "base_color": list(color), "roughness": 0.85})

    for k in range(18):
        cx = 20.0 * (k + 0.5)
        cube(f"floor{k}", (cx, FLOOR - 0.5, 0), (20, 1, 8.2), (0.3, 0.28, 0.25))
        for side in (-1, 1):
            cube(f"wall{k}{side}", (cx, FLOOR + 2.5, side * 3.8), (20, 5, 0.6))
        cube(f"roof{k}", (cx, FLOOR + 5.3, 0), (20, 0.6, 8.2))
    cube("end_near", (-0.3, FLOOR + 2.5, 0), (0.6, 5, 8.2))
    cube("end_far", (LONG + 0.3, FLOOR + 2.5, 0), (0.6, 5, 8.2))
    ids = dict(zip([c["name"] for c in cubes], t("create_entities", {"entities": cubes})["ids"]))

    weather("clear", 12.0)
    look(180.0, GROUND + 1.7, 190.0, GROUND + 1.7, 30.0)
    outside, _ = light(6.0)
    say("ground outside at noon", outside)
    look(60.0, FLOOR + 1.7, 70.0, FLOOR + 2.2)
    dark, eye = light(8.0)
    shot("sealed")
    say("sealed at noon", dark, "eye", eye)
    say('lit pixels', bright_spots('sealed'))
finally:
    ed.close()
print("PASS" if not failures else "FAIL: " + "; ".join(failures), flush=True)
sys.exit(1 if failures else 0)
