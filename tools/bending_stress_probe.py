#!/usr/bin/env python3
"""Stress probe: what bends before it breaks off: slabs hanging by their steel, lamp posts knocked over,
steel that crumples, and what they cost.

Sections (each can be run alone: python bending_stress_probe.py exe A C):
  A  a post kicked out from under a slab let into a wall, of every material: which hang (or hung and tore),
     and what a kit's own `bend` does (0: none, a lot: more)
  B  a street of 400 steel lamp posts, each knocked over at its foot: at most 512 bends, what a frame costs,
     all at rest after
  C  30 holes blown in ten big concrete buildings with bending and without: slabs left hanging, the
     difference in a frame's cost
  D  simulating stopped and begun 25 times with things hanging, and kits edited under them: nothing left over

One JSON object a step is printed; a failed check makes the exit code 1.
    python bending_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import json
import os
import sys
import time

from gate_common import Editor


def piece(x, y, z, sx, sy, sz, surface):
    return {"shape": "cube", "position": [x, y, z], "scale": [sx, sy, sz], "surface": surface}


def ledge(surface):
    """A wall, a slab out from its face, and the post under the slab's end."""
    return [piece(-0.25, 2.5, 0, 0.5, 5, 2, surface), piece(1.5, 3, 0, 3, 0.2, 2, surface), piece(2.8, 1.45, 0, 0.2, 2.9, 0.2, surface)]


def lamp_post():
    return [piece(0, 0.5 + k, 0, 0.15, 1, 0.15, "metal") for k in range(5)]


