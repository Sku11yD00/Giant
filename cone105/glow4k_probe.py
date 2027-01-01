#!/usr/bin/env python3
"""Glowing materials (a material's emissive), looked at and timed, each with what it gives off lighting what is
round it (render setting glow_light) and not.
  room      a dark closed room: a glowing panel, cube, tube, glass globe and mapped sign; the room next door,
            wall to wall with it, stays black
  street    neon signs on walls over a wet road at night, in fog, by day, and signs lit only at night
  motions   one scene at six moments 0.25 s apart: flicker, pulse and blink
  off       a bright panel put out: what is left of its light after 1, 3 and 8 s
  swarm     3,000 glowing things, 1 in 3 moving in brightness: the frame's cost, still and flying past
Pictures to screenshots/glow_*.png. Exit 1 on a failure.

    python glow_stress_probe.py giant_editor.exe [--background]      (GLOW_ONLY=room,swarm: only those)"""
import math
import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor, frame_stats  # noqa: E402
from n2_gate import set_resolution  # noqa: E402

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "glow_stress", timeout=900,
            cwd=os.path.dirname(os.path.abspath(__file__)))
t = ed.tool
failures = []
print('glow: size', set_resolution(ed, 3840, 2160), flush=True)
only = [s for s in os.environ.get("GLOW_ONLY", "").split(",") if s]
G = 10.0
GREY = (0.6, 0.6, 0.6)
HUES = ((9, 1.2, 4), (1, 6, 9), (9, 5, 1), (2, 9, 2), (7, 7, 8))


def say(*a):
    print("glow:", *a, flush=True)


def check(what, good):
    if not good:
        failures.append(what)
        say("FAILED", what)


def look(pos, at):
    t("set_camera", {"position": [pos[0], G + pos[1], pos[2]], "look_at": [at[0], G + at[1], at[2]]})


def shot(name):
    t("capture_screenshot", {"max_width": 1920, "file_name": "glow_" + name})


def cube(x, y, z, sx, sy, sz, color=GREY, **more):
    return {"shape": more.pop("shape", "cube"), "position": [x, G + y, z], "scale": [sx, sy, sz], "base_color": list(color),
            "roughness": more.pop("roughness", 0.8), "body": "none", **more}


def both(name, wait=4.0):
    for state in (True, False):
        t("set_render_settings", {"glow_light": state})
        time.sleep(wait)
        shot(f"{name}_{'lights' if state else 'alone'}")
    t("set_render_settings", {"glow_light": True})


def cost(name):
    rows = []
    for state in (True, False, True, False):
        t("set_render_settings", {"glow_light": state})
        time.sleep(3.0)
        rows.append((state, ed.gpu_passes(40)))
    t("set_render_settings", {"glow_light": True})
    total = {s: sum(sum(p.values()) for q, p in rows if q == s) / 2 for s in (True, False)}
    parts = {}
    for s, p in rows:
        for k, v in p.items():
            parts[k] = parts.get(k, 0.0) + (v if s else -v) / 2
    most = sorted(parts.items(), key=lambda kv: -abs(kv[1]))[:6]
    gi = ed.last_frame().get("gi", {})
    say(name, "gpu %.2f ms with its light, %.2f without (%+.2f): " % (total[True], total[False], total[True] - total[False]) +
        ", ".join("%s %+.3f" % kv for kv in most), "| glowing %s, lights %s" % (gi.get("glowing"), gi.get("glow_lights")))
    return total


