#!/usr/bin/env python3
"""Stress probe: smoke that fills rooms and fire that burns buildings down.

Sections (each can be run alone: python fire_smoke_stress_probe.py exe A C):
  A  a blast's smoke in a closed house of two rooms: fills its own, not the next; a wall knocked out lets
     it through, another lets it out
  B  one wall alight in a town of a hundred wooden houses, 1.5 m apart: spreads from house to house,
     what burns through comes down, all at rest and out after; a brick house among them stands
  C  the whole town set alight at once by 100 charges: frame costs, and what may burn at once is kept to
  D  smoke and fire put in every bad place: inside walls, under the ground, at a million metres, huge

One JSON object a step is printed; a failed check makes the exit code 1.
    python fire_smoke_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import json
import os
import sys
import time

from gate_common import Editor


def piece(x, y, z, sx, sy, sz, surface):
    return {"shape": "cube", "position": [x, y, z], "scale": [sx, sy, sz], "surface": surface}


def house(surface, storeys=2):
    """6 m square: walls of 1.5 m panels, a floor of boards over each storey."""
    pieces = []
    for f in range(storeys):
        for i in range(4):
            along = -2.25 + 1.5 * i
            for side in (-3.05, 3.05):
                pieces.append(piece(along, 3 * f + 1.45, side, 1.5, 2.9, 0.1, surface))
                pieces.append(piece(side, 3 * f + 1.45, along, 0.1, 2.9, 1.5, surface))
            pieces.append(piece(along, 3 * f + 2.95, 0, 1.5, 0.1, 6.2, surface))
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
    editor = Editor(sys.argv[1], options, "fire_smoke_stress_probe", timeout=1800, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []

    def report(row):
        print("fire and smoke:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("fire and smoke: CHECK FAILED", what, flush=True)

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

    def thick(x, y, z):
        return tool("get_smoke", {"from": [x, y, z]})["density"]

    def refused(name, args):
        try:
            tool(name, args)
        except Exception:  # noqa: BLE001 (however the client tells it)
            return True
        return False

    tool("create_entity", {"shape": "plane", "scale": [900, 1, 900]})
    walls = [piece(x, 1.5, z, 0.2, 3, 1.5, "brick") for x in (-6, 0, 6) for z in (-2.25, -0.75, 0.75, 2.25)]
    walls += [piece(x, 1.5, z, 1.5, 3, 0.2, "brick") for x in (-5.25, -3.75, -2.25, -0.75, 0.75, 2.25, 3.75, 5.25) for z in (-3.1, 3.1)]
    walls += [piece(x, 3.1, 0, 3.05, 0.2, 6.4, "wood") for x in (-4.6, -1.53, 1.53, 4.6)]
    tool("create_kit", {"name": "rooms", "pieces": walls, "breakable": True})
    tool("create_kit", {"name": "timber", "pieces": house("wood"), "breakable": True})
    tool("create_kit", {"name": "brick", "pieces": house("brick"), "breakable": True})
    tool("simulate", {"on": True})
    idle = 0.0
    idle = frames(0.5)[0]

    if "A" in sections:
        room = tool("create_entity", {"kit": "rooms", "position": [0, 0, 0]})["id"]
        again()
        tool("add_smoke", {"position": [-3, 1, 0], "volume": 80})
        tool("step_physics", {"seconds": 4})
        own, next_door, out = thick(-1, 2.5, 2.5), thick(1, 2.5, 2.5), thick(-8, 1.5, 0)
        check(own > 0.4 and next_door == 0 and out == 0, f"A: closed in, {own} in it, {next_door} next door, {out} outside")
        def knock(x, z):
            for _ in range(12):
                if tool("swing", {"origin": [x - 1, 1.5, z], "direction": [1, 0, 0]})["loosened"]:
                    return
        knock(0, 0.75)
        tool("step_physics", {"seconds": 10})
        through = thick(1, 2.5, 2.5)
        knock(6, 0.75)
        tool("step_physics", {"seconds": 6})
        out = max(thick(x, y, 0.75) for x in (6.6, 7.2, 8) for y in (1, 2, 3))
        report({"step": "A_rooms", "own": round(own, 2), "next_after_hole": round(through, 2), "outside_after": round(out, 2), "smoke": tool("get_smoke")})
        check(through > 0.02, "A: nothing goes through the hole")
        check(out > 0.0, "A: nothing goes outside")
        tool("delete_entities", {"ids": [room]})

    town = []

    def build_town():
        for k in range(100):
            town.append(tool("create_entity", {"kit": "brick" if k == 55 else "timber", "position": [7.7 * (k % 10), 0, 7.7 * (k // 10)]})["id"])

    if "B" in sections:
        build_town()
        again()
        tool("set_fire", {"spread": 3})
        tool("ignite", {"entity": town[44], "piece": 0})
        most, worst, middles, houses = 0, 0.0, [], set()
        burning = 1
        for minute in range(12):
            m, w = frames(1)
            middles.append(m)
            worst = max(worst, w)
            for _ in range(5):
                tool("step_physics", {"seconds": 10})
                f = tool("set_fire")
                burning = f["burning"]
                most = max(most, burning)
                houses |= {b["entity"] for b in f["burning_at"]}
            if burning == 0:
                break
        p = tool("get_physics")
        # (What burnt through comes down: a house all burnt is no higher than its heap.)
        high = []
        for k in range(100):
            tops = [tool("raycast", {"origin": [7.7 * (k % 10) + dx, 100, 7.7 * (k // 10)], "direction": [0, -1, 0]}) for dx in (-3.05, 0, 3.05)]
            high.append(max(100 - t["distance"] if t["hit"] else 0 for t in tops))
        fallen = sum(1 for k, h in enumerate(high) if h < 3 and k != 55)
        stands = tool("raycast", {"origin": [7.7 * 5, 100, 7.7 * 5], "direction": [0, -1, 0]})
        report({"step": "B_town", "minutes": minute + 1, "most_burning": most, "houses_seen_burning": len(houses), "houses_down": fallen, "burnt": f["burnt"], "still_burning": burning,
                "loose": p["loose_pieces"], "rubble": p["rubble"], "active": p["active"], "frame_middle_ms": middles, "frame_worst_ms": worst})
        check(len(houses) >= 10, f"B: only {len(houses)} houses took light")
        check(f["burnt"] > 300, f"B: only {f['burnt']} pieces burnt out")
        check(fallen >= min(len(houses), 60) * 0.7, f"B: only {fallen} houses came down of {len(houses)} that burnt")
        check(stands["hit"] and 100 - stands["distance"] > 5.5, "B: the brick house came down")
        check(most <= 1024, f"B: {most} alight at once")

    if "C" in sections:
        if not town:
            build_town()
        again()
        tool("set_fire", {"spread": 1})
        for k in range(100):
            tool("plant_explosive", {"position": [7.7 * (k % 10) + 2.2, 1.0, 7.7 * (k // 10)], "kilograms": 1})  # (by a wall: what is right by it takes light)
        tool("detonate")
        middle, worst = frames(5)
        f, s = tool("set_fire"), tool("get_smoke")
        report({"step": "C_all_alight", "burning": f["burning"], "smoke": s, "frame_middle_ms": middle, "frame_worst_ms": worst})
        check(0 < f["burning"] <= 1024, f"C: {f['burning']} alight")
        check(s["clouds"] <= 32 and s["cells"] <= 16384, f"C: {s}")
        tool("extinguish")
        check(tool("set_fire")["burning"] == 0, "C: not put out")

    if "D" in sections:
        if not town:
            build_town()
        again()
        for at in ([0, 1.45, 3.05], [0, -5, 0], [1e6, 1, 1e6], [-1e8, 1e8, 0], [0, 2.95, 0]):
            for volume in (0.01, 1e8):
                tool("add_smoke", {"position": at, "volume": volume, "kind": "dust" if volume < 1 else "smoke"})
        middle, worst = frames(2)
        s = tool("get_smoke", {"from": [-1e8, 0, 0], "to": [1e8, 0, 0]})
        report({"step": "D_bad_places", "smoke": s, "frame_middle_ms": middle, "frame_worst_ms": worst})
        check(s["cells"] <= 16384 and s["between"] >= 0, f"D: {s}")
        for bad in ({"position": [0, 1, 0], "volume": -1}, {"position": [0, 1, 0], "seconds": -1}, {"position": [1e9, 0, 0]}, {}):
            check(refused("add_smoke", bad), f"D: took {bad}")
        for bad in ({}, {"entity": 999999}, {"position": [500, 50, 500]}, {"entity": town[55], "piece": 0}, {"entity": town[0]}):
            check(refused("ignite", bad), f"D: lit {bad}")
        tool("ignite", {"entity": town[0], "piece": 0})
        tool("delete_entities", {"ids": [town[0]]})  # (burning as it goes)
        tool("step_physics", {"seconds": 2})
        check(tool("set_fire")["burning"] == 0, "D: what is gone burns on")

    editor.close()
    print(f"fire and smoke: {len(failures)} failures", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
