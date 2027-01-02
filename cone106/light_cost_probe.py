#!/usr/bin/env python3
"""What the bounce light update ("gi") costs at 4K, held to its time and free of it, and how its light looks:
  town   grey-box houses by day, then at night with 24 lamps
  rooms  inside one: the bounce light alone, by day; noon to midnight at once; a lamp switched off
  signs  signs that blink and flicker on walls at night, six moments
  wood   a wood of maples (LC_TREE = the tree's .assembly), on its floor and from above
  giant  plain walls at 100 times the size, grime's blotches on and off
Pictures screenshots/lc_*.png.   python light_cost_probe.py giant_editor.exe [--background]   (LC_ONLY=town,rooms)"""
import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import ALL_ON, set_resolution  # noqa: E402

ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "lightcost", timeout=600)
t = ed.tool
only = [s for s in os.environ.get("LC_ONLY", "").split(",") if s]
QUICK = float(os.environ.get("LC_QUICK", "1"))
failures = []


def say(*a):
    print("lc:", *a, flush=True)


def rest(s):
    time.sleep(s * QUICK)


def fresh(hours):
    t("new_scene")
    t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
    t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
    t("set_render_settings", ALL_ON)
    hour(hours)


def hour(hours):
    t("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})


def look(eye, at):
    t("set_camera", {"position": list(eye), "look_at": list(at)})


def shot(name, wide=1920):
    t("capture_screenshot", {"max_width": wide, "file_name": "lc_" + name})


def cost(name):
    """The pass's time held as the level asks, then with no time limit at 64, 192 and 384 bricks a frame."""
    was = t("get_render_settings")
    was = {k: was[k] for k in ("gi_ms_per_frame", "gi_bricks_per_frame")}
    for ms, bricks in ((was["gi_ms_per_frame"], was["gi_bricks_per_frame"]), (0, 64), (0, 192), (0, 384)):
        t("set_render_settings", {"gi_ms_per_frame": ms, "gi_bricks_per_frame": bricks})
        rest(2.5)
        p = ed.gpu_passes(40)
        gi = ed.last_frame().get("gi") or {}
        say(name, "held to %.1f ms" % ms if ms else "no limit, %d bricks" % bricks, "| gi %.3f ms, all %.2f |" % (p.get("gi", -1), sum(p.values())),
            {k: gi.get(k) for k in ("lit", "allowed", "fixed_ms", "ms_per_brick", "waiting", "lamps")})
    t("set_render_settings", was)


def wanted(name):
    return not only or name in only


def town():
    fresh(13.0)
    for x in (-30.0, 0.0, 30.0):
        for z in (-16.0, 16.0):
            t("add_grey_box_building", {"position": [x, 6.0, z]})
    look((-22.0, 1.7, 0.0), (10.0, 3.0, -6.0))
    rest(10.0)
    shot("town_day")
    cost("town by day")
    hour(0.5)
    for i in range(24):
        t("create_entity", {"name": "lamp %d" % i, "shape": "sphere", "position": [-44.0 + 8.0 * (i // 2), 2.4, 5.0 if i % 2 else -5.0], "scale": [0.2, 0.2, 0.2],
                            "base_color": [1, 1, 1], "body": "none", "lamp": {"on": True, "intensity": 40.0, "range": 15.0, "color": [1.0, 0.8, 0.6]}})
    rest(8.0)
    shot("town_night")
    cost("town at night, 24 lamps")


def rooms():
    fresh(13.0)
    t("add_grey_box_building", {"position": [0.0, 6.0, -16.0]})
    look((-3.0, 1.7, -14.5), (4.0, 2.0, -18.0))
    rest(10.0)
    shot("room_day")
    t("set_render_settings", {"debug_view": "bounce_light"})
    rest(1.0)
    shot("room_day_bounce")
    look((-3.0, 4.7, -14.5), (4.0, 4.0, -18.0))
    rest(4.0)
    shot("upstairs_day_bounce")
    look((-3.0, 1.7, -14.5), (4.0, 2.0, -18.0))
    rest(3.0)
    series("midnight", lambda: hour(0.5), (0.1, 0.3, 0.6, 2.0))
    lamp = t("create_entity", {"name": "lamp", "shape": "sphere", "position": [0.0, 2.2, -16.0], "scale": [0.2, 0.2, 0.2], "base_color": [1, 1, 1],
                               "body": "none", "lamp": {"on": True, "intensity": 60.0, "range": 20.0, "color": [1.0, 0.8, 0.6]}})["id"]
    rest(5.0)
    shot("lamp_on")
    series("lamp_off", lambda: t("set_entity", {"id": lamp, "lamp": {"on": False}}), (0.1, 0.5, 1.5))
    t("set_render_settings", {"debug_view": "lit"})


def series(name, act, times):
    began = time.time()
    act()
    for at in times:
        time.sleep(max(0.0, began + at - time.time()))
        say(name, "asked %.1f s, taken %.2f s" % (at, time.time() - began))
        shot("%s_%02d" % (name, round(at * 10)))


def signs():
    fresh(0.0)
    random.seed(4)
    grey = [0.5, 0.46, 0.4]
    things = [{"shape": "cube", "position": [0, 5, s * 9.0], "scale": [60, 10, 8], "base_color": grey, "roughness": 0.8, "body": "none"} for s in (-1, 1)]
    for i in range(60):
        s = random.choice((-1, 1))
        things.append({"shape": "cube", "position": [random.uniform(-26, 26), random.uniform(2.4, 8.0), s * 4.94], "scale": [random.uniform(0.6, 2.4), random.uniform(0.25, 0.8), 0.12],
                       "base_color": [0.2, 0.2, 0.2], "roughness": 0.8, "body": "none", "emissive": list(random.choice(((9, 1.2, 4), (1, 6, 9), (9, 5, 1), (2, 9, 2)))),
                       "glow_motion": random.choice(("steady", "flicker", "pulse", "blink"))})
    t("create_entities", {"entities": things})
    look((-16.0, 1.7, -2.0), (4.0, 4.0, 4.0))
    rest(6.0)
    shot("signs_lit")
    t("set_render_settings", {"debug_view": "bounce_light"})
    rest(1.0)
    for i in range(6):
        shot("signs_%d" % i)
        time.sleep(0.25)
    t("set_render_settings", {"debug_view": "lit"})
    cost("60 signs at night")


def wood():
    tree = os.environ.get("LC_TREE", "")
    if not tree:
        say("wood: no tree named, left out")
        return
    fresh(12.0)
    t("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
    t("scatter_asset", {"path": tree.replace("\\", "/"), "wait": True})
    until = time.time() + 40.0
    while t("get_textures").get("pending") and time.time() < until:
        time.sleep(1.0)
    for name, eye, at in (("floor", (0.0, 1.7, 0.0), (20.0, 1.7, 20.0)), ("above", (0.0, 60.0, 0.0), (20.0, 0.0, 20.0))):
        look(eye, at)
        rest(8.0)
        shot("wood_" + name)
        cost("wood, " + name)


def giant():
    fresh(13.0)
    made = t("create_entities", {"entities": [
        {"shape": "cube", "position": [0, 150, 300], "scale": [800, 300, 2], "base_color": [0.6, 0.58, 0.55], "roughness": 0.8, "body": "none"},
        {"shape": "cube", "position": [300, 150, 0], "scale": [2, 300, 800], "base_color": [0.6, 0.58, 0.55], "roughness": 0.8, "body": "none"}]})
    ids = made.get("ids") or [e["id"] for e in made.get("entities", [])]
    look((0.0, 160.0, -100.0), (60.0, 150.0, 300.0))
    for name, blotches in (("as_is", None), ("no_blotches", 0.0)):
        if blotches is not None:
            for i in ids:
                t("set_entity", {"id": i, "grime": {"noise": blotches}})
        rest(8.0)
        shot("giant_" + name)
    t("set_render_settings", {"grime": False})
    rest(2.0)
    shot("giant_no_grime")
    t("set_render_settings", {"grime": True})


try:
    say("size", set_resolution(ed, 3840, 2160))
    for part in (town, rooms, signs, wood, giant):
        if not wanted(part.__name__):
            continue
        try:
            part()
        except Exception as e:  # noqa: BLE001
            failures.append(part.__name__)
            say("FAILED", part.__name__, repr(e))
finally:
    ed.close()
say("DONE" if not failures else "FAILED: " + ", ".join(failures))
sys.exit(1 if failures else 0)
