#!/usr/bin/env python3
"""Stress probe: what a player breaks buildings with: a sledgehammer, explosives, and heavy things driven
into walls.

Sections (each can be run alone: python player_break_stress_probe.py exe A C):
  A  a sledgehammer through every wall of a row of houses: three blows a panel, what a blow costs
  B  charges on two ground-floor pillars bring a tower of eight storeys down; one on a floor above
     goes with it
  C  a car, a truck and a lorry thrown at six walls in a row: heavier goes further, none is sped up, a
     wall of the strongest stops all
  D  256 charges through a town of a hundred houses, all told to go off at once, and a chain of them
     each setting off the next: frame costs, and all at rest after

One JSON object a step is printed; a failed check makes the exit code 1.
    python player_break_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import json
import os
import sys
import time

from gate_common import Editor


def piece(x, y, z, sx, sy, sz, surface):
    return {"shape": "cube", "position": [x, y, z], "scale": [sx, sy, sz], "surface": surface}


def frame_house(storeys, surface="concrete"):
    """Four corner pillars and a slab in four parts a storey, 6 m square. The pillars at x -2.75 come first."""
    pieces = []
    for s in range(storeys):
        pieces += [piece(x, s * 3 + 1.35, z, 0.5, 2.7, 0.5, surface) for x in (-2.75, 2.75) for z in (-2.75, 2.75)]
        pieces += [piece(x, s * 3 + 2.85, z, 3, 0.3, 3, surface) for x in (-1.5, 1.5) for z in (-1.5, 1.5)]
    return pieces


def panel_wall(wide, high, surface="brick"):
    return [piece(0, y + 0.5, z - (wide - 1) / 2, 0.2, 1, 1, surface) for y in range(high) for z in range(wide)]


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
    editor = Editor(sys.argv[1], options, "player_break_stress_probe", timeout=1800, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []

    def report(row):
        print("player breaks:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("player breaks: CHECK FAILED", what, flush=True)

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

    def height(x, z):
        hit = tool("raycast", {"origin": [x, 100, z], "direction": [0, -1, 0]})
        return 100 - hit["distance"] if hit["hit"] else 0.0

    def x_of_it():
        """Where the thing thrown is: a charge on it, never set off, tells."""
        return tool("get_explosives")["charges"][0]["position"][0]

    tool("create_entity", {"shape": "plane", "scale": [900, 1, 900]})
    tool("create_kit", {"name": "tower", "pieces": frame_house(8), "breakable": True})
    tool("create_kit", {"name": "house", "pieces": frame_house(3), "breakable": True})
    tool("create_kit", {"name": "wall", "pieces": panel_wall(7, 3), "breakable": True})
    tool("create_kit", {"name": "fort", "pieces": panel_wall(7, 3, "stone"), "breakable": True, "strength": 1e6})
    tool("simulate", {"on": True})
    idle = 0.0
    idle = frames(0.5)[0]

    if "A" in sections:
        ids = [tool("create_entity", {"kit": "wall", "position": [6 * k, 0, 0]})["id"] for k in range(20)]
        again()
        blows, took, opened = 0, [], 0
        for k in range(20):
            for z in (-2, -1, 0, 1, 2):
                loosened = 0
                for _ in range(8):
                    t = time.time()
                    r = tool("swing", {"origin": [6 * k + 1.5, 0.5 if z % 2 else 1.5, z], "direction": [-1, 0, 0]})
                    took.append(1000 * (time.time() - t))
                    blows += 1
                    if not r["hit"] or r.get("entity") != ids[k]:
                        break  # (fallen already, with its neighbours)
                    loosened += r["loosened"]
                    if loosened:
                        break
                    tool("step_physics", {"seconds": 0.05})
                opened += 1 if loosened else 0
        tool("step_physics", {"seconds": 8})
        p = tool("get_physics")
        took.sort()
        report({"step": "A_sledgehammer", "blows": blows, "opened": opened, "loose": p["loose_pieces"], "rubble": p["rubble"],
                "active": p["active"], "blow_middle_ms": round(took[len(took) // 2] - idle, 1), "blow_worst_ms": round(took[-1] - idle, 1)})
        check(opened >= 60 and blows <= 100 * 4, f"A: {opened} panels opened by {blows} blows")
        check(p["active"] < 20, f"A: {p['active']} still moving")
        tool("delete_entities", {"ids": ids})

    if "B" in sections:
        ids = [tool("create_entity", {"kit": "tower", "position": [x, 0, 0]})["id"] for x in (0, 60)]
        again()
        for z in (1, -1):
            c = tool("plant_explosive", {"origin": [-5, 1, 2.75 * z], "direction": [1, 0, 0], "kilograms": 2})
            check(c["on"] == ids[0] and c["piece"] is not None, "B: a charge not on its pillar")
        up = tool("plant_explosive", {"origin": [1.5, 25.5, 1.5], "direction": [0, -1, 0], "kilograms": 0.5, "fuse": 60})
        tool("step_physics", {"seconds": 1})
        check(height(0, 0) > 23.5, "B: it fell before a charge went off")
        tool("detonate", {"ids": [c["id"] for c in tool("get_explosives")["charges"] if c["id"] != up["id"]]})
        middle, worst = frames(3)
        tool("step_physics", {"seconds": 9})
        left = tool("get_explosives")["charges"]
        top = max(height(x, z) for x in (-2, 0, 2) for z in (-2, 0, 2))
        report({"step": "B_two_pillars", "stands": round(top, 1), "beside_it": round(height(60, 0), 1), "charge_above_at": left[0]["position"] if left else None,
                "frame_middle_ms": middle, "frame_worst_ms": worst, "active": tool("get_physics")["active"]})
        check(top < 12, f"B: {top} m of it stand")
        check(height(60, 0) > 23.5, "B: the tower beside it fell too")
        check(not left or left[0]["position"][1] < 14, "B: the charge above hangs in the air")
        tool("delete_entities", {"ids": ids})

    if "C" in sections:
        went = {}
        for kit in ("wall", "fort"):
            for name, mass, size in (("car", 1500, [4.2, 1.4, 1.8]), ("truck", 8000, [6, 2.4, 2.4]), ("lorry", 30000, [9, 2.8, 2.5])):
                ids = [tool("create_entity", {"kit": kit, "position": [8 * k, 0, 0]})["id"] for k in range(6)]
                body = tool("create_entity", {"shape": "cube", "scale": size, "position": [-10, size[1] / 2 + 0.02, 0], "body": "dynamic", "mass": mass})["id"]
                again()
                tool("swing", {"origin": [-10 - size[0] / 2 - 1, size[1] / 2, 0], "direction": [1, 0, 0], "impulse": mass * 25})
                tool("plant_explosive", {"on": body})
                last, steps, fastest = x_of_it(), tool("get_physics")["steps"], 0.0
                for _ in range(10):
                    # (By the steps there were, over many: the editor's own frames between two calls play on
                    # too, and the charge is moved a frame at a time.)
                    for _ in range(9):
                        tool("step_physics", {"seconds": 0.05})
                    now = tool("step_physics", {"seconds": 0.05})["steps"]
                    x = x_of_it()
                    fastest = max(fastest, (x - last) * 60 / max(now - steps, 1))
                    last, steps = x, now
                went[kit, name] = last
                report({"step": f"C_{name}_{kit}", "went_to": round(last, 1), "fastest": round(fastest, 1), "loose": tool("get_physics")["loose_pieces"]})
                check(fastest < 27, f"C: {name} into {kit}: {fastest} m/s from 25")
                tool("delete_entities", {"ids": ids + [body]})
        check(went["wall", "car"] < went["wall", "truck"] < went["wall", "lorry"], "C: heavier does not go further")
        check(went["wall", "car"] > 1, "C: a car does not get through one wall")
        check(all(went["fort", n] < 0 for n in ("car", "truck", "lorry")), "C: through a wall that holds")

    if "D" in sections:
        ids = [tool("create_entity", {"kit": "house", "position": [12 * (k % 10), 0, 12 * (k // 10)]})["id"] for k in range(100)]
        again()
        for k in range(256):
            tool("plant_explosive", {"position": [7.2 * (k % 16) - 1, 0.4, 7.2 * (k // 16) - 1], "kilograms": 3})
        r = tool("detonate")
        middle, worst = frames(3)
        tool("step_physics", {"seconds": 20})
        p = tool("get_physics")
        report({"step": "D_256_at_once", "told": r["count"], "blasts": tool("get_explosives")["blasts"], "loose": p["loose_pieces"], "rubble": p["rubble"],
                "active": p["active"], "frame_middle_ms": middle, "frame_worst_ms": worst})
        check(not tool("get_explosives")["charges"], "D: charges left")
        check(p["active"] < 40, f"D: {p['active']} still moving after 20 s")
        again()
        before = tool("get_explosives")["blasts"]
        for k in range(200):
            tool("plant_explosive", {"position": [0.6 * k, 0.3, -12]})
        tool("explode", {"position": [-1, 0.3, -12]})
        middle, worst = frames(3)
        report({"step": "D_chain_of_200", "blasts": tool("get_explosives")["blasts"] - before, "frame_middle_ms": middle, "frame_worst_ms": worst})
        check(tool("get_explosives")["blasts"] - before == 201, "D: the chain broke")

    editor.close()
    print(f"player breaks: {len(failures)} failures", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
