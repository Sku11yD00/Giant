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
    lit = [(x, y, *px[(y * w + x) * 4:(y * w + x) * 4 + 3]) for y in range(int(0.095 * h), int(0.63 * h))
           for x in range(int(0.265 * w), int(0.755 * w)) if max(px[(y * w + x) * 4:(y * w + x) * 4 + 3]) > 40]
    if lit:
        say(name, "lit pixels (x y r g b):", "; ".join(" ".join(str(v) for v in p) for p in lit[:60]))
    return len(lit)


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
    check(f"sealed: {dark} stops, {outside} outside (8 stops under wanted)", dark < outside - 8.0)
    # (Its far part too: the average says nothing of a few lit bars there.)
    spots = bright_spots("sealed")
    say("sealed: bright spots", spots, "pixels")
    check(f"sealed: {spots} pixels of it are lit (20 at most)", spots <= 20)
    check(f"sealed: the eye lifts it {eye} times by day (13 at most)", eye < 13.0)
    begun = time.perf_counter()
    most = -99.0
    while (gone := (time.perf_counter() - begun) * 8.0) < 160.0:
        look(60.0 + gone, FLOOR + 1.7, 70.0 + gone, FLOOR + 2.2)
        time.sleep(0.05)
        most = max(most, ed.last_frame().get("exposure", {}).get("scene_stops") or -99.0)
    say("walking it, at most", round(most, 2))
    check(f"walking: {most:.2f} stops, {outside} outside", most < outside - 7.0)
    look(60.0, FLOOR + 1.7, 70.0, FLOOR + 2.2)
    for preset in ("storm", "blizzard", "fog"):
        weather(preset, 12.0)
        s, eye = light(6.0)
        shot(preset)
        say(preset, s, "eye", eye)
        check(f"{preset}: {s} stops in the tunnel, {outside} outside on a clear day", s < outside - 7.5 and eye < 13.0)
    weather("clear", 0.5, NEW_MOON)
    s, eye = light(8.0)
    look(180.0, GROUND + 1.7, 190.0, GROUND + 1.7, 30.0)
    land, land_eye = light(8.0)
    shot("night_land")
    say("night", s, "eye", eye, "the land", land, "eye", land_eye)
    check(f"night: the land is lifted {land_eye} times only", land_eye > 20.0)

    # A hole 6 m wide in the ground at x = 170, its roof piece gone, walls round the shaft.
    weather("clear", 12.0)
    t("sculpt_terrain", {"op": "hole", "points": [[170.0, 0.0]], "radius": 4.0})
    t("delete_entities", {"ids": [ids["roof8"]]})
    high = DEEP - 5.0
    shaft = []
    for name, c, size in (("a", (165.0, 0.0), (10.0, 8.2)), ("b", (178.0, 0.0), (4.0, 8.2))):
        shaft.append({"name": "lid_" + name, "shape": "cube", "position": [c[0], FLOOR + 5.3, c[1]],
                      "scale": [size[0], 0.6, size[1]], "base_color": [0.42, 0.4, 0.37]})
    for name, c, size in (("w", (169.7, 0.0), (0.6, 6.6)), ("e", (176.3, 0.0), (0.6, 6.6)),
                          ("n", (173.0, 3.3), (7.2, 0.6)), ("s", (173.0, -3.3), (7.2, 0.6))):
        shaft.append({"name": "shaft_" + name, "shape": "cube", "position": [c[0], FLOOR + 5.0 + high / 2, c[1]],
                      "scale": [size[0], high, size[1]], "base_color": [0.42, 0.4, 0.37]})
    t("create_entities", {"entities": shaft})
    look(173.0, FLOOR + 1.7, 173.5, FLOOR)
    under, _ = light(8.0)
    look(150.0, FLOOR + 1.7, 173.0, FLOOR + 1.0)
    light(2.0)
    shot("shaft")
    look(60.0, FLOOR + 1.7, 50.0, FLOOR + 1.7)
    away, _ = light(6.0)
    say("shaft: the floor under it", under, "100 m off, looking away", away)
    check(f"shaft: the floor under it {under} stops, {away} far off", under > away + 1.5)

    # The land past its far end cut down to a metre under its floor, the end open.
    t("sculpt_terrain", {"op": "flatten", "height": FLOOR - 1.0, "strength": 1.0, "falloff": 0.05, "radius": 60.0,
                         "points": [[LONG + 62.0, -190.0], [LONG + 62.0, 190.0], [LONG + 160.0, 190.0], [LONG + 160.0, -190.0],
                                    [LONG + 260.0, -190.0], [LONG + 260.0, 190.0], [LONG + 340.0, 190.0], [LONG + 340.0, -190.0]]})
    # (Its slope down passes right in front of the end: a hole in it there, as any mouth in a hillside
    # needs, the cutting's floor and walls in its place. Whole, it was a lid on the tunnel, seen through
    # from behind and dark: this probe's own fault, PC 2026-12-26.)
    t("sculpt_terrain", {"op": "hole", "points": [[LONG + 4.0, 0.0]], "radius": 5.0})
    t("create_entities", {"entities": [
        {"name": "cutting_" + name, "shape": "cube", "position": c, "scale": size, "base_color": [0.42, 0.4, 0.37]}
        for name, c, size in (("floor", [LONG + 5.0, FLOOR - 0.5, 0.0], [10.0, 1.0, 13.0]),
                              ("left", [LONG + 5.0, FLOOR + DEEP / 2, -5.1], [10.0, DEEP, 3.0]),
                              ("right", [LONG + 5.0, FLOOR + DEEP / 2, 5.1], [10.0, DEEP, 3.0]),
                              ("over", [LONG + 0.3, GROUND - (DEEP - 5.6) / 2, 0.0], [0.6, DEEP - 5.6, 8.2]))]})
    t("delete_entities", {"ids": [ids["end_far"]]})
    # (Straight down at the floor: looking in, most of the view is the dark further on.)
    look(LONG - 6.0, FLOOR + 1.7, LONG - 6.05, FLOOR)
    near, _ = light(8.0)
    look(LONG - 12.0, FLOOR + 1.7, LONG - 12.05, FLOOR)
    mouth, _ = light(4.0)
    shot("mouth_floor")
    say("hillside: the floor 6 m inside its mouth", near, "12 m", mouth)
    # (A path tracer's answer for this very mouth, cutting and all: 5.5 stops under outside on the floor 6 m in,
    # 7.4 at 12 m. A stop and three quarters either way: the ground's colour and the sky's share are its guesses.)
    check(f"hillside: the floor 6 m in {near} stops, {outside} outside", outside - 7.25 < near < outside - 3.75)
    check(f"hillside: the floor 12 m in {mouth} stops, {outside} outside", outside - 9.15 < mouth < outside - 5.65)
    look(LONG - 30.0, FLOOR + 1.7, LONG, FLOOR + 1.7)
    say("looking out", light(5.0))
    shot("looking_out")
    weather("fog", 12.0)
    say("looking out in fog", light(6.0))
    shot("looking_out_fog")
finally:
    ed.close()
print("PASS" if not failures else "FAIL: " + "; ".join(failures), flush=True)
sys.exit(1 if failures else 0)
