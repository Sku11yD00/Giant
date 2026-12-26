#!/usr/bin/env python3
"""The weather's haze indoors: in fog and a blizzard, by day and by a full moon, each place with the haze kept out
of closed rooms (render setting weather_cover), let in, and with none at all.
  room      a closed house is as clear and as dark as with no haze; let in, it glows with the sky's light
  window    the same with a window: the haze outside it stays
  open, porch, street, wood   as hazy as ever
  zone      the same with the fog a weather zone's: a room in it, the open, and the zone seen from outside
  walk      in through a door, and past the house: no jump in the picture's light from one step to the next
Pictures to screenshots/haze_*.png, and the pass's cost. Exit 1 on a failure.

    python indoor_haze_probe.py giant_editor.exe [--background]"""
import math
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import chop_probe  # noqa: E402
from gate_common import Editor  # noqa: E402

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "indoor_haze", timeout=1200,
            cwd=os.path.dirname(os.path.abspath(__file__)))
t = ed.tool
failures = []
G = 10.0


def say(*a):
    print("haze:", *a, flush=True)


def check(what, good):
    if not good:
        failures.append(what)
        say("FAILED", what)


def stops():
    return ed.last_frame().get("exposure", {}).get("scene_stops") or 0.0


def look(pos, at):
    t("set_camera", {"position": list(pos), "look_at": list(at)})


def weather(preset, haze=True):
    args = {"preset": preset, "ground_level": G, "weather_seconds": 1000}
    t("set_weather", args)
    if not haze:
        t("set_weather", {"fog_density": 0.0, "precipitation": 0.0})


def cube(x, y, z, sx, sy, sz, color=(0.62, 0.6, 0.56)):
    return {"shape": "cube", "position": [x, G + y, z], "scale": [sx, sy, sz], "base_color": list(color), "roughness": 0.85}


def house(x, z, door=False, window=False, half=2.5, tall=2.8, w=0.25):
    """A house of 0.25 m walls, 5 m square inside; its door 1 m wide in the -Z wall, its window in the +X one."""
    out = [cube(x, 0.05, z, 2 * half + 2 * w, 0.2, 2 * half + 2 * w), cube(x, tall + w / 2, z, 2 * half + 1, w, 2 * half + 1),
           cube(x - half - w / 2, tall / 2, z, w, tall, 2 * half + 2 * w), cube(x, tall / 2, z + half + w / 2, 2 * half, tall, w)]
    if door:
        side = half - 0.5
        out += [cube(x + s * (0.5 + side / 2), tall / 2, z - half - w / 2, side, tall, w) for s in (-1, 1)]
        out.append(cube(x, (2.1 + tall) / 2, z - half - w / 2, 1.0, tall - 2.1, w))
    else:
        out.append(cube(x, tall / 2, z - half - w / 2, 2 * half, tall, w))
    wall = x + half + w / 2
    if window:
        side = half - 0.6 + w
        out += [cube(wall, tall / 2, z + s * (0.6 + side / 2), w, tall, side) for s in (-1, 1)]
        out += [cube(wall, 0.45, z, w, 0.9, 1.2), cube(wall, (2.0 + tall) / 2, z, w, tall - 2.0, 1.2)]
    else:
        out.append(cube(wall, tall / 2, z, w, tall, 2 * half + 2 * w))
    return out


