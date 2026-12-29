#!/usr/bin/env python3
"""Light on characters under the ground: a sealed hall 24 m square and 12 m high, its floor 30 m under level
ground, a person standing in its middle and a giant five times as tall beside (skinned: not in the voxel world,
and all but their feet over a metre from every wall).
  unlit    with no lamp the person is as dark as the hall, at noon outside
  lamp     a lamp in a nook of screens lights the walls and they the person: seen, and in the lamp's warm colour
  cost     the giant filling the view: what the bounce light pass takes
Pictures to screenshots/cave_*.png. Exit 1 on a failure.

    python cave_light_probe.py giant_editor.exe [--background]"""
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor, decode_png  # noqa: E402
from gate_person import write_person  # noqa: E402

GROUND, FLOOR, SIDE, HIGH = 40.0, 10.0, 24.0, 12.0
HERE = os.path.dirname(os.path.abspath(__file__))

folder = tempfile.TemporaryDirectory()
whole = os.path.join(folder.name, "person.glb").replace("\\", "/")
write_person(whole, detail=0.3)
ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "cave_light", timeout=900, cwd=HERE)
t = ed.tool
failures = []
begun_at = time.time()


def say(*a):
    print("cave:", *a, flush=True)


def check(what, good):
    if not good:
        failures.append(what)
        say("FAILED", what)


def seen(name, eye, at, wait=7.0):
    """A picture from `eye` toward `at`; (pixels of the viewport brighter than a dull grey, the mean colour of
    its middle: what stands at `at`), and the scene's brightness in stops."""
    t("set_camera", {"position": list(eye), "look_at": list(at)})
    time.sleep(wait)
    t("capture_screenshot", {"max_width": 1600, "file_name": "cave_" + name})
    path = os.path.join(HERE, "screenshots", "cave_" + name + ".png")
    for _ in range(50):
        if os.path.isfile(path) and os.path.getmtime(path) >= begun_at:
            break
        time.sleep(0.2)
    time.sleep(0.5)
    with open(path, "rb") as f:
        w, h, px = decode_png(f.read())
    x0, x1, y0, y1 = int(0.265 * w), int(0.755 * w), int(0.095 * h), int(0.63 * h)
    bright = sum(1 for y in range(y0, y1) for x in range(x0, x1) if max(px[(y * w + x) * 4:(y * w + x) * 4 + 3]) > 40)
    cx, cy = (x0 + x1) // 2, (y0 + y1) // 2
    box = [px[(y * w + x) * 4:(y * w + x) * 4 + 3] for y in range(cy - 12, cy + 12) for x in range(cx - 8, cx + 8)]
    middle = [round(sum(p[k] for p in box) / len(box), 1) for k in range(3)]
    side = [px[(y * w + x) * 4:(y * w + x) * 4 + 3] for y in range(cy - 12, cy + 12) for x in range(x0 + 20, x0 + 36)]
    beside = [round(sum(p[k] for p in side) / len(side), 1) for k in range(3)]
    stops = ed.last_frame().get("exposure", {}).get("scene_stops")
    say(name, "bright pixels", bright, "middle", middle, "the wall beside", beside, "stops", stops)
    return bright, middle


