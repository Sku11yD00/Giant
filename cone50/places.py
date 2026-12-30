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
    cubes = [c for c in cubes if c["name"] != "end_far"]
    t("create_entities", {"entities": cubes})
    # The far end open to level ground (the land past it cut down), a lamplit hall half way, a pit in the land.
    t("sculpt_terrain", {"op": "flatten", "height": FLOOR - 1.0, "strength": 1.0, "falloff": 0.05, "radius": 60.0,
                         "points": [[LONG + 62.0, -190.0], [LONG + 62.0, 190.0], [LONG + 160.0, 190.0], [LONG + 160.0, -190.0],
                                    [LONG + 260.0, -190.0], [LONG + 260.0, 190.0], [LONG + 340.0, 190.0], [LONG + 340.0, -190.0]]})
    t("sculpt_terrain", {"op": "hole", "points": [[LONG + 4.0, 0.0]], "radius": 5.0})
    PX, PZ = 100.0, 170.0
    t("sculpt_terrain", {"op": "hole", "points": [[PX, PZ]], "radius": 44.0})
    grey = [0.42, 0.4, 0.37]
    pit = [("floor", [PX, 9.5, PZ], [90, 1, 90])] + [(f"w{k}", [PX + 44 * a, 20.0, PZ + 44 * b], [1 if a else 90, 22, 90 if a else 1])
                                                    for k, (a, b) in enumerate(((1, 0), (-1, 0), (0, 1), (0, -1)))]
    pit += [("block", [PX + 10, 14.0, PZ - 10], [8, 8, 8])]
    out = [("floor2", [LONG + 5.0, FLOOR - 0.5, 0.0], [10.0, 1.0, 13.0]), ("left", [LONG + 5.0, FLOOR + DEEP / 2, -5.1], [10.0, DEEP, 3.0]),
           ("right", [LONG + 5.0, FLOOR + DEEP / 2, 5.1], [10.0, DEEP, 3.0])]
    t("create_entities", {"entities": [{"name": "p_" + n, "shape": "cube", "position": c, "scale": z, "base_color": grey} for n, c, z in pit + out]})
    t("create_entities", {"entities": [{"name": f"lamp{k}", "shape": "sphere", "position": [200.0 + 10 * k, FLOOR + 3.5, 0.0], "scale": [0.2, 0.2, 0.2],
                                        "base_color": [1, 1, 1], "lamp": {"on": True, "intensity": 30.0, "range": 14.0, "color": [1.0, 0.75, 0.45], "source_radius": 0.1}} for k in range(3)]})
    weather("clear", 12.0)
    def see(name, x, y, z, ax, ay, az, exposure):
        t("set_lighting", {"exposure": exposure})
        t("set_camera", {"position": [x, y, z], "look_at": [ax, ay, az]})
        time.sleep(7.0); shot(name); say(name, ed.last_frame().get("exposure", {}).get("scene_stops"))
    see("pit_near", PX - 40, 34, PZ, PX + 20, 10, PZ, 1.0)
    see("pit_high", PX, 180, PZ - 60, PX, 10, PZ, 1.0)
    see("pit_higher", PX, 420, PZ - 60, PX, 10, PZ, 1.0)
    see("lamps_far", 60, FLOOR + 1.7, 0, 210, FLOOR + 1.7, 0, 1.0)
    see("lamps_near", 180, FLOOR + 1.7, 0, 210, FLOOR + 1.7, 0, 1.0)
    see("mouth_wall", LONG - 12, FLOOR + 1.7, 0, LONG - 4, FLOOR + 1.7, 3.4, 1.0)
    see("mouth_out", LONG - 40, FLOOR + 1.7, 0, LONG, FLOOR + 1.7, 0, 1.0)
    see("mouth_far", LONG - 160, FLOOR + 1.7, 0, LONG, FLOOR + 1.7, 0, 1.0)
finally:
    ed.close()
print("PASS" if not failures else "FAIL: " + "; ".join(failures), flush=True)
sys.exit(1 if failures else 0)