def fresh(hours, exposure=None):
    t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 64,
                         "hills": {"base": G, "amplitude": 0.0, "size": 300, "octaves": 1, "seed": 11}})
    t("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    t("set_render_settings", {"gi": True, "glow_light": True})


def wanted(name):
    return not only or name in only


try:
    if wanted("room"):
        fresh(12.0)
        w = 0.25
        # Two rooms 6 x 6 x 3 m, wall to wall, shut.
        things = [cube(3, -0.1, 0, 13, 0.2, 6.5), cube(3, 3.1, 0, 13, 0.2, 6.5), cube(-3.1, 1.5, 0, w, 3.2, 6.5), cube(3.0, 1.5, 0, w, 3.2, 6.5),
                  cube(9.1, 1.5, 0, w, 3.2, 6.5), cube(3, 1.5, 3.1, 13, 3.2, w), cube(3, 1.5, -3.1, 13, 3.2, w)]
        things += [cube(-1.0, 0.5, 1.2, 0.5, 1.0, 0.5, (0.8, 0.2, 0.15)), cube(0.8, 0.4, 1.6, 0.8, 0.8, 0.8)]
        sorts = {
            "panel": [cube(0, 2.96, 0, 1.2, 0.05, 0.6, emissive=[8, 7.5, 6.5])],
            "cube": [cube(0.2, 0.25, 0.4, 0.5, 0.5, 0.5, emissive=[9, 1.5, 0.5])],
            "tube": [cube(0, 1.6, 2.9, 2.4, 0.06, 0.06, emissive=[2, 10, 14])],
            "globe": [cube(0, 1.4, 0.3, 0.5, 0.5, 0.5, (1, 1, 1), shape="sphere", glass=True, roughness=0.4, emissive=[6, 5, 3])],
            "corner": [cube(2.6, 0.4, 2.7, 0.3, 0.3, 0.3, emissive=[2, 12, 4])],
        }
        t("create_entities", {"entities": things})
        for name, glow in sorts.items():
            made = t("create_entities", {"entities": glow})
            look((-2.6, 1.6, -2.6), (0.6, 1.0, 1.2))
            both(f"room_{name}", 5.0)
            time.sleep(4.0)
            look((8.6, 1.6, -2.6), (3.2, 1.2, 1.2))
            time.sleep(4.0)
            shot(f"next_door_{name}")
            ids = made.get("ids") or [e["id"] for e in made.get("entities", [])]
            t("delete_entities", {"ids": ids})
        look((-2.6, 1.6, -2.6), (0.6, 1.0, 1.2))
        time.sleep(6.0)
        shot("room_none")

    if wanted("street"):
        fresh(0.0)
        random.seed(4)
        things = [cube(0, 5, s * 9.0, 120, 10, 8, (0.45, 0.4, 0.36)) for s in (-1, 1)] + [cube(0, 0.02, 0, 120, 0.04, 9.9, (0.1, 0.1, 0.11), roughness=0.35)]
        for i in range(200):
            s = random.choice((-1, 1))
            hue = random.choice(HUES)
            wide, high = random.uniform(0.6, 2.4), random.uniform(0.25, 0.8)
            things.append(cube(random.uniform(-58, 58), random.uniform(2.6, 9.0), s * 4.94, wide, high, 0.12, (0.2, 0.2, 0.2), emissive=list(hue),
                               glow_motion=random.choice(("steady", "steady", "steady", "flicker", "pulse", "blink")), glow_at_night=i % 4 == 0))
        for at in range(0, len(things), 100):
            t("create_entities", {"entities": things[at:at + 100]})
        look((-40, 1.7, -2.0), (0, 3.0, 1.0))
        time.sleep(6.0)
        both("street_night")
        cost("street at night")
        t("set_weather", {"preset": "rain", "ground_level": G, "weather_seconds": 1000})
        time.sleep(5.0)
        both("street_rain")
        t("set_weather", {"preset": "fog", "ground_level": G, "weather_seconds": 1000})
        time.sleep(5.0)
        both("street_fog")
        cost("street in fog")
        t("set_weather", {"preset": "clear", "ground_level": G, "weather_seconds": 1000})
        for hours, name in ((12.0, "noon"), (21.0, "dusk")):
            t("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
            time.sleep(5.0)
            both(f"street_{name}")

    if wanted("motions"):
        fresh(0.0)
        t("create_entities", {"entities": [cube(0, 2, 4, 20, 4, 0.2)] + [
            cube(-6 + 2.4 * i, 1.6, 3.8, 1.2, 0.8, 0.1, emissive=[8, 6, 3], glow_motion=m) for i, m in enumerate(("steady", "flicker", "flicker", "pulse", "blink", "blink"))]})
        look((0, 2.0, -6), (0, 1.6, 4))
        time.sleep(5.0)
        for i in range(6):
            shot(f"motions_{i}")
            time.sleep(0.25)

    if wanted("off"):
        fresh(0.0)
        t("create_entities", {"entities": [cube(0, 2, 4, 16, 4, 0.2), cube(2.0, 0.6, 1.0, 1.0, 1.2, 1.0)]})
        made = t("create_entities", {"entities": [cube(-1.5, 1.6, 3.8, 2.0, 1.0, 0.1, emissive=[14, 12, 9])]})
        lamp = (made.get("ids") or [e["id"] for e in made.get("entities", [])])[0]
        t("set_render_settings", {"auto_exposure": False})
        look((0, 1.8, -5), (0, 1.4, 4))
        time.sleep(6.0)
        shot("off_before")
        t("set_entity", {"id": lamp, "emissive": [0, 0, 0]})
        for wait, at in ((1.0, 1), (2.0, 3), (5.0, 8)):
            time.sleep(wait)
            shot(f"off_after_{at}s")
        t("set_entity", {"id": lamp, "emissive": [14, 12, 9]})
        time.sleep(1.0)
        shot("off_on_again_1s")
        t("set_render_settings", {"auto_exposure": True})

    if wanted("swarm"):
        fresh(0.0)
        random.seed(9)
        t("set_time", {"on": True, "hours": 0.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
        for at in range(0, 3000, 100):
            t("create_entities", {"entities": [
                cube(random.uniform(-60, 60), random.uniform(0.2, 6.0), random.uniform(-60, 60), *(random.uniform(0.1, 0.8) for _ in range(3)),
                     emissive=[v * random.uniform(0.2, 1.5) for v in random.choice(HUES)], shape=random.choice(("cube", "sphere")),
                     glow_motion=random.choice(("steady", "steady", "flicker"))) for _ in range(100)]})
        look((0, 2.0, -50), (0, 2.0, 0))
        time.sleep(6.0)
        both("swarm")
        still = cost("3,000 things, still")
        check("3,000 glowing things cost %.2f ms" % (still[True] - still[False]), still[True] - still[False] < 1.0)
        path = [([60 * math.sin(i * 0.05), G + 2.0, -50 + i * 0.4], [0, G + 2.0, 10 + i * 0.4]) for i in range(240)]
        for state in (True, False):
            t("set_render_settings", {"glow_light": state})
            times = frame_stats(ed.fly(path, lambda *_: None))
            say("flying past them, %s: frame %.2f ms, 99th %.2f, worst %.2f" % (
                "with its light" if state else "without", times["median_ms"], times["p99_ms"], times["worst_ms"]))
except Exception as e:  # noqa: BLE001
    failures.append(repr(e))
    say("FAILED", repr(e))
finally:
    ed.close()
say("DONE" if not failures else "FAILED: " + "; ".join(failures))
sys.exit(1 if failures else 0)
