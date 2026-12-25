#!/usr/bin/env python3
"""Collapse stress probe: buildings that are weighed once pieces of them are gone (engine/sim/stress.h):
tries to make one stand that should fall, fall that should stand, or stall a frame coming down.
Sections (each can be run alone: python collapse_stress_probe.py exe A C):
  A  one tower of 8 storeys: a ground panel out (it stands), then most of its ground floor (it comes
     down); the same with `hold` 0 (nothing is weighed: it stands on what is left) and 20 (a fort: it
     stands)
  B  a street of 24 such towers undercut in the same frame: how long the worst physics step and frame
     are, how long until nothing strains, and that every one of them comes down
  C  a player's tools: a sledgehammer (a giant's: blows of 1,800 N s over half a metre) along one tower's ground
     floor until it goes; bullets at one panel; a car (1,400 kg) dropped 10 m onto the roof
  D  the same collapse twice: the same pieces down each time (to the last bit only where the blows land on
     the same steps: engine/sim/tests, "the same collapse comes down the same")
  E  eight towers undercut at each destruction level, low to ultra: all come down at every one, with no more
     loose bodies than the level allows, and the level changed in the middle of a fall stops nothing
One row a step printed: pieces loose, chunks (bodies of several joined), joints gave, placements
straining, the physics' step (middle and worst of the looks) and the frames.

    python collapse_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""
import json
import math
import os
import sys

from gate_common import Editor

STOREYS = 8


def tower_pieces(storeys=STOREYS):
    """8 x 8 m, each storey a floor and four walls of two by two panels, and a roof."""
    pieces = []
    for s in range(storeys):
        y = s * 3.2
        pieces.append({"name": f"floor{s}", "shape": "cube", "position": [0, y + 0.1, 0], "scale": [8, 0.2, 8],
                       "surface": "concrete"})
        for side, (dx, dz, sx, sz) in enumerate(((0, 3.9, 4, 0.2), (0, -3.9, 4, 0.2), (3.9, 0, 0.2, 4), (-3.9, 0, 0.2, 4))):
            for half in (-1, 1):
                ox = dx + (half * 2.0 if sx > 1 else 0)
                oz = dz + (half * 2.0 if sz > 1 else 0)
                for r in range(2):
                    pieces.append({"name": f"w{s}{side}{half}{r}", "shape": "cube",
                                   "position": [ox, y + 0.95 + r * 1.5, oz], "scale": [sx, 1.5, sz], "surface": "concrete"})
    pieces.append({"name": "roof", "shape": "cube", "position": [0, storeys * 3.2 + 0.2, 0], "scale": [8.4, 0.4, 8.4],
                   "surface": "concrete"})
    return pieces


# The middles of the ground floor's lower panels.
PANELS = [(-2, 3.9), (2, 3.9), (-2, -3.9), (2, -3.9), (3.9, -2), (3.9, 2), (-3.9, -2), (-3.9, 2)]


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
    sections = set("".join(letters).upper()) or set("ABCDE")
    editor = Editor(sys.argv[1], options, "collapse_stress_probe", timeout=3600, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []

    def check(cond, what):
        if not cond:
            failures.append(what)
            print("collapse: CHECK FAILED", what, flush=True)

    def sim(on):
        tool("simulate", {"on": on})

    def settle():
        for _ in range(300):
            editor.hover(5)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                return

    def watch(label, seconds=12.0):
        """Runs until nothing strains and little moves, by fixed steps; the row."""
        steps, worst, straining, lasted = [], 0.0, 0, 0.0
        for k in range(int(seconds * 10)):
            p = tool("step_physics", {"seconds": 0.1})
            steps.append(p["last_step_ms"])
            straining = max(straining, p["straining"])
            if p["straining"]:
                lasted = (k + 1) * 0.1
        steps.sort()
        p = tool("get_physics")
        r = {"step": label, "loose": p["loose_pieces"], "rubble": p["rubble"], "broken": p["broken_kits"], "chunks": p.get("chunks"),
             "joints_gave": p["joints_gave"], "most_straining": straining, "strained_s": round(lasted, 1),
             "still_straining": p["straining"], "step_middle": round(steps[len(steps) // 2], 2), "step_worst": round(steps[-1], 2),
             "bodies": p["bodies"], "active": p["active"]}
        print("collapse:", json.dumps(r), flush=True)
        check(p["straining"] == 0, f"{label}: still straining after {seconds} s")
        return r

    def height(x=0, z=0):
        """How high the highest thing stands over the tower's place."""
        tall = 0.0
        for dx in (-3.5, -1.2, 1.2, 3.5):
            for dz in (-3.5, -1.2, 1.2, 3.5):
                h = tool("raycast", {"origin": [x + dx, 80, z + dz], "direction": [0, -1, 0]})
                if h["hit"]:
                    tall = max(tall, 80 - h["distance"])
        return round(tall, 1)

    def undercut(x, z, panels):
        """Charges set against the panels from within: blown out."""
        for px, pz in panels:
            inside = [px - math.copysign(0.6, px), pz] if abs(px) > 3 else [px, pz - math.copysign(0.6, pz)]
            tool("impact", {"point": [x + inside[0], 0.95, z + inside[1]], "radius": 0.8, "impulse": 20000})

    def fresh():
        sim(False)
        sim(True)
        settle()

    tool("create_terrain", {"from": [-256, -256], "to": [256, 256], "samples": 64})
    whole = len(tower_pieces())
    for name, hold in (("tower", None), ("loose_tower", 0), ("fort", 20)):
        tool("create_kit", {"name": name, "pieces": tower_pieces(), "breakable": True})
        if hold is not None:
            tool("set_kit_breakable", {"name": name, "breakable": True, "hold": hold})
    tool("set_camera", {"position": [-40, 25, -60], "look_at": [0, 10, 0]})
    sim(True)

    if "A" in sections:
        for name, falls in (("tower", True), ("loose_tower", False), ("fort", False)):
            id_ = tool("create_entity", {"kit": name, "position": [0, 0, 0]})["id"]
            settle()
            undercut(0, 0, PANELS[:1])
            r = watch(f"A_{name}_one_panel", 4)
            check(0 < r["loose"] + r["rubble"] < 10, f"A: {name}: one panel out brought {r['loose']} down")
            undercut(0, 0, PANELS[1:5])
            r = watch(f"A_{name}_most_of_the_floor", 8)
            down = r["loose"] + r["rubble"]
            check(down > 0.8 * whole if falls else down < 0.3 * whole, f"A: {name}: {down} of {whole} down with 5 of 8 panels out")
            if falls:
                r = watch(f"A_{name}_at_rest", 15)
                check(r["active"] < 10, f"A: {name}: {r['active']} bodies still moving 23 s on")
                check(height() < 12, f"A: {name}: {height()} m of it stand")
            else:
                check(height() > 25, f"A: {name}: only {height()} m of it stand")
            tool("delete_entities", {"ids": [id_]})
            fresh()

    if "B" in sections:
        spots = [(-75 + 30 * (i % 6), -45 + 30 * (i // 6)) for i in range(24)]
        ids = tool("create_entities", {"entities": [{"kit": "tower", "position": [x, 0, z]} for x, z in spots]})
        settle()
        for x, z in spots:
            undercut(x, z, PANELS[:7])
        r = watch("B_street", 15)
        check(r["broken"] == 24 and r["loose"] + r["rubble"] > 0.8 * 24 * whole,
              f"B: {r['loose'] + r['rubble']} of {24 * whole} pieces down in {r['broken']} of 24 towers")
        tall = [height(x, z) for x, z in spots]
        print("collapse: heights", tall, flush=True)
        check(max(tall) < 12, f"B: a tower still {max(tall)} m high")
        ids = ids.get("ids") or [e["id"] for e in ids["entities"]]
        tool("delete_entities", {"ids": ids})
        fresh()

    if "C" in sections:
        id_ = tool("create_entity", {"kit": "tower", "position": [0, 0, 0]})["id"]
        settle()
        blows, down = 0, 0
        for px, pz in PANELS:
            for _ in range(4):
                tool("impact", {"point": [px, 0.95, pz], "radius": 0.5, "impulse": 1800})
                blows += 1
                p = tool("step_physics", {"seconds": 0.7})
            down = p["loose_pieces"] + p["rubble"]
            if down > 0.5 * whole:
                break
        r = watch(f"C_sledgehammer_{blows}_blows", 6)
        check(r["loose"] + r["rubble"] > 0.8 * whole, f"C: {blows} blows of a sledgehammer never brought it down")
        check(height() < 14, f"C: {height()} m of it stand")
        fresh()
        undercut(0, 0, PANELS)
        r = watch("C_whole_ground_floor", 12)
        check(height() < 12, f"C: {height()} m of it stand with its whole ground floor out")
        fresh()
        for k in range(60):
            tool("fire", {"origin": [2, 1 + 0.01 * k, 12], "direction": [0, 0, -1]})
        r = watch("C_60_bullets_one_panel", 4)
        check(r["loose"] + r["rubble"] < 0.3 * whole, "C: 60 bullets at one panel brought the tower down")
        fresh()
        car = tool("create_entity", {"shape": "cube", "position": [0, STOREYS * 3.2 + 11.5, 0], "scale": [1.8, 1.4, 4.2],
                                      "body": "dynamic", "mass": 1400})["id"]
        settle()
        r = watch("C_car_on_the_roof", 5)
        check(r["loose"] + r["rubble"] >= 1, "C: a car dropped 10 m (50 km/h) on the roof broke nothing")
        tool("delete_entities", {"ids": [id_, car]})
        fresh()

    if "D" in sections:
        seen = []
        for _ in range(2):
            id_ = tool("create_entity", {"kit": "tower", "position": [0, 0, 0]})["id"]
            settle()
            gave = tool("get_physics")["joints_gave"] # (counted since the start)
            undercut(0, 0, PANELS[:6])
            r = watch("D_again", 6)
            # (Not its chunks, nor which of its pieces kept a body: they break where they land, a step
            # sooner or later by the frames. Step by step it is the same: the "same collapse" test.)
            seen.append((r["loose"] + r["rubble"], r["joints_gave"] - gave))
            tool("delete_entities", {"ids": [id_]})
            fresh()
        check(seen[0] == seen[1], f"D: not the same twice: {seen}")

    if "E" in sections:
        spots = [(-45 + 30 * (i % 4), -15 + 30 * (i // 4)) for i in range(8)]
        for x, z in spots:
            tool("create_entity", {"kit": "tower", "position": [x, 0, z]})
        for level, then in (("low", None), ("medium", None), ("high", None), ("ultra", None), ("ultra", "low")):
            most = tool("set_destruction_quality", {"level": level})["max_loose"]
            fresh()
            standing = tool("get_physics")["bodies"]
            for x, z in spots:
                undercut(x, z, PANELS[:7])
            if then:
                tool("step_physics", {"seconds": 1.5})
                most = tool("set_destruction_quality", {"level": then})["max_loose"]
            r = watch(f"E_{level}" + (f"_then_{then}" if then else ""), 15)
            tall = max(height(x, z) for x, z in spots)
            check(tall < 12, f"E: {level}: a tower still {tall} m high")
            check(r["bodies"] - standing <= most + 1, f"E: {level}: {r['bodies'] - standing} loose bodies, {most} allowed")
        tool("set_destruction_quality", {"level": "auto"})

    editor.close()
    print("collapse: failures", json.dumps(failures), flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
