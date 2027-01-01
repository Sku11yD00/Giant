#!/usr/bin/env python3
"""Glass and mirrors stress probe: cubes of glass and mirrors shatter into shards.

  A  many panes and mirrors of many sizes, turned every way, made breakable in one call: each of shards that keep
     its look, none of blocks.
  B  hammer, blast, blow and a thrown weight at each: something comes loose of each, nothing of what was not struck.
  C  a wall of glass (400 panes) blown out at once: the worst step under 250 ms on a build machine.
  D  saved while broken and loaded: the same panes are broken.
  E  nothing asked for (glass shatters by itself): a facade of 300 panes in 12 sizes, 40 walls with a window written
     by hand, a sheet of ice and a hidden pane; simulating starts, timed, and cuts them all but the last two; a
     blast breaks panes and windows; starting again cuts nothing, takes no time and adds no undo step; undone, all
     are boxes again.
  F  24 walls each with its window in one kit, half of them side by side as one building, half apart and turned: a
     hammer in the middle of each takes a hole out of the glass, and the frame keeps the rest (looked over by rays);
     so it is after saving and loading; a blast before it takes that too, and nothing is left in the air.

Usage: python glass_shatter_stress_probe.py <giant_editor> [--backend null --hidden] [sections]
"""
import json
import math
import os
import random
import sys
import tempfile
import time

