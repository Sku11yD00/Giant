#!/usr/bin/env python3
"""Whole destruction stress probe: everything that breaks, and everything that breaks it, at the same time.

A town of every kind of building (ordinary mesh files cut by themselves, wooden houses, brick, concrete
towers, frames, glass, wooden poles) and, thrown at it at random from one seed: charges, a sledgehammer,
bullets, heavy things at 90 km/h, giants walking through, blows, fire, smoke, wind; buildings placed, moved
and deleted as they fall; the destruction level changed; the simulation stopped and begun again.
Sections (each can be run alone: python whole_destruction_stress_probe.py exe A C):
  A  ROUNDS rounds of it (WHOLE_ROUNDS, default 10; WHOLE_SEED), a few seconds of play each: nothing fails,
     every cap is kept to, no number is wild, and how long the frames and the physics' steps take
  B  after it: put out and left alone, all of it comes to rest, nothing strains, and what is loose lies low
  C  kept, saved and loaded: the wrecked town stands as high as it did (or higher: what fell past the caps
     as rubble is solid once loaded); mended it is whole again
  D  the same town wrecked and mended ten times: the memory does not grow

One JSON object a step is printed; a failed check makes the exit code 1.
    python whole_destruction_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import json
import math
import os
import random
import sys
import tempfile
import time

from collapse_stress_probe import tower_pieces
from fire_smoke_stress_probe import house
from gate_common import Editor
from gate_person import write_person
from giant_hits_stress_probe import rss_mb
from player_break_stress_probe import frame_house, panel_wall
from precut_stress_probe import hollow_house
from splinter_stress_probe import write_wood

ROUNDS = int(os.environ.get("WHOLE_ROUNDS", "10"))
SEED = int(os.environ.get("WHOLE_SEED", "1"))
SIDE = 7       # lots a side
LOT = 14.0     # metres
KINDS = ("mesh_house", "timber", "tower", "frame", "brick", "glass", "pole", "timber", "steel")


def finite(value):
    """Every number in a JSON answer is one."""
    if isinstance(value, dict):
        return all(finite(v) for v in value.values())
    if isinstance(value, list):
        return all(finite(v) for v in value)
    return not isinstance(value, float) or math.isfinite(value)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    options, letters = [], []
    for a in sys.argv[2:]:
        if a.startswith("--") or (options and options[-1] == "--backend"):
            options.append(a)
        else:
            letters.append(a)
    sections = set("".join(letters).upper()) or set("ABCD")
    folder = tempfile.mkdtemp(prefix="giant_whole_")
    editor = Editor(sys.argv[1], options, "whole_destruction_stress_probe", timeout=3600, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []
    rng = random.Random(SEED)

    def report(row):
        print("whole:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("whole: CHECK FAILED", what, flush=True)

    def height(x, z):
        hit = tool("raycast", {"origin": [x, 200, z], "direction": [0, -1, 0]})
        return 200 - hit["distance"] if hit["hit"] else 0.0

    def settle():
        for _ in range(600):
            editor.hover(5)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                return
        check(False, "bodies still waiting to be made")

    half = (SIDE - 1) * LOT / 2
    lots = [(round(-half + LOT * i, 1), round(-half + LOT * j, 1)) for i in range(SIDE) for j in range(SIDE)]
    # Where the town's heights are looked at.
    looks = [(x + dx, z + dz) for x, z in lots for dx, dz in ((0.3, 0.3), (2.6, 1.2), (-1.2, 2.4))]  # (not where two pieces meet)

    tool("create_terrain", {"from": [-512, -512], "to": [512, 512], "samples": 64})
    with open(os.path.join(folder, "house.glb"), "wb") as f:
        f.write(hollow_house(3000))
    for name, args in (("mesh_house", {"from_file": os.path.join(folder, "house.glb")}),
                       ("pole", {"from_file": write_wood(folder, "pole", (0.4, 10.0))}),
                       ("timber", {"pieces": house("wood")}), ("brick", {"pieces": house("brick", 3)}),
                       ("tower", {"pieces": tower_pieces(5)}), ("frame", {"pieces": frame_house(3)}),
                       ("steel", {"pieces": frame_house(3, "metal")}), ("glass", {"pieces": panel_wall(8, 4, "glass")})):
        made = tool("create_kit", {"name": name, "breakable": True, **args})
        check(not made.get("problems"), f"{name}: {made.get('problems')}")
    person = os.path.join(folder, "person.glb")
    write_person(person, detail=0.3)
    built = {}

    def build(k):
        x, z = lots[k]
        built[k] = tool("create_entity", {"kit": KINDS[k % len(KINDS)], "position": [x, 0, z]})["id"]

    for k in range(len(lots)):
        build(k)
    tool("set_camera", {"position": [-60, 30, -90], "look_at": [0, 5, 0]})
    tool("simulate", {"on": True})
    settle()
    whole = [height(x, z) for x, z in looks]
    check(max(whole) > 15, f"the town was not built: {max(whole)} m high")
    thrown = []
    giants = []
    counts = {}

    def spot(low=0.3, high=8.0):
        x, z = rng.choice(lots)
        return [x + rng.uniform(-4, 4), rng.uniform(low, high), z + rng.uniform(-4, 4)]

    def act():
        """One thing done to the town."""
        what = rng.choice(("charges", "charges", "swings", "bullets", "throw", "blow", "fire", "fire", "smoke", "giant", "level", "build",
                           "move", "delete", "undo", "rain", "stop"))
        if what in ("undo", "stop") and rng.random() < 0.5:
            return
        counts[what] = counts.get(what, 0) + 1
        if what == "charges":
            for _ in range(rng.randint(1, 6)):
                tool("plant_explosive", {"position": spot(0.3, 4), "kilograms": rng.choice((0.5, 2, 10, 60))})
            tool("detonate")
        elif what == "swings":
            x, z = rng.choice(lots)
            for _ in range(10):
                a = rng.uniform(0, 2 * math.pi)
                tool("swing", {"origin": [x + 5 * math.cos(a), 1.2, z + 5 * math.sin(a)], "direction": [-math.cos(a), 0, -math.sin(a)],
                               "impulse": rng.choice((400, 3000))})
        elif what == "bullets":
            at = spot()
            for _ in range(40):
                tool("fire", {"origin": [at[0] - 20, at[1], at[2] - 20], "direction": [1, rng.uniform(-0.1, 0.1), 1 + rng.uniform(-0.1, 0.1)]})
        elif what == "throw":
            z = rng.choice(lots)[1]
            mass, size = rng.choice(((1500, [4.2, 1.4, 1.8]), (30000, [9, 2.8, 2.5])))
            thrown.append(tool("create_entity", {"shape": "cube", "scale": size, "position": [-half - 16, size[1] / 2 + 0.05, z], "body": "dynamic", "mass": mass})["id"])
            tool("step_physics", {"seconds": 0.05})
            tool("swing", {"origin": [-half - 17 - size[0] / 2, size[1] / 2, z], "direction": [1, 0, 0], "impulse": mass * 25})
        elif what == "blow":
            tool("impact", {"point": spot(0, 12), "radius": rng.choice((1, 4, 15)), "impulse": rng.choice((3000, 60000, 5e6))})
        elif what == "fire":
            try:
                tool("ignite", {"position": spot(0.5, 5), "radius": 4})
            except RuntimeError:  # (nothing there that burns)
                pass
        elif what == "smoke":
            tool("add_smoke", {"position": spot(1, 3), "volume": rng.choice((20, 300, 3000)), "seconds": 3})
        elif what == "giant":
            x = rng.choice(lots)[0] + 3
            size = rng.choice((5, 12, 30))
            id_ = tool("create_entity", {"shape": "mesh", "mesh": person, "position": [x, 0, -half - 12 - size], "body": "none"})["id"]
            tool("grow", {"id": id_, "size": size, "seconds": 0})
            tool("walk_to", {"id": id_, "to": [x, 0, half + 30], "speed": 1.4})
            giants.append(id_)
            if len(giants) > 3:
                tool("delete_entities", {"ids": [giants.pop(0)]})
        elif what == "level":
            tool("set_destruction_quality", {"level": rng.choice(("low", "medium", "high", "ultra", "auto"))})
        elif what == "build":
            k = rng.randrange(len(lots))
            if k in built:
                tool("delete_entities", {"ids": [built.pop(k)]})
            build(k)
        elif what == "move":
            k = rng.choice(list(built))
            tool("set_entity", {"id": built[k], "position": [lots[k][0] + rng.uniform(-1, 1), 0, lots[k][1] + rng.uniform(-1, 1)]})
        elif what == "delete":
            tool("delete_entities", {"ids": [built.pop(rng.choice(list(built)))]})
        elif what == "undo":
            tool("undo")
            # (Whatever it brought back or took away.)
            there = {e["id"] for e in tool("list_entities", {})["entities"]}
            for k in [k for k, id_ in built.items() if id_ not in there]:
                del built[k]
            giants[:] = [g for g in giants if g in there]
            thrown[:] = [t for t in thrown if t in there]
        elif what == "rain":
            tool("extinguish", {"position": spot(), "radius": 20})
        elif what == "stop":
            tool("simulate", {"on": False})
            editor.hover(2)
            tool("simulate", {"on": True})

    def bounds(label):
        """What must hold whatever happens."""
        p, f, s, q = tool("get_physics"), tool("set_fire"), tool("get_smoke"), tool("set_destruction_quality")
        check(finite(p) and finite(f) and finite(s), f"{label}: a number is not one")
        check(p["refused"] == 0, f"{label}: {p['refused']} bodies refused")
        check(f["burning"] <= 2048, f"{label}: {f['burning']} burning")
        check(s["clouds"] <= 32 and s["cells"] <= 16384, f"{label}: {s['clouds']} clouds, {s['cells']} cells")
        check(p["bends"] <= q["max_bends"] and p["rubble_flying"] <= q["max_flying"], f"{label}: {p['bends']} bent, {p['rubble_flying']} flying of {q}")
        return p, f, s, q

    def wreck(rounds, label):
        worst_step, most_broken = 0.0, 0
        for r in range(rounds):
            took = []
            for _ in range(rng.randint(3, 7)):
                act()
                for _ in range(rng.randint(5, 25)):
                    t = time.time()
                    p = tool("step_physics", {"seconds": 1 / 60})
                    took.append(1000 * (time.time() - t))
                    worst_step = max(worst_step, p["last_step_ms"])
            tool("step_physics", {"seconds": 1})
            p, f, s, q = bounds(f"{label}{r}")
            most_broken = max(most_broken, p["broken_kits"])
            took.sort()
            report({"step": f"{label}{r}", "level": q["level"], "broken": p["broken_kits"], "loose": p["loose_pieces"], "rubble": p["rubble"],
                    "flying": p["rubble_flying"], "straining": p["straining"], "bends": p["bends"], "active": p["active"], "burning": f["burning"],
                    "smoke_cells": s["cells"], "frame_middle_ms": round(took[len(took) // 2], 1), "frame_worst_ms": round(took[-1], 1),
                    "physics_worst_ms": round(worst_step, 1), "rss_mb": rss_mb(editor.process.pid)})
        return most_broken

    if "A" in sections or "B" in sections or "C" in sections:
        most_broken = wreck(ROUNDS, "A_")
        report({"step": "A_done", "did": counts})
        check(most_broken > 5, "A: hardly anything broke")

    if "B" in sections or "C" in sections:
        if giants:
            tool("delete_entities", {"ids": giants})
            giants.clear()
        tool("extinguish")
        for _ in range(60):
            tool("step_physics", {"seconds": 1})
            p = tool("get_physics")
            if p["active"] <= 5 and p["straining"] == 0 and p["rubble_flying"] == 0:
                break
        p, f, s, q = bounds("B")
        report({"step": "B_at_rest", "active": p["active"], "straining": p["straining"], "flying": p["rubble_flying"], "loose": p["loose_pieces"], "rubble": p["rubble"]})
        check(p["active"] <= 20 and p["straining"] == 0 and p["rubble_flying"] == 0, f"B: never at rest: {p['active']} moving, {p['straining']} straining")
        check(f["burning"] == 0, "B: not put out")

    if "C" in sections:
        before = [height(x, z) for x, z in looks]
        tool("keep_damage")
        editor.hover(5)
        path = os.path.join(folder, "wrecked.giantscene")
        tool("save_scene", {"path": path})
        tool("load_scene", {"path": path})
        settle()
        tool("simulate", {"on": True})
        settle()
        tool("step_physics", {"seconds": 0.5})
        after = [height(x, z) for x, z in looks]
        other = [(looks[i], round(a, 1), round(b, 1)) for i, (a, b) in enumerate(zip(before, after)) if abs(a - b) > 1.0]
        report({"step": "C_loaded", "looks": len(looks), "otherwise": len(other), "which": other[:8], "highest": round(max(after), 1)})
        lower = [o for o in other if o[2] < o[1]]
        check(len(lower) <= len(looks) // 40 and len(other) <= len(looks) // 8, f"C: {len(other)} of {len(looks)} places stand otherwise after loading, {len(lower)} lower: {(lower + other)[:5]}")
        tool("clear_damage")
        tool("simulate", {"on": False})
        editor.hover(5)
        p = tool("get_physics")
        check(p["broken_kits"] == 0 and p["loose_pieces"] == 0 and p["rubble"] == 0, f"C: not mended: {p['broken_kits']} still broken")

    if "D" in sections:
        everything = [e["id"] for e in tool("list_entities", {})["entities"] if e.get("kit") or e.get("shape") in ("cube", "mesh")]
        if everything:
            tool("delete_entities", {"ids": everything})
        built.clear()
        for k in range(len(lots)):
            build(k)
        memory = []
        for r in range(10):
            tool("simulate", {"on": True})
            settle()
            tool("impact", {"point": [0, 0, 0], "radius": 90, "impulse": 2e6})
            tool("ignite", {"position": [lots[1][0], 3, lots[1][1]], "radius": 8})
            tool("add_smoke", {"position": [0, 2, 0], "volume": 2000})
            for _ in range(8):
                tool("step_physics", {"seconds": 0.5})
            if r == 0:
                check(tool("get_physics")["broken_kits"] >= 0.8 * len(lots), "D: the blow broke little")
            tool("simulate", {"on": False})
            editor.hover(10)
            memory.append(rss_mb(editor.process.pid))
        now = [height(x, z) for x, z in looks]
        report({"step": "D_again", "rss_mb": memory})
        check(all(m is None for m in memory) or memory[-1] - memory[3] < 60, f"D: the memory grows: {memory}")
        check(now == now and max(now) < 100, "D: a height is wild")

    editor.close()
    print(f"whole: {len(failures)} failures", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