try:
    t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 64,
                         "hills": {"base": G, "amplitude": 0.0, "size": 300, "octaves": 1, "seed": 11}})
    things = house(0, 0) + house(20, 0, window=True) + house(40, 0, door=True)
    things += [cube(60, 3.1, 0, 6, 0.25, 6)] + [cube(60 + a, 1.5, b, 0.25, 3, 0.25) for a in (-2.8, 2.8) for b in (-2.8, 2.8)]
    # A street 8 m wide between rows 6 m high, an awning along one side.
    things += [cube(100, 3, s * 8.0, 60, 6, 8) for s in (-1, 1)] + [cube(100, 3.0, 3.2, 40, 0.2, 1.6)]
    t("create_entities", {"entities": things})
    places = {
        "room": ((1.8, G + 1.7, 1.8), (-2.5, G + 1.2, -2.5), 0),
        "window": ((18.2, G + 1.7, 0.4), (22.5, G + 1.4, 0.0), None),
        "open": ((0.0, G + 1.7, -30.0), (10.0, G + 1.7, -60.0), 1),
        "porch": ((60.0, G + 1.7, 0.0), (75.0, G + 1.7, -20.0), 1),
        "street": ((75.0, G + 1.7, 2.8), (125.0, G + 1.7, 0.0), 1),
    }

    def three(name, wait):
        got = {}
        for state in ("kept", "let"):
            t("set_render_settings", {"weather_cover": state == "kept"})
            time.sleep(wait)
            got[state] = stops()
            t("capture_screenshot", {"max_width": 1600, "file_name": f"haze_{name}_{state}"})
        t("set_render_settings", {"weather_cover": True})
        return got

    for hours, moment in ((12.0, "day"), (0.0, "night")):
        t("set_time", {"on": True, "hours": hours, "day": 172 if moment == "day" else 16, "latitude": 45, "north_degrees": 0, "speed": 0})
        for preset in ("fog", "blizzard"):
            for name, (pos, at, kind) in places.items():
                look(pos, at)
                weather(preset, haze=False)
                time.sleep(5.0)
                none = stops()
                t("capture_screenshot", {"max_width": 1600, "file_name": f"haze_{moment}_{preset}_{name}_none"})
                weather(preset)
                time.sleep(1.0)
                got = three(f"{moment}_{preset}_{name}", 4.0)
                say(moment, preset, name, "no haze %.2f, kept out %.2f, let in %.2f stops" % (none, got["kept"], got["let"]))
                if kind == 0:
                    check(f"{moment} {preset} {name}: {got['kept']:.2f} stops, {none:.2f} with no haze", abs(got["kept"] - none) < 0.35)
                if kind == 1:
                    check(f"{moment} {preset} {name}: {got['kept']:.2f} stops, {got['let']:.2f} as it was",
                          abs(got["kept"] - got["let"]) < (0.05 if name == "open" else 0.4))
        weather("fog")
    # A weather zone's own fog, the scene's weather clear: out of a closed room as well, there in the open,
    # and the same out in front of the zone, where it is seen from outside.
    t("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    t("set_weather", {"preset": "clear", "ground_level": G, "weather_seconds": 1000})
    for name, (pos, at, same) in {"room": (*places["room"][:2], False), "open": (*places["open"][:2], True),
                                  "from_outside": ((0.0, G + 1.7, -230.0), (0.0, G + 1.7, 0.0), True)}.items():
        look(pos, at)
        t("set_weather_zone", {"name": "bank", "x": 20, "z": 0, "radius": 160, "edge": 40, "preset": "fog", "enabled": False})
        time.sleep(5.0)
        none = stops()
        t("set_weather_zone", {"name": "bank", "enabled": True})
        time.sleep(3.0)
        got = three(f"zone_{name}", 4.0)
        say("zone", name, "no zone %.2f, kept out %.2f, let in %.2f stops" % (none, got["kept"], got["let"]))
        if same:
            check(f"zone {name}: {got['kept']:.2f} stops, {got['let']:.2f} as it was", abs(got["kept"] - got["let"]) < 0.05)
        else:
            check(f"zone {name}: {got['kept']:.2f} stops, {none:.2f} without the zone", abs(got["kept"] - none) < 0.35)
    t("remove_weather_zone", {"name": "bank"})
    weather("fog")
    passes = ed.gpu_passes(30)
    say("cost beside houses: " + ", ".join(f"{k} {passes.get(k, 0.0):.3f}" for k in ("air shelter", "air light", "sky")) + " ms")

    # In steps of 5 cm, the picture settled at each: the largest step from one to the next.
    t("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    for name, a, b, ahead in (("in at the door", (40.0, G + 1.7, -7.0), (40.0, G + 1.7, 1.0), (0.0, 0.0, 10.0)),
                              ("past the house", (30.0, G + 1.7, -6.0), (38.0, G + 1.7, -6.0), (10.0, 1.0, 10.0)),
                              ("up past its roof", (40.0, G + 1.0, -8.0), (40.0, G + 7.0, -8.0), (0.0, 0.0, 10.0))):
        most = {}
        for state in ("kept", "let"):
            t("set_render_settings", {"weather_cover": state == "kept"})
            count = int(math.dist(a, b) / 0.05)
            seen = []
            for k in range(count + 1):
                p = [a[i] + (b[i] - a[i]) * k / count for i in range(3)]
                look(p, [p[i] + ahead[i] for i in range(3)])
                if k == 0:
                    time.sleep(3.0)
                for _ in range(4):
                    ed.call("ping")
                seen.append(stops())
            most[state] = max(abs(q - p) for p, q in zip(seen, seen[1:]))
        t("set_render_settings", {"weather_cover": True})
        say("walk", name, "largest step %.3f stops, %.3f with the haze let in" % (most["kept"], most["let"]))
        check(f"walk {name}: a jump of {most['kept']:.3f} stops ({most['let']:.3f} let in)", most["kept"] < most["let"] + 0.12)

    t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 64,
                         "hills": {"base": G, "amplitude": 0.0, "size": 300, "octaves": 1, "seed": 11}})
    chop_probe.plant(ed, t, 5.0, 60.0)
    t("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    weather("fog")
    look((1.0, G + 1.7, 1.0), (20.0, G + 1.7, 8.0))
    time.sleep(8.0)
    got = three("day_fog_wood", 5.0)
    passes = ed.gpu_passes(30)
    say("wood: kept out %.2f, let in %.2f stops; air shelter %.3f ms" % (got["kept"], got["let"], passes.get("air shelter", 0.0)))
    check(f"wood: {got['kept']:.2f} stops, {got['let']:.2f} as it was", abs(got["kept"] - got["let"]) < 0.1)
    check("wood: the air shelter takes %.3f ms (1 at most)" % passes.get("air shelter", 0.0), passes.get("air shelter", 0.0) < 1.0)
    # The dearest there is: a wide roof on posts in that wood, every cell under it looking out through the trees.
    t("create_entity", {"name": "shed", "shape": "cube", "position": [1.0, G + 9.0, 1.0], "scale": [30.0, 0.4, 30.0],
                        "base_color": [0.4, 0.3, 0.2]})
    time.sleep(4.0)
    passes = ed.gpu_passes(30)
    say("shed in the wood: air shelter %.3f ms" % passes.get("air shelter", 0.0))
    check("shed in the wood: the air shelter takes %.3f ms (2 at most)" % passes.get("air shelter", 0.0),
          passes.get("air shelter", 0.0) < 2.0)
finally:
    ed.close()
print("PASS" if not failures else "FAIL: " + "; ".join(failures), flush=True)
sys.exit(1 if failures else 0)