def block(storeys, bays=4):
    pieces, wide = [], 4 * bays
    for s in range(storeys):
        y = 3.2 * s
        pieces += [piece(4 * i, y + 1.5, 4 * j, 0.4, 3, 0.4, "concrete") for i in range(bays + 1) for j in range(bays + 1)]
        for i in range(bays):
            for at in (0, wide):
                pieces += [piece(4 * i + 2, y + 1.5, at, 3.6, 3, 0.2, "concrete"), piece(at, y + 1.5, 4 * i + 2, 0.2, 3, 3.6, "concrete")]
        pieces += [piece(4 * i + 2, y + 3.1, 4 * j + 2, 4, 0.2, 4, "concrete") for i in range(bays) for j in range(bays)]
    return pieces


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
    editor = Editor(sys.argv[1], options, "bending_stress_probe", timeout=900, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []

    def report(row):
        print("bending:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("bending: CHECK FAILED", what, flush=True)

    def again():
        tool("simulate", {"on": False})
        tool("simulate", {"on": True})
        tool("step_physics", {"seconds": 0.2})

    def frames(seconds, each=1 / 60):
        """Frames of play; (middle, worst) in ms by the clock, the empty scene's own taken off."""
        took = []
        for _ in range(int(seconds / each)):
            t = time.time()
            tool("step_physics", {"seconds": each})
            took.append(1000 * (time.time() - t) - idle)
        took.sort()
        return round(took[len(took) // 2], 1), round(took[-1], 1)

    tool("create_entity", {"shape": "plane", "scale": [900, 1, 900]})
    tool("simulate", {"on": True})
    idle = 0.0
    idle = frames(0.5)[0]

    if "A" in sections:
        hang = {"concrete": True, "metal": True, "wood": True, "drywall": True, "brick": False, "stone": False, "plaster": False, "glass": False}
        for name, bend, hangs in [(m, None, h) for m, h in hang.items()] + [("concrete", 0, False), ("metal", 3, True)]:
            tool("create_kit", {"name": "ledge", "pieces": ledge(name), "breakable": True, "replace": True})
            tool("set_kit_breakable", {"name": "ledge", "breakable": True, "bend": 1 if bend is None else bend})
            e = tool("create_entity", {"kit": "ledge", "position": [0, 0, 0]})["id"]
            again()
            tool("impact", {"point": [3.2, 0.8, 0], "radius": 0.7, "impulse": 20000})
            tool("step_physics", {"seconds": 6})
            p = tool("get_physics")
            hit = tool("raycast", {"origin": [1.0, 4.5, 0], "direction": [0, -1, 0]})
            top = 4.5 - hit["distance"] if hit["hit"] else 0
            report({"step": "A_ledge", "of": name, "bend": bend, "loose": p["loose_pieces"], "bends": p["bends"], "torn": p["bends_torn"], "slab_top": round(top, 2)})
            if p["loose_pieces"] + p["rubble"] > 1:  # (else the slab bears itself without its post)
                check((p["bends"] + p["bends_torn"] > 0) == hangs, f"A: {name} at bend {bend}: {p['bends']} bends, {p['bends_torn']} torn")
            check(p["active"] == 0, f"A: {name}: {p['active']} still moving")
            tool("delete_entities", {"ids": [e]})

    if "B" in sections:
        tool("create_kit", {"name": "lamp", "pieces": lamp_post(), "breakable": True})
        ids = [tool("create_entity", {"kit": "lamp", "position": [2 * (k % 20), 0, 2 * (k // 20)]})["id"] for k in range(400)]
        again()
        blow, loosened = 0, 0
        for k in range(400):
            t = time.time()
            loosened += tool("impact", {"point": [2 * (k % 20) - 0.35, 1.5, 2 * (k // 20)], "radius": 0.45, "impulse": 9000}).get("loosened") or 0
            blow = max(blow, 1000 * (time.time() - t) - idle)
        most = tool("get_physics")["bends"]
        middle, worst = frames(3)
        tool("step_physics", {"seconds": 12})
        p = tool("get_physics")
        report({"step": "B_400_lamp_posts", "loosened": loosened, "blow_worst_ms": round(blow, 1), "bends_at_once": most, "bends": p["bends"], "torn": p["bends_torn"],
                "active": p["active"], "frame_middle_ms": middle, "frame_worst_ms": worst})
        check(100 < most <= 512, f"B: {most} bends")
        check(p["active"] < 20, f"B: {p['active']} still moving")
        check(worst < 60, f"B: a frame of {worst} ms")
        tool("delete_entities", {"ids": ids})

    if "C" in sections:
        cost = {}
        for bend in (0, 1):
            tool("create_kit", {"name": "block", "pieces": block(5), "breakable": True, "replace": True})
            tool("set_kit_breakable", {"name": "block", "breakable": True, "bend": bend})
            ids = [tool("create_entity", {"kit": "block", "position": [40 * (k % 5), 0, 40 * (k // 5)]})["id"] for k in range(10)]
            again()
            worst_blow = 0
            for hole in range(3):
                for k in range(10):
                    t = time.time()
                    tool("impact", {"point": [40 * (k % 5) + (0, 16, 8)[hole], 8, 40 * (k // 5) + (8, 8, 0)[hole]], "radius": 5, "impulse": 30000})
                    worst_blow = max(worst_blow, 1000 * (time.time() - t) - idle)
            middle, worst = frames(3)
            tool("step_physics", {"seconds": 12})
            p = tool("get_physics")
            cost[bend] = worst
            report({"step": "C_30_holes", "bend": bend, "loose": p["loose_pieces"], "rubble": p["rubble"], "bends": p["bends"], "torn": p["bends_torn"],
                    "active": p["active"], "blow_worst_ms": round(worst_blow, 1), "frame_middle_ms": middle, "frame_worst_ms": worst})
            check((p["bends"] >= 30) if bend else p["bends"] == 0, f"C: {p['bends']} bends at {bend}")
            check(p["active"] < 40, f"C: {p['active']} still moving")
            tool("delete_entities", {"ids": ids})
        check(cost[1] < cost[0] + 20, f"C: bending adds {cost[1] - cost[0]} ms to the worst frame")

    if "D" in sections:
        tool("create_kit", {"name": "block", "pieces": block(3), "breakable": True, "replace": True})
        e = tool("create_entity", {"kit": "block", "position": [0, 0, 0]})["id"]
        again()
        whole, held = tool("get_physics")["bodies"], 0
        for k in range(25):
            tool("impact", {"point": [0, 5, 8], "radius": 5, "impulse": 30000})
            tool("step_physics", {"seconds": 0.1 * (k % 9)})
            held = max(held, tool("get_physics")["bends"])
            if k % 5 == 4:  # (made of something else under what hangs: made again whole)
                tool("create_kit", {"name": "block", "pieces": block(4 + k % 2), "breakable": True, "replace": True})
                tool("step_physics", {"seconds": 0.5})
                check(tool("get_physics")["bends"] == 0, f"D: bends left of the old kit, round {k}")
                tool("create_kit", {"name": "block", "pieces": block(3), "breakable": True, "replace": True})
            again()
            p = tool("get_physics")
            check(p["bends"] == 0 and p["bends_torn"] == 0 and p["bodies"] == whole, f"D: round {k}: {p['bends']} bends, {p['bodies']} bodies of {whole}")
        report({"step": "D_25_rounds", "bends_at_most": held, "bodies": whole})
        check(held > 0, "D: nothing ever hung")
        tool("delete_entities", {"ids": [e]})

    editor.close()
    print(f"bending: {len(failures)} failures", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