from gate_common import Editor


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    options, letters = [], []
    for a in sys.argv[2:]:
        (options if a.startswith("--") or (options and options[-1] == "--backend") else letters).append(a)
    sections = set("".join(letters).upper()) or set("ABCDEF")
    editor = Editor(sys.argv[1], options, "glass_shatter_stress_probe", timeout=1200, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    rng = random.Random(int(os.environ.get("GLASS_SEED", "1")))
    failures = []

    def report(row):
        print("glass:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("glass: CHECK FAILED", what, flush=True)

    def settle():
        for _ in range(600):
            editor.hover(5)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                return
        check(False, "bodies still waiting to be made")

    def ground():
        tool("simulate", {"on": False})
        tool("new_scene", {})
        tool("create_entity", {"shape": "cube", "scale": [600, 1, 600], "position": [0, -0.5, 0], "surface": "concrete"})

    def pane(at, size, yaw=0.0, mirror=False):
        look = {"shape": "cube", "position": at, "scale": size, "rotation": {"yaw": yaw}, "roughness": 0.03}
        if mirror:
            return {**look, "metallic": 1, "mirror": {"on": True, "offset": [0, 0, 0.5]}}
        return {**look, "surface": "glass", "base_color": [0.6, 0.8, 0.8]}

    if "A" in sections or "B" in sections:
        ground()
        things = [] # (far apart: a flying shard or the weight breaks the next pane too)
        for i in range(40):
            size = [round(rng.uniform(0.2, 4), 2), round(rng.uniform(0.3, 3), 2), round(rng.choice((0.004, 0.01, 0.04, 0.2)), 3)]
            things.append(pane([(i % 8) * 60 - 210, size[1] / 2 + 0.01, (i // 8) * 60 - 120], size, rng.uniform(0, 360), i % 2 == 0))
        ids = tool("create_entities", {"entities": things})["ids"]
        start = time.time()
        made = tool("make_breakable", {"ids": ids, "most_kits": 100})
        report({"step": "A", "made": made["made"], "seconds": round(time.time() - start, 2), "pieces": [k["pieces"] for k in made["kits"]]})
        check(made["made"] == 40 and not made["problems"], f"A: {made}")
        check(all(k["pieces"] >= 3 for k in made["kits"]), "A: too few shards")
        check(all(not k["name"].startswith("Blocks") for k in made["kits"]), "A: blocks")
        tool("simulate", {"on": True})
        settle()
        tool("step_physics", {"seconds": 1})
        check(tool("get_physics")["loose_pieces"] == 0, "A: fell apart by itself")
        ways = {}

        def loosened():
            p = tool("get_physics")
            return p["loose_pieces"] + p["rubble"]

        for i, thing in enumerate(things):
            x, y, z = thing["position"]
            a = math.radians(thing["rotation"]["yaw"])
            out = [math.sin(a), 0, math.cos(a)]
            was = loosened()
            way = ("swing", "explode", "impact", "weight")[i % 4]
            if way == "swing":
                tool("swing", {"origin": [x + out[0], y, z + out[2]], "direction": [-out[0], 0, -out[2]], "reach": 2})
            elif way == "explode":
                tool("explode", {"position": [x + out[0], y, z + out[2]], "kilograms": 0.2})
            elif way == "impact":
                tool("impact", {"point": [x, y, z], "radius": 0.3, "impulse": 300})
            else:
                it = tool("create_entity", {"shape": "sphere", "scale": [0.3, 0.3, 0.3], "position": [x + out[0] * 1.5, y, z + out[2] * 1.5], "body": "dynamic", "mass": 20})["id"]
                tool("step_physics", {"seconds": 0.05})
                tool("swing", {"origin": [x + out[0] * 2.2, y, z + out[2] * 2.2], "direction": [-out[0], 0, -out[2]], "impulse": 300})
                tool("step_physics", {"seconds": 0.4})
                tool("delete_entities", {"ids": [it]})
            tool("step_physics", {"seconds": 0.2})
            loose = loosened() - was
            ways.setdefault(way, []).append(loose)
            check(loose > 0, f"B {way} at {things[i]['scale']}: nothing came loose")
            check(tool("get_physics")["broken_kits"] == i + 1, f"B {way} {i}: {tool('get_physics')['broken_kits']} broken")
        report({"step": "B", "loosened": ways, "broken": tool("get_physics")["broken_kits"]})

    if "C" in sections or "D" in sections:
        ground()
        things = [pane([(x - 10) * 1.01, 0.51 + y * 1.01, 0], [1, 1, 0.02]) for x in range(20) for y in range(20)]
        ids = tool("create_entities", {"entities": things})["ids"]
        made = tool("make_breakable", {"ids": ids})
        check(made["made"] == 400 and len(made["kits"]) == 1, f"C: {made}")
        tool("simulate", {"on": True})
        settle()
        tool("step_physics", {"seconds": 0.5})
        start = time.time()
        for x in (-6, 0, 6):
            tool("explode", {"position": [x, 5, 2.5], "kilograms": 5})
        blast = time.time() - start
        worst = 0.0
        for _ in range(120):
            start = time.time()
            tool("step_physics", {"seconds": 1 / 60})
            worst = max(worst, time.time() - start)
        p = tool("get_physics")
        report({"step": "C", "blasts_ms": round(blast * 1000), "worst_step_ms": round(worst * 1000, 1), "loose": p["loose_pieces"], "rubble": p["rubble"], "joined": p["joined"]})
        check(p["loose_pieces"] + p["rubble"] > 100, "C: it stood")
        check(worst < 0.25, f"C: a step of {worst * 1000:.0f} ms")
        for _ in range(20):
            tool("step_physics", {"seconds": 1})
        if "D" in sections:
            path = os.path.join(tempfile.mkdtemp(prefix="giant_glass_"), "glass.json")
            before = tool("get_physics")
            tool("keep_damage")
            tool("save_scene", {"path": path})
            tool("new_scene", {})
            tool("load_scene", {"path": path})
            tool("simulate", {"on": True})
            settle()
            after = tool("get_physics")
            report({"step": "D", "before": [before["broken_kits"], before["loose_pieces"]], "after": [after["broken_kits"], after["loose_pieces"]]})
            check(after["broken_kits"] == before["broken_kits"], "D: not the same panes broken after loading")

    if "E" in sections:
        ground()
        sizes = [[round(0.5 + 0.25 * (k % 4), 2), round(0.8 + 0.4 * (k // 4), 2), 0.01] for k in range(12)]
        things = []
        for i in range(300):
            size = sizes[i % 12]
            things.append(pane([(i % 30) * 2.5 - 36, 0.5 + (i // 30) * 2.5 + size[1] / 2, 0], size))
        things.append({**pane([0, -0.2, 300], [80, 0.4, 80]), "name": "ice"})
        things.append({**pane([0, 1, 100], [2, 2, 0.02]), "name": "barrier", "visible": False})
        ids = tool("create_entities", {"entities": things})["ids"]
        brick = {"shape": "cube", "surface": "brick"}
        tool("create_kit", {"name": "window wall", "breakable": True, "pieces": [
            {**brick, "position": [0, 0.5, 0], "scale": [2, 1, 0.2]},
            {"shape": "cube", "surface": "glass", "name": "pane", "position": [0, 1.5, 0], "scale": [2, 1, 0.02]},
            {**brick, "position": [0, 2.25, 0], "scale": [3, 0.5, 0.2]},
            {**brick, "position": [-1.25, 1, 0], "scale": [0.5, 2, 0.2]},
            {**brick, "position": [1.25, 1, 0], "scale": [0.5, 2, 0.2]}]})
        walls = tool("create_entities", {"entities": [{"kit": "window wall", "position": [(i % 10) * 3 - 13.5, 0, 40 + (i // 10) * 8]} for i in range(40)]})["ids"]
        steps = len(tool("get_history")["undo"])
        start = time.time()
        tool("simulate", {"on": True})
        first = time.time() - start
        settle()
        kits = tool("list_kits")["kits"]
        shapes = [tool("get_entity", {"id": i}) for i in ids]
        cut = sum(1 for e in shapes[:300] if e.get("kit"))
        wall = tool("get_kit", {"name": "window wall"})
        check(cut == 300, f"E: {cut} of 300 panes cut")
        check(not shapes[300].get("kit") and not shapes[301].get("kit"), "E: the ice or the hidden pane was cut")
        check(len(wall["pieces"]) >= 5 + 24, f"E: the wall's window has {len(wall['pieces']) - 5} shards")
        check(len(tool("get_history")["undo"]) == steps + 1, "E: not one undo step")
        tool("step_physics", {"seconds": 1})
        check(tool("get_physics")["loose_pieces"] == 0, "E: fell apart by itself")
        tool("explode", {"position": [0, 6, 2], "kilograms": 3})
        tool("explode", {"position": [0, 1.5, 42], "kilograms": 1})
        worst = 0.0
        for _ in range(120):
            start = time.time()
            tool("step_physics", {"seconds": 1 / 60})
            worst = max(worst, time.time() - start)
        p = tool("get_physics")
        check(p["loose_pieces"] + p["rubble"] > 50, f"E: little broke: {p['loose_pieces']} loose, {p['rubble']} rubble")
        check(worst < 0.25, f"E: a step of {worst * 1000:.0f} ms")
        tool("simulate", {"on": False})
        start = time.time()
        tool("simulate", {"on": True})
        again = time.time() - start
        check(again < 1.0, f"E: starting again took {again:.2f} s")
        check(len(tool("get_history")["undo"]) == steps + 1, "E: starting again added a step")
        tool("simulate", {"on": False})
        tool("undo")
        back = sum(1 for i in ids[:300] if tool("get_entity", {"id": i}).get("kit"))
        check(back == 0 and len(tool("get_kit", {"name": "window wall"})["pieces"]) == 5, "E: undone, not the boxes they were")
        report({"step": "E", "first_start_s": round(first, 2), "start_again_s": round(again, 3), "kits": len(kits), "wall_pieces": len(wall["pieces"]),
                "worst_step_ms": round(worst * 1000, 1), "loose": p["loose_pieces"], "rubble": p["rubble"]})
        # (Each size is cut four ways, once: a debug build takes about a second a cut.)
        check(first < 240, f"E: the first start took {first:.0f} s")

    if "F" in sections:
        ground()
        brick = {"shape": "cube", "surface": "brick"}
        tool("create_kit", {"name": "big window", "breakable": True, "pieces": [
            {**brick, "position": [0, 0.5, 0], "scale": [2.4, 1, 0.2]},
            {"shape": "cube", "surface": "glass", "name": "pane", "position": [0, 2, 0], "scale": [2.4, 2, 0.012]},
            {**brick, "position": [0, 3.25, 0], "scale": [3.4, 0.5, 0.2]},
            {**brick, "position": [-1.45, 1.5, 0], "scale": [0.5, 3, 0.2]},
            {**brick, "position": [1.45, 1.5, 0], "scale": [0.5, 3, 0.2]}]})
        walls = [([i * 3.4 - 18.7, 0, 0], 0.0) for i in range(12)] + [([i * 8 - 44, 0, 30], rng.uniform(-180, 180)) for i in range(12)]
        ids = tool("create_entities", {"entities": [{"kit": "big window", "position": at, "rotation": {"yaw": yaw}} for at, yaw in walls]})["ids"]
        tool("simulate", {"on": True})
        settle()
        tool("step_physics", {"seconds": 0.5})

        def world(i, x, y, z):
            at, yaw = walls[i]
            c, s = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
            return [at[0] + c * x + s * z, at[1] + y, at[2] - s * x + c * z]

        def ray(i, x, y):
            _, yaw = walls[i]
            way = [-math.sin(math.radians(yaw)), 0, -math.cos(math.radians(yaw))]
            hit = tool("raycast", {"origin": world(i, x, y, 0.5), "direction": way, "max_distance": 0.6})
            return hit["hit"] and hit["surface"] == "glass"

        def filled(i):  # where there is glass in the window, of 12 x 10 places
            return [ray(i, -1.1 + 0.2 * x, 1.1 + 0.2 * y) for y in range(10) for x in range(12)]

        whole = [sum(filled(i)) for i in range(24)]
        check(min(whole) == 120, f"F: of 120 places filled before anything {whole}")
        worst = 0.0
        for i in range(24):
            _, yaw = walls[i]
            start = time.time()
            hit = tool("swing", {"origin": world(i, 0.0, 2.0, 1.2), "direction": [-math.sin(math.radians(yaw)), 0, -math.cos(math.radians(yaw))], "reach": 2})
            worst = max(worst, time.time() - start)
            check(hit.get("loosened", 0) > 0, f"F {i}: the hammer broke nothing: {hit}")
            tool("step_physics", {"seconds": 0.1})
        for _ in range(8):
            tool("step_physics", {"seconds": 1})
        after = [filled(i) for i in range(24)]
        kept = [sum(a) for a in after]
        rims = [[sum(a[:12]), sum(a[108:]), sum(a[0::12]), sum(a[11::12])] for a in after]
        alike = [i for i in range(2, 12) if after[i] == after[i - 1] == after[i - 2]]
        check(not alike, f"F: three walls in a row broke alike, up to {alike}")
        report({"step": "F", "glass_of_120": kept, "ways": len({tuple(a) for a in after[:12]}), "blow_ms": round(worst * 1000), "loose": tool("get_physics")["loose_pieces"], "rubble": tool("get_physics")["rubble"]})
        ways = len({tuple(a) for a in after[:12]})
        check(ways >= 2, "F: twelve walls of one kit struck alike all broke the same way")
        for i in range(24):
            check(24 <= kept[i] < 116, f"F {i}: {kept[i]} of 120 places keep glass")
            check(min(rims[i]) >= 4, f"F {i}: a side of the frame keeps little: {rims[i]}")
            check(not after[i][5 * 12 + 6], f"F {i}: glass where the hammer struck")
        path = os.path.join(tempfile.mkdtemp(prefix="giant_glass_"), "windows.json")
        tool("keep_damage")
        tool("save_scene", {"path": path})
        tool("new_scene", {})
        tool("load_scene", {"path": path})
        tool("simulate", {"on": True})
        settle()
        for _ in range(4):
            tool("step_physics", {"seconds": 1})
        again = [sum(filled(i)) for i in range(24)]
        check(all(abs(a - k) <= 2 for a, k in zip(again, kept)), f"F: after loading {again}")
        # Hammered on where glass is left, till it is out.
        for _ in range(12):
            places = [k for k, there in enumerate(filled(0)) if there]
            if not places:
                break
            x, y = -1.1 + 0.2 * (places[0] % 12), 1.1 + 0.2 * (places[0] // 12)
            hit = tool("swing", {"origin": world(0, x, y, 1.2), "direction": [0, 0, -1], "reach": 2})
            check(hit.get("loosened", 0) > 0, f"F: the hammer broke nothing of what was left: {hit}")
            tool("step_physics", {"seconds": 1})  # (what falls past the next place is no target)
        cleared = sum(filled(0))
        check(cleared == 0, f"F: {cleared} of 120 places left after hammering it all out")
        start = time.time()
        for i in range(24):
            tool("explode", {"position": world(i, 0.0, 2.0, 1.5), "kilograms": 3})
        blast = time.time() - start
        for _ in range(10):
            tool("step_physics", {"seconds": 1})
        gone = [sum(filled(i)) for i in range(24)]
        report({"step": "F", "after_loading": again, "after_a_blast": gone, "blasts_ms": round(blast * 1000)})
        check(max(gone) == 0, f"F: glass left hanging after a blast: {gone}")

    print(f"glass: {len(failures)} failures")
    editor.close()
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