try:
    t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 64,
                         "hills": {"base": GROUND, "amplitude": 0.0, "size": 300, "octaves": 1, "seed": 11}})
    grey = [0.42, 0.4, 0.37]
    half = SIDE / 2
    walls = [("floor", [0, FLOOR - 0.5, 0], [SIDE + 2, 1, SIDE + 2]), ("roof", [0, FLOOR + HIGH + 0.5, 0], [SIDE + 2, 1, SIDE + 2])]
    walls += [(f"wall{k}", [a * (half + 0.5), FLOOR + HIGH / 2, b * (half + 0.5)], [1 if a else SIDE + 2, HIGH, 1 if b else SIDE + 2])
              for k, (a, b) in enumerate(((1, 0), (-1, 0), (0, 1), (0, -1)))]
    # The lamp's nook: two screens 4 m high between it and the hall, so only the roof's and walls' light reaches the two.
    walls += [("screen", [8.5, FLOOR + 2.0, 8.0], [7.0, 4.0, 0.3]), ("screen_side", [5.15, FLOOR + 2.0, 10.0], [0.3, 4.0, 4.0])]
    t("create_entities", {"entities": [{"name": n, "shape": "cube", "position": c, "scale": s, "base_color": grey, "roughness": 0.85}
                                       for n, c, s in walls]})
    t("import_mesh", {"path": whole})
    t("create_entities", {"entities": [
        {"name": "person", "shape": "mesh", "mesh": whole, "position": [0.0, FLOOR, 0.0], "body": "none", "rotation": {"yaw": 180},
         "base_color": [0.6, 0.6, 0.6], "roughness": 0.8},
        {"name": "giant", "shape": "mesh", "mesh": whole, "position": [-6.0, FLOOR, -5.0], "scale": [5.0, 5.0, 5.0], "body": "none",
         "rotation": {"yaw": 90}, "base_color": [0.6, 0.6, 0.6], "roughness": 0.8}]})
    t("set_weather", {"preset": "clear", "ground_level": GROUND, "weather_seconds": 1000})
    t("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    t("set_lighting", {"exposure": 1.0})
    chest = (0.0, FLOOR + 1.3, 0.0)
    bright, middle = seen("unlit", (0.0, FLOOR + 1.5, -3.0), chest, wait=10.0)
    check(f"unlit: {bright} bright pixels in a hall with no light (20 at most)", bright <= 20)
    check(f"unlit: the person's chest is {middle} of 255 (8 at most)", max(middle) <= 8.0)
    seen("unlit_giant", (4.0, FLOOR + 5.0, -5.0), (-6.0, FLOOR + 5.0, -5.0))
    t("create_entity", {"name": "lamp", "shape": "sphere", "position": [9.0, FLOOR + 1.5, 10.0], "scale": [0.2, 0.2, 0.2],
                        "base_color": [1, 1, 1],
                        "lamp": {"on": True, "intensity": 200.0, "range": 30.0, "color": [1.0, 0.7, 0.4], "source_radius": 0.1,
                                 "shadows": True}})
    bright, middle = seen("lamp", (0.0, FLOOR + 1.5, -3.0), chest, wait=10.0)
    check(f"lamp: the person's chest, lit by the walls alone, is {middle} of 255 (2 at least, red over blue)",
          middle[0] >= 2.0 and middle[0] > middle[2])
    seen("lamp_side", (-3.0, FLOOR + 1.5, 0.0), chest)
    seen("lamp_giant", (4.0, FLOOR + 5.0, -5.0), (-6.0, FLOOR + 5.0, -5.0))
    # The dearest there is: the giant's chest filling the view, every pixel of it far from the walls.
    t("set_camera", {"position": [-3.5, FLOOR + 6.5, -5.0], "look_at": [-6.0, FLOOR + 6.5, -5.0]})
    time.sleep(4.0)
    passes = ed.gpu_passes(30)
    window = t("get_engine_info").get("window", {})
    say("cost with the giant filling the view: bounce light %.3f ms; window %s x %s" %
        (passes.get("bounce light", 0.0), window.get("pixel_width"), window.get("pixel_height")))
    t("capture_screenshot", {"max_width": 1600, "file_name": "cave_cost"})
    time.sleep(1.0)
    check("cost: the bounce light pass takes %.3f ms (1.5 at most)" % passes.get("bounce light", 0.0),
          passes.get("bounce light", 0.0) < 1.5)
finally:
    ed.close()
    folder.cleanup()
print("PASS" if not failures else "FAIL: " + "; ".join(failures), flush=True)
sys.exit(1 if failures else 0)
